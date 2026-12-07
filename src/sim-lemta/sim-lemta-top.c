#define _XOPEN_SOURCE 700 // ucontext.h and SA_SIGINFO, which macOS gates on this
#define _GNU_SOURCE // ucontext's gregs/REG_RIP in the crash trace, container-only
#define _POSIX_C_SOURCE 200809L // dlopen and dlsym, which -std=c11 hides

/*
 * Copyright (c) 2026 Darren Kulp
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to
 * deal in the Software without restriction, including without limitation the
 * rights to use, copy, modify, merge, publish, distribute, sublicense, and/or
 * sell copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS
 * IN THE SOFTWARE.
 */

// The second simulator's driver. Where src/sim-avr/sim-avr-top.c feeds a
// reverse engineered modem block, this one runs the firmware through the
// pack's own model of this part, which keeps the datasheet's numbers in play:
// the model reads the same part description that ships inside the pack, and
// the firmware reads the same peripherals, so a disagreement between the
// datasheet and either side fails here rather than going unnoticed.
//
// The model is a C++ library, so the driver reaches it the way src/sim-
// lemta/registers.h documents: dlopen the pack's shared library, agree on
// model_api_ver, resolve the exact mangled names below, and call through
// function pointers. C++ member functions take their object as an extra
// first argument, which is what the receiver arguments here are. The names
// regenerate with the command in registers.h's comment; a stale name fails
// dlsym, and every resolution reports which entry it could not find.
//
// The firmware image goes in through the linked ELF's section table rather
// than an ihex file, because a linked ELF keeps the C runtime's startup, the
// direct-linked EEPROM and the data fiction's addresses all at once. Only
// sections the ELF marks allocatable load: the debug and comment sections are
// ordinary bytes at address zero that must not clobber the program. The
// host link reuses struct tynsel_sim_host from src/sim-avr/registers.h
// because src/sim-lemta/host.c defines that same shape in the ELF's RAM,
// which is where the firmware's own host_read and host_write reach it; the
// driver reads the addresses avr-nm printed for the host link and for the
// firmware's interrupt flag cell, which the address file names.
//
// Samples are one byte wide: this path builds the 8 bit codec, because the
// part description gives the ADC's result register no signal above the low
// byte, and a sample must fit the cell it lands in.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <dlfcn.h>
#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <ucontext.h>
#include <unistd.h> // getopt, and the option's argument and end of the list

#include "registers.h" // the peripheral cells, the host-link struct, and its size

// The interface version this driver was written against.
#define TYNSEL_INTERFACE_VERSION 0x70000

// The entry points, exactly as c++filt printed them: the class side takes the
// device, the core side takes what get_core returns. A receiver type the
// driver never names still has to be named for the method to take it, which
// is what the leading numbers in these names encode.
#define TYNSEL_GET_CORE "_ZN12Model_device7getCoreEj"
#define TYNSEL_RESET "_ZN12Model_device5resetE9ResetType"
#define TYNSEL_STEP "_ZN12Model_device4stepEi"
#define TYNSEL_GET_HALT_REASON "_ZN12Model_device13getHaltReasonEv"
#define TYNSEL_CORE_INIT "_ZN4Avr89core_initEv"
#define TYNSEL_PEEK_REG "_ZN4Avr87peekRegEiPm"
#define TYNSEL_READ_MEMORY "_ZN4Avr810readMemoryEmmPh7Segment"
#define TYNSEL_WRITE_MEMORY "_ZN4Avr811writeMemoryEmmPKh7Segment"

// The reset kinds the interface names. The driver only ever starts a run,
// but the wrong value is a silently wrong beginning, so both are written
// down the way the interface's own header words them.
enum
{
    TYNSEL_RT_AT_START, // begin with the program counter at zero
    TYNSEL_RT_STOP      // the kind that halts instead of starting
};

// The segment numbering read_memory and write_memory take. The ELF's data
// sections arrive at the model's RAM, the program sections at its flash.
enum
{
    TYNSEL_SEG_PROG, // flash
    TYNSEL_SEG_DATA  // RAM
};

// The interface's number for the program counter, which peek_reg answers to.
// A firmware gone wrong is reported through it, the way src/sim-avr/sim-
// avr-top.c prints the core's own PC on a bad state.
#define TYNSEL_REG_PC 0x100

// The offset the waveform is lifted by on its way into the result register.
// The model answers that register's high byte with its own conversion, so the
// window a written sample survives whole in is 0x0000..0x00ff; lifting by half
// of that window keeps gen's signed waveform continuous inside it. See next_sample.
#define TYNSEL_ADC0_LIFT 128

// Stepping counts, not wall time: a conversion the model never finishes
// would otherwise spin the driver forever. The firmware's whole exchange
// fits well inside this, and hitting it means the model or the firmware
// stopped answering, which is worth naming.
#define CYCLE_CAP (1u << 26)

// Events that raise the flag without the firmware taking a measurement, allowed
// in a row. The event loop's only other end is the waveform's own end, which
// a pump can reach only after the firmware's read count moves (see exchange),
// so a build whose handler never runs would loop events forever. The model
// raises this part's handler about three times per waveform sample (see
// src/sim-lemta/registers.h), so a handler that answers at all moves that
// count within a handful of events; ten times that handful is a margin chosen
// rather than measured, and reaching it is the stalled case the gate reports.
#define STALLED_EVENT_CAP 32

// The model's device and its core, both only ever held as addresses: the
// driver names neither class, and get_core hands the core over for the
// core-side entry points to act through.
static void *model;
static void *core;

// One resolved entry point per call the driver makes, typed by hand from
// the interface's declarations. The object pointer comes first because that
// is how a C++ member function is callable from C.
static struct
{
    void *(*model_ctor)(const char *);
    void (*model_dtor)(void *);
    int (*api_version)(void);
    void *(*get_core)(void *, unsigned int);
    int (*reset)(void *, int);
    int (*step)(void *, int);
    int (*halt_reason)(void *);
    int (*core_init)(void *);
    int (*peek_reg)(void *, int, unsigned long *);
    int (*read_memory)(void *, unsigned long, unsigned long, unsigned char *, int);
    int (*write_memory)(void *, unsigned long, unsigned long, unsigned char const *, int);
} api;

static FILE *audio_in;
static FILE *audio_out;
static const char *host_text; // the -m burst, the way a teletype types it
static size_t host_length;

static unsigned long host_base; // the physical address of struct tynsel_sim_host
static unsigned long flags_base; // the physical address of the firmware's interrupt_flags

static unsigned samples_in; // measurements the driver has handed over
static unsigned stalled_events; // events since the firmware's read count moved
static unsigned modulation_written; // DAC samples captured for channel 0
static unsigned bytes_decoded; // bytes the firmware has reported

static bool stopped; // the recorded audio ended, so the run ends with it

static bool host_link_read; // the firmware's own host_read took the burst the driver offered
// The CPU's own interrupt flag cell (`interrupt_flags` in the ELF, at the
// address the address file publishes), OR-ed over every 65536th step of a
// run and over the setup spin, so a run's summary can say whether the
// firmware's flag cell ever moved.
static unsigned cpu_flag_seen;

// The waveform is advanced one sample every event and reaches the demodulator
// one for one. consumed records, after the handler runs, whether host_sample()
// actually read this event's park; it only drives the diagnostic now that the
// advance is unconditional.
static bool consumed = true; // this event's park was read, for the diagnostic

static void report_and_exit(int status);

#define HOST_FIELD(field) (host_base + offsetof (struct tynsel_sim_host, field))

static uint8_t read_byte(unsigned long address)
{
    uint8_t found;
    int answered;

    answered = api.read_memory(core, address, 1, &found, TYNSEL_SEG_DATA);
    if (answered != 1) {
        fprintf(stderr, "sim-lemta: the model answered %d for a read at %lu\n", answered, address);
        report_and_exit(EXIT_FAILURE);
    }
    return found;
}

static void write_byte(unsigned long address, uint8_t value)
{
    int answered;

    answered = api.write_memory(core, address, 1, &value, TYNSEL_SEG_DATA);
    if (answered != 1) {
        fprintf(stderr, "sim-lemta: the model refused a write of %02x at %lu: %d\n", value, address, answered);
        report_and_exit(EXIT_FAILURE);
    }
}

// A 16 bit register the way the model's RAM holds it: little endian, the
// same order src/sim-avr/sim-avr-top.c writes a 16 bit register in.
static uint16_t read_word(unsigned long address)
{
    uint8_t pair[sizeof (uint16_t)];
    int answered;

    answered = api.read_memory(core, address, sizeof pair, pair, TYNSEL_SEG_DATA);
    if (answered != (int) sizeof pair) {
        fprintf(stderr, "sim-lemta: the model answered %d for a read of %u at %lu\n", answered, (int) sizeof pair, address);
        report_and_exit(EXIT_FAILURE);
    }
    return (uint16_t) (pair[0] | (pair[1] << CHAR_BIT));
}

static void write_word(unsigned long address, uint16_t value)
{
    uint8_t pair[sizeof (uint16_t)] = { (uint8_t) value, (uint8_t) (value >> CHAR_BIT) };
    int answered;

    answered = api.write_memory(core, address, sizeof pair, pair, TYNSEL_SEG_DATA);
    if (answered != (int) sizeof pair) {
        fprintf(stderr, "sim-lemta: the model refused a write of %u at %lu: %d\n", value, address, answered);
        report_and_exit(EXIT_FAILURE);
    }
}

// What the firmware has heard, in order, the way src/sim/top.c prints it:
// the bytes the decoder wrote into the host link's reply buffer, drained
// to stdout for the demod direction's cmp. The buffer is emptied so the
// firmware's own host_write starts the next bytes at the beginning.
static void drain_host_reply(void)
{
    uint16_t waiting = read_word(HOST_FIELD(out_len));
    uint8_t heard;

    // A length beyond the buffer means the firmware's reply buffer and the
    // model's own data-space cells disagree about where the host link lives;
    // clamp so the read cannot walk past the RAM the model answers for.
    if (waiting > TYNSEL_HOST_BUFFER_BYTES)
        waiting = TYNSEL_HOST_BUFFER_BYTES;

    for (uint16_t i = 0; i < waiting; i++) {
        heard = read_byte(HOST_FIELD(out_buf) + i);
        if (bytes_decoded < 30)
            fprintf(stderr, "BYTE %u: %02x '%c' ev %u\n",
                    bytes_decoded, heard,
                    heard >= 32 && heard < 127 ? (char) heard : '?',
                    samples_in);
        if (fwrite(&heard, 1, 1, stdout) != 1)
            report_and_exit(EXIT_FAILURE);
        bytes_decoded++;
    }

    write_word(HOST_FIELD(out_len), 0);
}

// The host text the way a teletype types it: one burst into the link's
// buffer, drained a byte at a time by the firmware's queue.
static void offer_host_text(void)
{
    uint16_t length = 0;

    for (size_t i = 0; i < host_length; i++) {
        if (i >= TYNSEL_HOST_BUFFER_BYTES)
            break;
        write_byte(HOST_FIELD(in_buf) + (uint16_t) i, (uint8_t) host_text[i]);
        length++;
    }

    write_word(HOST_FIELD(in_len), length);
}

// The audio gen writes on channel 1 is 16 bit wide, little endian the way
// the model numbers its RAM. Only one of the result register's two bytes is
// writable: probes show a write to the low byte surviving indefinitely while
// the high byte reads back the model's own conversion (0x03, and 0x00 before
// the ADC has measured anything) no matter what was written there. So the
// waveform crosses through the low byte, and the byte worth putting there is
// the sample's high one, which is where a 16 bit waveform's shape actually
// lives: the low byte of a full-scale waveform is noise. The lifted value
// then lands in the 0x00..0x00ff window the model's high byte leaves alone,
// continuous rather than folded, and what the firmware reads is that
// waveform at 1/256 of its real amplitude with a constant added, which is
// what this path's tolerance is about.
//
// The analog input the conversion is a function of does have a reachable
// cell, whatever registers.h used to say about it: the part description
// puts ADC0's AIN0 signal on pad PA0 and PORTA's PIN signal on the same pad,
// so the cell is Port A's at 0x0400, and a probe write of any byte there is
// accepted. It even starts a measurement the datasheet's way -- the cell
// written, the command cell's start bit raised, and the model's own conversion
// lands about sixteen of its ticks later and raises the result ready flag
// without any help from this driver, repeatable byte for byte including a
// repeat of the byte already in the cell. What it does not do is digitize:
// the result reads 0x0000 for every byte written, for each of the eight
// channels the select cell names, with Port A's pads driven high and low
// through the direction and output cells, and with the wide result asked for
// through the resolution select bit. So the sign the decoder takes its bit
// from never changes no matter what the analog input is fed, and a run
// driven that way costs the thousands of ticks a conversion takes rather
// than the waveform's own rate, which is why the waveform still comes in
// through the result register's writable byte.
static bool next_sample(int16_t *sample)
{
    uint8_t pair[sizeof (uint16_t)];

    if (fread(pair, 1, sizeof pair, audio_in) != sizeof pair)
        return false;

    // The whole signed waveform, not the squeezed high byte the old result-
    // register path needed: the value this returns is now parked in the host
    // struct's RAM (see exchange), a cell the model does not own, so the
    // firmware's decoder can take its sign and amplitude from the waveform
    // itself rather than from the model's constant high byte.
    *sample = (int16_t) (pair[0] | (pair[1] << CHAR_BIT));
    return true;
}

// One pump's worth of the waveform: when the firmware has read the parked sample
// since the last look, hand it the next one. Both the event loop and the setup
// spin below call this, because the model's own ADC conversion raises the ready
// flag while the firmware is still initialising, so a pump lands before the first
// exchange; a pump that reads a cell nobody wrote yet shifts the whole waveform
// against the demodulator's sampling window, and lemta-findings.md records what
// that offset costs (every framed character rejected, its data bits read as the
// sign of noise near the modulation's zero crossings). reads_seen is the counter
// as of the last look, so a pump is credited exactly once however often the
// caller looks, which is what lets both loops share one path.
static uint16_t reads_seen;
static uint16_t parks_made;   // samples offered, the count host_sample() compares
static int16_t pending_sample; // the waveform sample parked for the next pump
static int16_t last_pending;   // the sample the previous pump parked, the value
                               // this event's firing should consume
static int16_t hs_expect;      // what this event's firing should consume, for the log
static bool handshake_on;      // TYNSEL_HANDSHAKE: the dense handshake log
static uint16_t hs_last_reads; // the last reads value the trajectory logged
static uint16_t hs_last_glitch; // the last backward reading the glitch log named

static void pump_if_consumed(void)
{
    uint16_t reading = read_word(HOST_FIELD(reads));

    // The trajectory (TYNSEL_HANDSHAKE): every value the reads cell takes, in
    // the event it was seen, so a transient or a bogus read shows as the step
    // it appeared on rather than as a surprise at the end of an event.
    if (handshake_on && reading != hs_last_reads) {
        hs_last_reads = reading;
        fprintf(stderr, "HS traj ev %u reads %u\n", samples_in, (unsigned) reading);
    }

    // The consume gate: the handshake advances reads by one per consume, and
    // the model's visibility window around the counter's low-byte wrap hands a
    // reader a stale or torn cell -- always behind, never ahead (the findings
    // record the instrumented run that measured it: the driver reads true-256
    // at each wrap, and the following firing sees the mailbox one update
    // behind). A reading that steps backward from the last-seen value is that
    // window, not a consume: ignore it and keep stepping until the cell
    // settles at the next value, so the event ends on a firing that has
    // actually finished and the park stays paired with the sample the firmware
    // takes. Two adjacent reads agreeing would not do it -- the window
    // outlasted a full event's worth of polls at each wrap -- so the gate is
    // the protocol's own invariant: forward, or no action.
    uint16_t dist = (uint16_t) (reading - reads_seen);
    if (dist == 0)
        return;
    if (dist >= 32768u) {
        if (handshake_on && reading != hs_last_glitch) {
            hs_last_glitch = reading;
            fprintf(stderr, "HS glitch ev %u reads %u seen %u\n",
                    samples_in, (unsigned) reading, (unsigned) reads_seen);
        }
        return;
    }
    reads_seen = reading;
    if (! next_sample(&pending_sample)) {
        stopped = true; // the recorded audio ended, so the run ends with it
        return;
    }
    consumed = true;
    hs_expect = last_pending;
    last_pending = pending_sample;
    write_word(HOST_FIELD(sample), (uint16_t) pending_sample);
    // The sample has to be in its cell before the count says a sample is waiting,
    // or a firing between the two writes would demodulate the previous one twice.
    write_word(HOST_FIELD(parks), (uint16_t) ++parks_made);
}

// The modulation direction's audio: what the model holds in the DAC's cell.
// That cell answers with the waveform the model's DAC is outputting, not with
// the number the firmware wrote into it -- the cell keeps a value until the
// model's DAC advances its waveform, which happens about three times as often
// as the firmware writes, and a write to it does not change the waveform the
// DAC samples -- so one byte per *change* of the cell is the waveform, and
// repeating a held value would stretch it the way the model's DAC clock
// stretches it relative to the sample rate listen counts.
static void capture_modulation(void)
{
    static bool any = false;
    static uint8_t last = 0;

    uint8_t out_sample = read_byte(TYNSEL_DAC0_ADDRESS + TYNSEL_DAC0_DATA_OFFSET);

    if (audio_out == NULL || (any && out_sample == last))
        return;

    if (fwrite(&out_sample, 1, 1, audio_out) != 1)
        report_and_exit(EXIT_FAILURE);
    last = out_sample;
    any = true;
    modulation_written++;
}

// One measurement, end to end: raise the event, and run until the decoder has
// consumed the parked sample. The model's CPU consults the interrupt cells as
// it runs, so a raised flag is the whole signal; the handler's RES read clears
// the flag cell the first time, and the host raises the firmware's own
// `sample_ready` byte in the handler's place thereafter. A run that never
// reaches a consume within the cap means the chain broke, and the cap names
// it. The waveform does not ride the result register, whose high byte the
// model answers with a conversion of its own: pump_if_consumed parks the whole
// signed sample in the host struct's RAM, advancing it in the order the
// firmware's decoder reads it.
static void exchange(void)
{
    // The waveform has to advance one sample per decoder pump. The firmware
    // pumps the decoder through host_sample, and the pump that consumes a park
    // does NOT always land in the step window of the event that parked it: the
    // CPU returns from the interrupt handler into the firmware's main loop,
    // which is where host_sample() runs. So this event raises the flag and
    // steps until the decoder has consumed; every time host_sample reads
    // (reads advances), the loop parks the NEXT waveform sample so the
    // following pump gets a fresh one, and never overwrites a parked sample
    // before its pump has read it. The firings inside await_setup read the
    // cell with the two counts equal, so they consume nothing, and main parks
    // the first sample and seeds the counter after that spin (see main).
    // Gating the advance on the flag clearing let each waveform value reach
    // three pumps (the modulation came in stretched, a bit every ~27 waveform
    // samples); advancing at the top of every event let the driver overwrite
    // the park before its lagged pump read it (the demodulator saw the wrong
    // value).
    samples_in++;

    // The datasheet's rule that a disabled ADC raises nothing: a firmware
    // that never enabled the ADC loses its samples here rather than silently
    // modulating a modem nobody wired up.
    if (! ((read_byte(TYNSEL_ADC0_ADDRESS + TYNSEL_ADC0_CTRLA_OFFSET)
            >> TYNSEL_ADC0_ENABLE_BIT) & 1)) {
        fprintf(stderr, "sim-lemta: the ADC refused the sample at event %u\n", samples_in);
        report_and_exit(EXIT_FAILURE);
    }

    // The event trigger is the readiness flag, raised by hand. It is the only
    // event source this build has: the model runs no conversion of its own
    // (COMMAND reads 0x00 throughout, and a STCONV the driver writes is
    // consumed but never lands -- lemta-findings.md records the measurement),
    // so the raise below is what makes the handler fire and the decoder pump.
    // Nothing is written to the result cell: the part's description marks both
    // result cells rw="R", so a CPU-side write is dropped, and a sweep over
    // every mux channel, DAC waveform value, prescaler and accumulation mode
    // found the conversion answering the CPU's read with 0x0000 whatever the
    // DAC holds. The waveform reaches the decoder through the RAM park below
    // instead, which is why the decoder demodulates what host_sample() hands it.
    uint8_t flags;

    flags = read_byte(TYNSEL_ADC0_ADDRESS + TYNSEL_ADC0_INTFLAGS_OFFSET);
    write_byte(TYNSEL_ADC0_ADDRESS + TYNSEL_ADC0_INTFLAGS_OFFSET,
               (uint8_t) (flags | (1u << TYNSEL_ADC0_RESRDY_BIT)));

    // The raise is answered once. The first, landing ahead of the firmware's
    // own INTCTRL write and sei, fires the handler: it sets the firmware's
    // `sample_ready` and acknowledges by reading the result register, which is
    // what clears the flag cell -- writing the cell back does not clear it.
    // Every raise after that sits in the cell unanswered while the CPU spins,
    // with the select armed and the global interrupt set; a host-side INTCTRL
    // toggle after the raise does not re-answer it either. The write below
    // therefore performs the handler's job: it raises `sample_ready`, the
    // signal the handler would pass on. The flag cell's address comes from
    // the address file, so the raise lands on it at whatever distance the
    // link placed it; an earlier version hardcoded thirteen bytes below the
    // host link and broke whenever the link's balance of .data and .bss
    // moved the two symbols apart. An earlier version of this comment
    // claimed host writes to `interrupt_flags` were not answered; that
    // measurement aimed at the linker's full 0x800000 offset, which the
    // model refuses. The physical address is answered; see lemta-findings.md.
    write_byte(flags_base, (uint8_t) (read_byte(flags_base) | 1));

    // Step until the decoder has consumed: each host_sample() read (reads
    // advancing) means the parked waveform sample was taken, so park the next
    // one at that instant for the next pump to read. Exiting when the flag
    // drops instead would leave the next event's raise pending across the
    // handler's reti, and the model re-takes it at the first instruction
    // boundary, starving the main loop of the instructions the consume needs.
    unsigned spent = 0;

    consumed = false;
    do {
        if (api.step(model, 1) < 0) {
            fprintf(stderr, "sim-lemta: the model stopped running at event %u\n", samples_in);
            report_and_exit(EXIT_FAILURE);
        }
        if (++spent > (1u << 16)) {
            fprintf(stderr, "sim-lemta: the firmware never consumed the sample"
                            " at event %u\n", samples_in);
            report_and_exit(EXIT_FAILURE);
        }
        if (api.halt_reason(model)) {
            unsigned long halted_pc = 0;

            api.peek_reg(core, TYNSEL_REG_PC, &halted_pc);
            fprintf(stderr, "sim-lemta: the model halted at event %u, pc %lu\n",
                    samples_in, halted_pc);
            report_and_exit(EXIT_FAILURE);
        }
        // Opt-in trace of a conversion that never lands: the cap is 2^26 steps,
        // so a flag nothing answers looks like a hung simulator for an hour. The
        // pc, the pump count and the ADC's own cells every 65536 steps say whether
        // the handler fires at all, and what the interrupt cells look like while
        // the driver waits.
        if (spent % 65536u == 0) {
            cpu_flag_seen |= (unsigned) read_byte(flags_base);
            if (getenv("TYNSELSTEP") != NULL) {
                unsigned long where = 0;

                api.peek_reg(core, TYNSEL_REG_PC, &where);
                fprintf(stderr, "STEP ev %u spent %u pc %lu pumps %u flags 0x%02x cpu 0x%02x ever 0x%02x isr 0x%02x stconv 0x%02x\n",
                        samples_in, spent, where, (unsigned) read_word(HOST_FIELD(reads)),
                        (unsigned) read_byte(TYNSEL_ADC0_ADDRESS + TYNSEL_ADC0_INTFLAGS_OFFSET),
                        (unsigned) read_byte(flags_base),
                        (unsigned) (cpu_flag_seen & 0xffu),
                        (unsigned) read_byte(TYNSEL_ADC0_ADDRESS + TYNSEL_ADC0_INTCTRL_OFFSET),
                        (unsigned) read_byte(TYNSEL_ADC0_ADDRESS + TYNSEL_ADC0_COMMAND_OFFSET));
            }
        }
        pump_if_consumed();
        if (stopped)
            break;
        if (consumed)
            break;
    } while (1);

    // Diagnostic, the first dozen events: the waveform handed over, the RAM
    // read back, what host_sample() returned (echo), whether this event's
    // park was consumed, and the decoder's own trace (locked/off/bit).
    if (samples_in <= 12) {
        int16_t back = (int16_t) read_word(HOST_FIELD(sample));
        int16_t saw = (int16_t) read_word(HOST_FIELD(echo));
        int16_t tr = (int16_t) read_word(HOST_FIELD(trace));
        fprintf(stderr, "DBG ev %u park %d ram %d firmware_returned %d consumed %d"
                        " locked %d off %d bit %u\n",
                samples_in, (int) pending_sample, (int) back, (int) saw, (int) consumed,
                (tr >> 15) & 1, (tr >> 8) & 0x7f, (unsigned) (tr & 0xff));
    }

    // The raw decode-state bytes after each of the first few events, for the
    // field-by-field comparison against listen over the same waveform. The
    // address and size come from the environment because where the state sits
    // in RAM is a fact of the link, not of the source (see the zeroing
    // collision in lemta-findings.md), and the bytes are decoded host-side
    // with the AVR layout's offsets, which differ from this program's own
    // struct layout.
    {
        const char *sa = getenv("TYNSEL_STATE_ADDR");
        const char *sz = getenv("TYNSEL_STATE_SIZE");
        const char *un = getenv("TYNSEL_STATE_UNTIL");
        if (sa != NULL && sz != NULL && un != NULL
                && samples_in <= (unsigned long) strtoul(un, NULL, 0)) {
            unsigned long base = strtoul(sa, NULL, 0);
            unsigned long count = strtoul(sz, NULL, 0);
            fprintf(stderr, "STATE ev %u raw:", samples_in);
            for (unsigned long i = 0; i < count; i++)
                fprintf(stderr, " %02lx", (unsigned long) read_byte(base + i));
            fprintf(stderr, "\n");
        }
    }

    // The decisive question for a demodulation that emits almost nothing is
    // whether the demodulator keeps working after its first byte. Report the
    // first event at which the decoder reports itself locked, and every
    // change of its lock or bit-sync after that, so a framing that advances
    // and one that freezes look different in the log.
    {
        static int locked_at = 0, prev_locked = -1;
        static unsigned prev_bit = 0xffff;
        int16_t tr = (int16_t) read_word(HOST_FIELD(trace));
        int locked = (tr >> 15) & 1, off = (tr >> 8) & 0x7f;
        unsigned bit = (unsigned) (tr & 0xff);
        if (! locked_at && locked) {
            locked_at = (int) samples_in;
            fprintf(stderr, "DBG first locked at event %u\n", samples_in);
        }
        if (locked_at && samples_in > (unsigned) (locked_at + 2) &&
            (locked != prev_locked || bit != prev_bit)) {
            fprintf(stderr, "DBG ev %u locked %d off %d bit %u\n",
                    samples_in, locked, off, bit);
            prev_locked = locked;
            prev_bit = bit;
        }
    }

    // Diagnostic (opt-in via TYNSELMOD): the modulation integrator this event's
    // pump left, one line per event, so the model's modulation stream can be
    // diffed against listen's over the same waveform. Off by default.
    if (getenv("TYNSELMOD")) {
        int16_t m = (int16_t) read_word(HOST_FIELD(mod));
        uint16_t pa = read_word(HOST_FIELD(pwr_a));
        uint16_t pb = read_word(HOST_FIELD(pwr_b));
        int16_t fa = (int16_t) read_word(HOST_FIELD(filt_a));
        int16_t fb = (int16_t) read_word(HOST_FIELD(filt_b));
        uint16_t pumps = read_word(HOST_FIELD(reads));
        fprintf(stderr, "MOD %d %u %u wave %d pumps %u fa %d fb %d\n",
                (int) m, (unsigned) pa, (unsigned) pb, (int) pending_sample, (unsigned) pumps,
                (int) fa, (int) fb);
    }

    // The handshake diagnostic (TYNSEL_HANDSHAKE): one line per event with the
    // whole consume side: what the firmware consumed (echo) against what the
    // handshake said it should consume, the counts as host_sample saw them,
    // its return, the caller's decision, and both park counters.
    if (handshake_on) {
        int16_t ech = (int16_t) read_word(HOST_FIELD(echo));
        int16_t dr = (int16_t) read_word(HOST_FIELD(diag_reads));
        int16_t dp = (int16_t) read_word(HOST_FIELD(diag_parks));
        int16_t dre = (int16_t) read_word(HOST_FIELD(diag_ret));
        int16_t dwp = (int16_t) read_word(HOST_FIELD(diag_wp));
        fprintf(stderr,
                "HS ev %u consumed %d expect %d echo %d dreads %d dparks %d dret %d dwp %d parks %u fa %d fb %d\n",
                samples_in, (int) consumed, (int) hs_expect, (int) ech,
                (int) dr, (int) dp, (int) dre, (int) dwp, (unsigned) parks_made,
                (int) read_word(HOST_FIELD(filt_a)), (int) read_word(HOST_FIELD(filt_b)));
    }

    // The firmware modulated on its way to parking, so the waveform value
    // the DAC's cell holds now is this sample's modulation.
    capture_modulation();

    // The offered burst is gone once the firmware's own host_read has pulled
    // it out of the reply buffer, which is the crossing this gate proves:
    // the firmware, not the driver, is reading the RAM host link the way it
    // would on the target.
    if (! host_link_read && read_word(HOST_FIELD(in_len)) == 0)
        host_link_read = true;

    drain_host_reply();

    // Count the events that hand the decoder nothing, and stop when too many
    // pass in a row: `stopped` is the loop's only other end and a pump sets it
    // only past the waveform's last sample, so a run whose handler never runs
    // has no end at all. Measured on this host, where the model's peripheral
    // clears the flag cell the driver wrote without the firmware's handler ever
    // running: the driver reported events that changed nothing and then ran
    // events for 33 hours with the firmware's read count never moving, which
    // is a hung gate rather than a finding, so the count is reported and the
    // run ends nonzero with the log the gate prints.
    if (consumed)
        stalled_events = 0;
    else if (! stopped && ++stalled_events > STALLED_EVENT_CAP) {
        fprintf(stderr, "sim-lemta: %u events raised the flag and none handed"
                        " the decoder a measurement, so the waveform can never end\n",
                stalled_events);
        report_and_exit(EXIT_FAILURE);
    }
}

// The firmware's init enables the ADC on its way to run(), and the C runtime
// clears the RAM on its way to main, so the enable flag reading set is the
// proof that both happened: only then is the burst offered. The model's own
// ADC conversion raises the ready flag the way the part's does while the firmware
// is still initialising, so its handler fires inside this spin and reads the
// host link's cell; the counts are equal there, so those firings read the cell
// without consuming a waveform value, which is what lets the first park wait
// until the clearing has happened (see main).
static void await_setup(void)
{
    unsigned spent = 0;

    while (! ((read_byte(TYNSEL_ADC0_ADDRESS + TYNSEL_ADC0_CTRLA_OFFSET)
               >> TYNSEL_ADC0_ENABLE_BIT) & 1)) {
        unsigned long pc = 0;

        if (spent % 200000 == 0) fprintf(stderr, "TRACE await_setup %u\n", spent);
        if (api.step(model, 1) < 0 || ++spent > CYCLE_CAP || api.halt_reason(model)) {
            api.peek_reg(core, TYNSEL_REG_PC, &pc);
            fprintf(stderr,
                    "sim-lemta: the firmware never enabled the ADC, pc %lu, halt %d\n",
                    pc, api.halt_reason(model));
            report_and_exit(EXIT_FAILURE);
        }
        pump_if_consumed();
        if (flags_base != 0 && spent % 200000u == 0)
            cpu_flag_seen |= (unsigned) read_byte(flags_base);
    }
}

// The linked ELF goes in through its program headers, not its section
// table: the headers are what say which bytes of the file answer to flash
// and which to the RAM, and the flash load carries the copy in flash the
// C startup reads .data from on its way to main. Loading sections alone
// would fill the RAM and leave that copy missing, so the firmware would
// run against uninitialized state and no amount of peripheral feeding
// would make the answer right. Each loadable header is copied at its
// virtual address, the data fiction coming off for the RAM the same way it
// does for the host link's symbol, and a header's memory beyond its file
// bytes, the zeroed tail of .bss, is filled with zeroes the way the RAM
// starts them.
static void load_elf(FILE *elf)
{
    unsigned char head[0x34];
    uint32_t offset, count, stride;
    uint32_t loaded = 0;

    if (fread(head, 1, sizeof head, elf) != sizeof head)
        report_and_exit(EXIT_FAILURE);
    if (memcmp(head, "\x7f" "ELF", 4) != 0 || head[4] != 1) {
        fprintf(stderr, "sim-lemta: the firmware is not a 32 bit ELF\n");
        report_and_exit(EXIT_FAILURE);
    }

    // The ELF32 header's fields for the program table: where it starts,
    // how long its entries are, and how many there are.
    stride = (uint32_t) head[0x2a] | ((uint32_t) head[0x2b] << CHAR_BIT);
    count = (uint32_t) head[0x2c] | ((uint32_t) head[0x2d] << CHAR_BIT);
    offset = (uint32_t) head[0x1c] | ((uint32_t) head[0x1d] << CHAR_BIT)
             | ((uint32_t) head[0x1e] << 2 * CHAR_BIT) | ((uint32_t) head[0x1f] << 3 * CHAR_BIT);

    if (stride != 32) {
        fprintf(stderr, "sim-lemta: this ELF's program headers are %u bytes, not 32\n",
                stride);
        report_and_exit(EXIT_FAILURE);
    }

    uint8_t segment[32];
    for (uint32_t i = 0; i < count; i++) {
        uint32_t type, start, address, bytes, room;
        unsigned long at;

        if (fseek(elf, (long) (offset + i * stride), SEEK_SET) != 0)
            report_and_exit(EXIT_FAILURE);
        if (fread(segment, 1, sizeof segment, elf) != sizeof segment)
            report_and_exit(EXIT_FAILURE);

        type = (uint32_t) segment[0] | ((uint32_t) segment[1] << CHAR_BIT)
               | ((uint32_t) segment[2] << 2 * CHAR_BIT) | ((uint32_t) segment[3] << 3 * CHAR_BIT);
        start = (uint32_t) segment[4] | ((uint32_t) segment[5] << CHAR_BIT)
                | ((uint32_t) segment[6] << 2 * CHAR_BIT) | ((uint32_t) segment[7] << 3 * CHAR_BIT);
        address = (uint32_t) segment[8] | ((uint32_t) segment[9] << CHAR_BIT)
                  | ((uint32_t) segment[0x0a] << 2 * CHAR_BIT) | ((uint32_t) segment[0x0b] << 3 * CHAR_BIT);
        // The physical address is where the bytes live in the space the CPU
        // fetches and reads them from. For the flash load it is the link-time
        // address the section was placed at; for a read-only section the
        // runtime address the firmware's image loads use carries the part's
        // 0x8000 program-memory mapping on top of it, so the two differ and
        // only the physical one is inside the flash the model answers for.
        unsigned long phys = (uint32_t) segment[0x0c] | ((uint32_t) segment[0x0d] << CHAR_BIT)
                           | ((uint32_t) segment[0x0e] << 2 * CHAR_BIT) | ((uint32_t) segment[0x0f] << 3 * CHAR_BIT);
        bytes = (uint32_t) segment[0x10] | ((uint32_t) segment[0x11] << CHAR_BIT)
                | ((uint32_t) segment[0x12] << 2 * CHAR_BIT) | ((uint32_t) segment[0x13] << 3 * CHAR_BIT);
        room = (uint32_t) segment[0x14] | ((uint32_t) segment[0x15] << CHAR_BIT)
               | ((uint32_t) segment[0x16] << 2 * CHAR_BIT) | ((uint32_t) segment[0x17] << 3 * CHAR_BIT);

        // Type 1 is a load: bytes the CPU expects to find, either in the
        // flash or in the RAM. Anything else is bookkeeping for a linker.
        if (type != 1 || room == 0)
            continue;

        // The flash needs no fiction; the RAM counts from zero, the fiction
        // bit being the data space's claim on the address rather than part
        // of the address the RAM answers to. A flash load goes to its
        // physical address, which is the one inside the flash the model
        // answers for: the read-only section's runtime address carries the
        // 0x8000 program-memory mapping and sits past the flash's end, while
        // the physical address is the offset the section was linked at.
        at = address & TYNSEL_DATA_FICTION ? address & ~TYNSEL_DATA_FICTION : phys;

        if (bytes != 0) {
            uint8_t *chunk;

            if (fseek(elf, (long) start, SEEK_SET) != 0)
                report_and_exit(EXIT_FAILURE);
            chunk = (uint8_t *) malloc(bytes);
            if (chunk == NULL)
                report_and_exit(EXIT_FAILURE);
            if (fread(chunk, 1, bytes, elf) != bytes)
                report_and_exit(EXIT_FAILURE);

            if (address & TYNSEL_DATA_FICTION) {
                if (api.write_memory(core, at, bytes, chunk,
                                     TYNSEL_SEG_DATA) != (int) bytes) {
                    fprintf(stderr, "sim-lemta: the model refused %u RAM bytes at %lu\n",
                            bytes, at);
                    report_and_exit(EXIT_FAILURE);
                }
                // The C startup copies the initialized data out of the
                // flash at the address the section was linked at, before
                // main runs. Without that copy the startup's copy loop is
                // answered by unprogrammed flash, and it smears its answer
                // over the RAM image loaded above: the measured result is
                // an all-FF decode state and configuration, and a
                // demodulator that decodes noise.
                if ((phys & TYNSEL_DATA_FICTION) == 0
                        && api.write_memory(core, phys, bytes, chunk,
                                           TYNSEL_SEG_PROG) != (int) bytes) {
                    fprintf(stderr, "sim-lemta: the model refused %u flash bytes at %lu\n",
                            bytes, phys);
                    report_and_exit(EXIT_FAILURE);
                }
            } else if (api.write_memory(core, at, bytes, chunk,
                                        TYNSEL_SEG_PROG) != (int) bytes) {
                fprintf(stderr, "sim-lemta: the model refused %u flash bytes at %lu\n",
                        bytes, at);
                report_and_exit(EXIT_FAILURE);
            }
            free(chunk);
            loaded += bytes;
        }

        // A load's memory beyond its file bytes, .bss past the initialized
        // data, wants its zeroes spelled out rather than assumed: the
        // interface answers for the RAM's own numbering, so the tail goes
        // to the same space the load itself went to.
        if (room > bytes) {
            int segment = address & TYNSEL_DATA_FICTION ? TYNSEL_SEG_DATA : TYNSEL_SEG_PROG;
            uint8_t *zeros = (uint8_t *) calloc(room - bytes, 1);

            if (zeros == NULL)
                report_and_exit(EXIT_FAILURE);
            if (api.write_memory(core, at + bytes, room - bytes, zeros,
                                 segment) != (int) (room - bytes)) {
                free(zeros);
                fprintf(stderr, "sim-lemta: the model refused %u zeroed bytes at %lu\n",
                        room - bytes, at + bytes);
                report_and_exit(EXIT_FAILURE);
            }
            free(zeros);
        }
    }

    if (loaded == 0) {
        fprintf(stderr, "sim-lemta: the firmware ELF holds nothing loadable\n");
        report_and_exit(EXIT_FAILURE);
    }
}

// The addresses avr-nm printed for the host link's struct and for the
// firmware's interrupt flag cell, which the gate passes in a file because
// only a link can say where the symbols landed. Each line names the symbol
// and its address. The driver needs both: the raise performs the handler's
// job at the flag cell, and a hardcoded distance between the two symbols
// broke whenever the link's balance of .data and .bss moved them.
static void read_link_addresses(const char *path)
{
    char line[256];
    bool have_host = false;
    bool have_flags = false;

    FILE *found_file = fopen(path, "r");
    if (found_file == NULL) {
        fprintf(stderr, "sim-lemta: cannot read the address file: %s\n", strerror(errno));
        report_and_exit(EXIT_FAILURE);
    }
    while (fgets(line, (int) sizeof line, found_file) != NULL) {
        char *name = line;
        char *end;
        char *tail;
        unsigned long found;

        while (*name == ' ' || *name == '\t')
            name++;
        if (*name == '\0' || *name == '\n' || *name == '#')
            continue;
        end = name;
        while (*end != '\0' && *end != ' ' && *end != '\t' && *end != '\n' && *end != '\r')
            end++;
        if (*end == '\0') {
            // A bare address with no name is the older file's shape, and a
            // bare address cannot say which of the two symbols it names.
            fclose(found_file);
            fprintf(stderr, "sim-lemta: %s is not in name-and-address form;"
                            " rebuild build/sim/sim-lemta.addr\n", path);
            report_and_exit(EXIT_FAILURE);
        }
        *end++ = '\0';
        while (*end == ' ' || *end == '\t')
            end++;
        found = strtoul(end, &tail, 16);
        while (*tail == ' ' || *tail == '\t' || *tail == '\n' || *tail == '\r')
            tail++;
        if (tail == end || *tail != '\0') {
            fclose(found_file);
            fprintf(stderr, "sim-lemta: %s names %s with something that is not an address\n",
                    path, name);
            report_and_exit(EXIT_FAILURE);
        }
        // The symbols' addresses carry the data space's fiction, which the
        // RAM's own numbering does not: it comes off here, the way the
        // section table's addresses come off on their way into the RAM.
        if (found < TYNSEL_DATA_FICTION) {
            fclose(found_file);
            fprintf(stderr, "sim-lemta: %s's address %lx is outside the RAM\n", name, found);
            report_and_exit(EXIT_FAILURE);
        }
        if (strcmp(name, "tynsel_sim_host") == 0) {
            host_base = found - TYNSEL_DATA_FICTION;
            have_host = true;
        } else if (strcmp(name, "interrupt_flags") == 0) {
            flags_base = found - TYNSEL_DATA_FICTION;
            have_flags = true;
        }
        // A line naming any other symbol is ignored: the file may carry more
        // than the driver reads.
    }
    fclose(found_file);

    if (! have_host || ! have_flags) {
        fprintf(stderr, "sim-lemta: %s is missing %s; rebuild build/sim/sim-lemta.addr\n",
                path, have_host ? "interrupt_flags" : "tynsel_sim_host");
        report_and_exit(EXIT_FAILURE);
    }
}

// Diagnostic (opt-in via TYNSELCOEFF=<flash-numbered address>): what the model
// answers at the coefficient table's address in each space the interface
// distinguishes, and then the flash bytes copied over the RAM cells there.
// The demodulator reaches these bytes through a pointer the CPU dereferences
// as a 16-bit indirect load, and on a part whose address space is fictional
// such a load can be answered from the data space while the interface's own
// read of the flash space still returns the table. If the firmware has been
// reading RAM cells that share the table's address, priming those cells with
// the flash bytes makes the model's filter outputs match the host decoder's
// over the same waveform, which is the test this probe is for. Compare the
// bytes against `avr-objdump -s --start-address=0x7c sim-lemta.elf`.
static void dump_coefficient_cells(unsigned long where)
{
    uint8_t seen[16];
    uint8_t from_flash[16];
    unsigned i, j;
    static const struct { const char *name; unsigned long address; int space; }
        probes[] = {
            { "flash", 0, TYNSEL_SEG_PROG },
            { "flash, fiction bit set", TYNSEL_DATA_FICTION, TYNSEL_SEG_PROG },
            { "ram", 0, TYNSEL_SEG_DATA },
        };

    for (i = 0; i < sizeof probes / sizeof probes[0]; i++) {
        unsigned long address = where ^ probes[i].address;

        if (api.read_memory(core, address, sizeof seen, seen, probes[i].space)
            != (int) sizeof seen) {
            fprintf(stderr, "COEFF %s at 0x%lx: the model refused the read\n",
                    probes[i].name, address);
            continue;
        }
        fprintf(stderr, "COEFF %s at 0x%lx:", probes[i].name, address);
        for (j = 0; j < 16; j++)
            fprintf(stderr, " %02x", seen[j]);
        fprintf(stderr, "\n");
        if (probes[i].space == TYNSEL_SEG_PROG && probes[i].address == 0)
            memcpy(from_flash, seen, sizeof from_flash);
    }

    if (api.write_memory(core, where, sizeof from_flash, from_flash,
                         TYNSEL_SEG_DATA) != (int) sizeof from_flash) {
        fprintf(stderr, "COEFF prime: the model refused %lu RAM bytes at 0x%lx\n",
                sizeof from_flash, where);
        return;
    }
    fprintf(stderr, "COEFF prime: %lu flash bytes copied over the RAM cells at 0x%lx\n",
            sizeof from_flash, where);
}

// Diagnostic (opt-in via TYNSELSTATE=<ram-numbered address>): the bytes the
// demodulator's own state occupies, read out of the model's RAM after the last
// event. The dump that the firmware and `listen` share reports lock, framing,
// integrator, powers and filter outputs by reading fields of this struct, so
// when a reported field cannot come from the arithmetic that feeds it - a
// power pinned near the top of its window while the filter outputs that feed
// it never reach the magnitudes whose squares add up to it - the bytes say
// which field that dump is actually reading. Read after the run for the same
// reason the coefficients are read before it: nothing else can have written
// between the firmware's last instruction and the read.
static void dump_state_cells(unsigned long where)
{
    enum { DUMP_BYTES = 80 };
    uint8_t seen[DUMP_BYTES];
    unsigned i, j;

    if (api.read_memory(core, where, DUMP_BYTES, seen, TYNSEL_SEG_DATA)
        != DUMP_BYTES) {
        fprintf(stderr, "STATE at 0x%lx: the model refused the read\n", where);
        return;
    }
    for (i = 0; i < DUMP_BYTES; i += 8) {
        fprintf(stderr, "STATE at 0x%lx +%02lx:", where, (unsigned long) i);
        for (j = i; j < i + 8 && j < DUMP_BYTES; j++)
            fprintf(stderr, " %02x", seen[j]);
        fprintf(stderr, "\n");
    }
}

static void usage(const char *program)
{
    fprintf(stderr,
            "usage: %s [-F audio-in] [-o modulation-out] [-m text] [-S address-file] [-P part] -L library elf\n",
            program);
}

static void report_and_exit(int status)
{
    if (model != NULL && api.halt_reason != NULL) {
        int reason = api.halt_reason(model);
        if (reason)
            fprintf(stderr, "sim-lemta: the model's reason for stopping: %d\n", reason);
    }

    if (model != NULL && api.model_dtor != NULL)
        api.model_dtor(model); // the factory's business, and exit cannot undo it

    fprintf(stderr, "sim-lemta: %u samples in, %u modulation bytes captured, %u bytes decoded, host link read by the firmware: %s, cpu interrupt flag ever 0x%02x\n",
            samples_in, modulation_written, bytes_decoded,
            host_link_read ? "yes" : "no", (unsigned) (cpu_flag_seen & 0xffu));

    exit(status);
}

// A SIGSEGV from inside the model library is the one failure this gate can
// hit that no return code reports: the Verilated C++ in the pack's shared
// library can walk off its own array when the firmware drives it past a
// limit. Print where it landed, resolved against the library's exported
// symbols, then let the default handler produce the core-dump status the
// caller already distinguishes. The instruction register is read from the
// signal's saved context, which needs the x86-64 Linux layout the Docker
// image runs under; elsewhere this still compiles and just reports the signal.
static void crash_trace(int signum, siginfo_t *siginfo, void *context)
{
    (void) signum;
    (void) siginfo;
    fflush(stdout);
#if defined(__linux__) && defined(__x86_64__)
    ucontext_t *saved = (ucontext_t *) context;
    void *fault = (void *) saved->uc_mcontext.gregs[REG_RIP];
    Dl_info info;
    if (dladdr(fault, &info) && info.dli_sname != NULL)
        fprintf(stderr, "sim-lemta: SIGSEGV in %s at %s (+0x%lx)\n",
            info.dli_sname, info.dli_fname,
            (unsigned long) ((char *) fault - (char *) info.dli_saddr));
    else
        fprintf(stderr, "sim-lemta: SIGSEGV at %p (unresolved)\n", fault);
#else
    fprintf(stderr, "sim-lemta: caught signal %d\n", signum);
    (void) context;
#endif
    signal(SIGSEGV, SIG_DFL);
    raise(SIGSEGV);
}

int main(int argc, char **argv)
{
    const char *audio_in_path = NULL;
    const char *audio_out_path = NULL;
    const char *address_path = NULL;
    const char *library_path = NULL;
    const char *elf_path = NULL;
    const char *part_name = "ATtiny412"; // -P overrides; the model looks the
                                         // part up in the descriptions that ship
                                         // inside the same pack
    void *handle;

    for (;;) {
        int option = getopt(argc, argv, "F:o:m:S:L:P:h");
        if (option < 0)
            break;
        switch (option) {
            case 'F': audio_in_path = optarg; break;
            case 'o': audio_out_path = optarg; break;
            case 'm': host_text = optarg; host_length = strlen(optarg); break;
            case 'S': address_path = optarg; break;
            case 'L': library_path = optarg; break;
            case 'P': part_name = optarg; break;
            default: usage(argv[0]); exit(EXIT_FAILURE);
        }
    }

    if (argc - optind != 1 || library_path == NULL || address_path == NULL) {
        usage(argv[0]);
        exit(EXIT_FAILURE);
    }

    // The handshake diagnostic's switch, read once here so the event loop's
    // per-step path only tests a bool.
    handshake_on = getenv("TYNSEL_HANDSHAKE") != NULL;
    elf_path = argv[optind];

    if (audio_in_path != NULL && (audio_in = fopen(audio_in_path, "rb")) == NULL) {
        fprintf(stderr, "sim-lemta: cannot read the recorded audio: %s\n", strerror(errno));
        exit(EXIT_FAILURE);
    }
    if (audio_in == NULL)
        audio_in = stdin;

    if (audio_out_path != NULL && (audio_out = fopen(audio_out_path, "wb")) == NULL) {
        fprintf(stderr, "sim-lemta: cannot write the modulation: %s\n", strerror(errno));
        exit(EXIT_FAILURE);
    }

    FILE *elf = fopen(elf_path, "rb");
    if (elf == NULL) {
        fprintf(stderr, "sim-lemta: cannot read the firmware: %s\n", strerror(errno));
        exit(EXIT_FAILURE);
    }

    handle = dlopen(library_path, RTLD_NOW | RTLD_GLOBAL);
    if (handle == NULL) {
        fprintf(stderr, "sim-lemta: %s\n", dlerror());
        exit(EXIT_FAILURE);
    }

    // The version the pack's model and this driver must agree on, checked
    // before a single entry point is resolved, the way the interface asks.
    api.api_version = (int (*)(void)) dlsym(handle, "model_api_ver");
    if (api.api_version == NULL) {
        fprintf(stderr, "sim-lemta: %s has no model_api_ver\n", library_path);
        exit(EXIT_FAILURE);
    }
    if (api.api_version() != TYNSEL_INTERFACE_VERSION) {
        fprintf(stderr, "sim-lemta: the model answered API version %d, this driver wants %d\n",
                api.api_version(), TYNSEL_INTERFACE_VERSION);
        exit(EXIT_FAILURE);
    }

    api.model_ctor = (void *(*)(const char *)) dlsym(handle, "model_ctor");
    api.model_dtor = (void (*)(void *)) dlsym(handle, "model_dtor");
    api.get_core = (void *(*)(void *, unsigned int)) dlsym(handle, TYNSEL_GET_CORE);
    api.reset = (int (*)(void *, int)) dlsym(handle, TYNSEL_RESET);
    api.step = (int (*)(void *, int)) dlsym(handle, TYNSEL_STEP);
    api.halt_reason = (int (*)(void *)) dlsym(handle, TYNSEL_GET_HALT_REASON);
    api.core_init = (int (*)(void *)) dlsym(handle, TYNSEL_CORE_INIT);
    api.peek_reg = (int (*)(void *, int, unsigned long *)) dlsym(handle, TYNSEL_PEEK_REG);
    api.read_memory = (int (*)(void *, unsigned long, unsigned long, unsigned char *, int))
                      dlsym(handle, TYNSEL_READ_MEMORY);
    api.write_memory = (int (*)(void *, unsigned long, unsigned long, unsigned char const *, int))
                       dlsym(handle, TYNSEL_WRITE_MEMORY);

    if (api.model_ctor == NULL || api.model_dtor == NULL
        || api.get_core == NULL || api.reset == NULL || api.step == NULL || api.halt_reason == NULL
        || api.core_init == NULL || api.peek_reg == NULL || api.read_memory == NULL
        || api.write_memory == NULL) {
        fprintf(stderr, "sim-lemta: %s\n", dlerror());
        exit(EXIT_FAILURE);
    }

    // The interface's C factory: the model's size and layout are the
    // library's business, so the driver asks for a device by the part's
    // name, and the descriptions that ship inside the pack answer to it.
    // A name the pack has no description for comes back NULL, which is
    // reported rather than guessed at.
    model = api.model_ctor(part_name);
    if (model == NULL) {
        fprintf(stderr, "sim-lemta: %s has no model of %s\n", library_path, part_name);
        exit(EXIT_FAILURE);
    }
    core = api.get_core(model, 0);
    if (core == NULL) {
        fprintf(stderr, "sim-lemta: the device answered no core\n");
        report_and_exit(EXIT_FAILURE);
    }

    if (api.core_init(core) < 0) {
        fprintf(stderr, "sim-lemta: the core refused initialization\n");
        report_and_exit(EXIT_FAILURE);
    }

    read_link_addresses(address_path);
    load_elf(elf);
    fclose(elf);

    if (api.reset(model, TYNSEL_RT_AT_START) < 0) {
        fprintf(stderr, "sim-lemta: the device refused the start\n");
        report_and_exit(EXIT_FAILURE);
    }

    // The cells the demodulator's coefficient loads answer, read before the
    // firmware has run enough to make its own arithmetic the explanation.
    if (getenv("TYNSELCOEFF"))
        dump_coefficient_cells(strtoul(getenv("TYNSELCOEFF"), NULL, 0));

    struct sigaction crash_action;
    memset(&crash_action, 0, sizeof crash_action);
    crash_action.sa_sigaction = crash_trace;
    crash_action.sa_flags = SA_SIGINFO;
    sigemptyset(&crash_action.sa_mask);
    sigaction(SIGSEGV, &crash_action, NULL);

    // The waveform's first sample is parked before the event loop, and the
    // pump counter is taken at the same instant: the model's own ADC conversion
    // pumps the firmware's decoder inside the setup spin (see pump_if_consumed),
    // so a cell that is still unwritten when the first pump lands shifts the
    // waveform against the demodulator's sampling window. Both go AFTER that
    // spin, not before it, and that ordering is measured: the struct lives in
    // .bss, the C runtime clears the RAM on its way to main, and a sample
    // parked before the spin is back at zero by the time the first firing looks
    // at it, with the two counts cleared along with it, which leaves every
    // firing declining a measurement and the run never advancing past the value
    // it started with. The counts gate is what makes the later park safe: the
    // conversions inside the spin find reads and parks equal, so they read the
    // cell without consuming a waveform value startup is about to clear.
    await_setup();

    reads_seen = read_word(HOST_FIELD(reads));
    if (next_sample(&pending_sample)) {
        write_word(HOST_FIELD(sample), (uint16_t) pending_sample);
        last_pending = pending_sample; // the seed is what the first firing consumes
        // Count the seed sample as parked so the gate opens: the first firing
        // after this point finds reads != parks and consumes it. The spin's
        // firings already ran with reads == parks == 0, so startup consumed
        // nothing, and this is the one park the counts gate was waiting for.
        write_word(HOST_FIELD(parks), (uint16_t) ++parks_made);
    }

    offer_host_text();

    while (! stopped)
        exchange();

    // Whatever waveform value the model's DAC cell still holds after the
    // final event belongs to channel 0's audio too, and draining the reply
    // buffer flushes the demod direction's bytes to stdout.
    capture_modulation();
    drain_host_reply();

    // The state the demodulator ended in, read straight out of the model's RAM
    // rather than through the accessor the firmware publishes it by.
    if (getenv("TYNSELSTATE"))
        dump_state_cells(strtoul(getenv("TYNSELSTATE"), NULL, 0));

    report_and_exit(EXIT_SUCCESS);
}
