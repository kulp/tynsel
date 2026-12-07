/*
 * Copyright (c) 2020 Darren Kulp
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

#include "coeff.h"
#include "decode.h"
#include "encode.h"
#include "host.h"
#include "sine.h"
#include "state.h"

#include <stddef.h> // for NULL

#include <avr/eeprom.h>
#include <avr/interrupt.h>
#include <avr/io.h>
#include <avr/sleep.h>

// The clock arithmetic. The oscillator this part provides is 20 MHz (the clock
// controller selects it with CLKCTRL_CLKSEL_OSC20M_gc), and the prescaler divides
// the system clock by 2 * 10, which puts it at 1 MHz. Neither peripheral can be
// fed the sample rate directly: the ADC samples on a pre-scaled copy of this
// clock, and the DAC writes whatever the loop hands it.
#define OSCILLATOR_HZ (20000000UL)
#define CLOCK_PRESCALE_DIVISOR (20UL)
#define CLOCK_MASTER_HZ (OSCILLATOR_HZ / CLOCK_PRESCALE_DIVISOR)

#if CLOCK_MASTER_HZ < 50000 || CLOCK_MASTER_HZ > 1500000
#error "the system clock must stay inside the ADC's 50 kHz to 1.5 MHz window"
#endif
#if CLOCK_MASTER_HZ % SAMPLE_RATE
#error "the system clock must divide into SAMPLE_RATE exactly"
#endif

// Carrier to inject before the modem offers its first byte, in bit-times: one
// bit-time measured as the shortest lead-in the far end can demodulate the first
// start bit from, and eight chosen for margin over that.
#define CARRIER_LEAD_IN_BITS 8
#define HOST_BUFFER_BYTES 8
#define HOST_BUFFER_MASK (HOST_BUFFER_BYTES - 1)
#define CARRIER_LEAD_IN_SAMPLES (CARRIER_LEAD_IN_BITS * SAMPLES_PER_BIT)

// The framing carried on the audio path in both directions, and the tuning
// the receiver filters that path with: both are configuration, and the teletype's
// own modem datasheet keeps configuration off the board, in EEPROM, so both are
// declared EEMEM here. On this part the EEPROM is not in the address space an
// ordinary load uses: the linker puts the .eeprom section at the fiction
// 0x810000, whose near pointer is zero, and zero would reach the cells the
// fused map and the fuse region occupy, which the C runtime clears on its way
// to main. avr-libc's accessor is the thing that knows the difference. For this
// MCU its block read subtracts 0xEC00 from the pointer, measured out of the
// linked ELF, which is the datasheet's rule that the EEPROM is mapped into data
// space at 0x1400, and a load at that cell is the only one that finds the bytes
// the linker wrote. So what the modem uses is a RAM copy filled by that accessor
// once at startup, which also keeps the EEPROM's interface out of the decoder's
// per-sample reads. The modem never writes its framing, so it gains nothing from
// the EEPROM's writeability.
static SERIAL_CONFIG tt_serial;

static const SERIAL_CONFIG tt_serial_eemem EEMEM = { SERIAL_CONFIG_BELL103_INIT };

// The framing the host side of the wire carries, kept where the datasheet says
// configuration lives. Nothing in the firmware reads it: the host link's own
// buffer is what the queue works from, and this is the record of what the far
// end types, which is why it survives the link at all.
static const SERIAL_CONFIG host_serial_eemem EEMEM __attribute__((used)) = {
    .data_bits   = 8,
    .parity_bits = 0,
    .stop_bits   = 1,
};

static const enum channel incoming_channel = CHAN_ONE;
static const enum channel outgoing_channel = CHAN_ZERO;

static AUDIO_CONFIG incoming;

static const AUDIO_CONFIG incoming_eemem EEMEM = {
    .channel     = incoming_channel,
    .window_size = 8,
    .threshold   = 256,
    .hysteresis  = 10,
    .offset      = 12,
};

// The configuration the decoder works from, read out of EEPROM into RAM before
// the first sample. On this part an EEMEM address is only reachable through
// avr-libc's accessor, whose mapping puts the bytes in a cell an ordinary load
// of the EEMEM pointer would not reach (see the framing above), and the decoder
// reads these fields once per sample, which is no place for an EEPROM read.
static void load_configuration(void)
{
    eeprom_read_block(&tt_serial, &tt_serial_eemem, sizeof tt_serial);
    eeprom_read_block(&incoming, &incoming_eemem, sizeof incoming);
}

// These flags will be tripped by interrupt handlers
typedef struct {
    bool sample_ready:1;
    unsigned :7;
} INTERRUPT_FLAGS;
static volatile INTERRUPT_FLAGS interrupt_flags;
static volatile INTERRUPT_FLAGS *flags = &interrupt_flags;

#if defined(TYNSEL_SIM_LEMTA)
// The pack's own model of this part raises the ADC's result flag and holds it
// raised until the handler acknowledges the measurement, and the datasheet's
// rule for that acknowledgment is the read of the result: reading ADC0.RES
// clears RESRDY. The write to INTFLAGS this macro used to make left the flag
// raised, so the handler re-fired without ever reaching the pump (the
// interrupt storm the pc trace recorded). The model's own conversion answers
// zero in the result and the waveform the decoder demodulates comes from
// host_sample() instead, so the handler reads the result only to acknowledge
// the flag and discards it. The plain simulator and the libsimavr path clear
// the flag themselves, because their stand-in peripherals have no flag of
// their own to hold, so this expands to nothing there.
#define TYNSEL_ADC0_RESULT_CLEARED() do { volatile uint16_t acked = ADC0.RES; (void) acked; } while (0)
#else
#define TYNSEL_ADC0_RESULT_CLEARED() ((void) 0)
#endif

ISR(ADC0_RESRDY_vect)
{
    flags->sample_ready = true;
    TYNSEL_ADC0_RESULT_CLEARED();
}

decode_init CAT(decode_state_init,DECODE_BITS);
decode_pumper CAT(pump_decoder,DECODE_BITS);
decode_fini CAT(decode_state_fini,DECODE_BITS);
#if defined(TYNSEL_SIM_LEMTA)
decode_dumper CAT(dump_decode_state,DECODE_BITS);
#endif

encode_pusher CAT(encode_bytes,ENCODE_BITS);
encode_pusher CAT(encode_carrier,ENCODE_BITS);
sines_init CAT(init_sines,ENCODE_BITS);

static void init(BYTE_STATE *bs, DECODE_STATE **ds)
{
    // The framing and the tuning have to be in RAM before the first pump reads
    // them, and the peripherals below are what starts the samples arriving.
    load_configuration();

#if defined(TYNSEL_SIM_LEMTA)
    // The pack's model of this part is the part: its ADC measures on command
    // and only while one of the part's oscillators runs, and the modern family
    // register sets the toolchain types these peripherals with carry no
    // waveform clocking fields at all. So the clock master is pointed at the
    // 32 kHz oscillator with the prescaler off, the ADC is enabled with its
    // result ready interrupt selected, and the DAC is enabled with its output
    // enabled. These are the cells the toolchain's own device header names for
    // this part, which is the map the model answers to, and the model's
    // conversion takes a few dozen core cycles: that is what spaces the
    // samples, rather than the tick count the datasheet's waveform clocking
    // would have set.
    CLKCTRL.MCLKCTRLA = CLKCTRL_CLKSEL_OSCULP32K_gc;
    CLKCTRL.MCLKCTRLB = 0;
    ADC0.CTRLA = ADC_ENABLE_bm;
    ADC0.INTCTRL = ADC_RESRDY_bm;
    DAC0.CTRLA = DAC_ENABLE_bm | DAC_OUTEN_bm;
#else
    // The clock controller is what paces the loop on this part: the 412's
    // oscillator runs at 20 MHz and the prescaler divides the system clock by
    // 2 * 10, which is the 1 MHz CLOCK_MASTER_HZ the sample loop counts on.
    // Neither peripheral can be fed the sample rate directly.
    CLKCTRL.MCLKCTRLA = CLKCTRL_CLKSEL_OSC20M_gc;
    CLKCTRL.MCLKCTRLB = CLKCTRL_PEN_bm | CLKCTRL_PDIV_10X_gc;

    // The ADC has no tick-count fields on this part: its sampling clock is
    // the system clock pre-scaled by a power of two, so 2^7 ticks of 1 MHz is
    // the cadence it can hold, which is 7812.5 Hz rather than the 8 kHz the
    // encoder is told to generate at. RESRDY is the event that releases the
    // modem from sleep. The datasheet's ADC arms that event with an INTCTRL
    // write, and the ELF's device layer has no such field to write it to, so
    // the arming is not made here; the daemon simulator's header does carry
    // the field, but as one of the inert bytes that stand in for silicon.
    ADC0.CTRLA = ADC_ENABLE_bm;
    ADC0.CTRLC = ADC_PRESC_0_bm | ADC_PRESC_1_bm | ADC_PRESC_2_bm;

    // The DAC has no clocked write mode here either: enabling it with its
    // output buffer is the whole setup, and each DATA write is one sample out.
    DAC0.CTRLA = DAC_ENABLE_bm | DAC_OUTEN_bm;
#endif

    // Idle sleep parks the CPU between samples and leaves the peripherals running,
    // which is the datasheet's first sleep mode; deep sleep would cost the
    // decoder and encoder state, both of which live in RAM.
    set_sleep_mode(SLEEP_MODE_IDLE);

    // The SLEEP instruction only wakes when an interrupt handler is waiting,
    // so the interrupt enable flag has to be set before the first park or the
    // modem sleeps forever: the datasheet's sleep section and avr-libc's sleep
    // header both say so, and only a build against the real headers can hear
    // it, which is why src/sim/top.c has never needed it.
    sei();

    sines_init *init_sines = CAT(init_sines,ENCODE_BITS);

    init_sines(&bs->bit_state.sample_state.quadrant, 1.0 /* ignored */);

    decode_init *init_decoder = CAT(decode_state_init,DECODE_BITS);
    *ds = init_decoder();
}

_Noreturn static void run(BYTE_STATE *bs, DECODE_STATE *ds)
{
    decode_pumper *pump_decoder = CAT(pump_decoder,DECODE_BITS);
    encode_pusher *encode_bytes = CAT(encode_bytes,ENCODE_BITS);
    encode_pusher *encode_carrier = CAT(encode_carrier,ENCODE_BITS);
#if defined(TYNSEL_SIM_LEMTA)
    decode_dumper *dump_state = CAT(dump_decode_state,DECODE_BITS);
#endif

    uint16_t lead_in = CARRIER_LEAD_IN_SAMPLES;

    // The encoder holds one byte of lookahead and refuses an offer while that
    // slot is occupied, which is the state an offer meets in the middle of a
    // character. So the link is drained into a queue here and a byte is offered
    // until the encoder takes it: a byte that arrives while another is in flight
    // has somewhere to wait.
    char queue[HOST_BUFFER_BYTES];
    uint8_t head = 0;
    uint8_t queued = 0;

    bool sending = false;
    char byte = 0;

    while (true) {
        if (! flags->sample_ready) {
#if defined(TYNSEL_SIM_LEMTA)
            // The model does not wake the CPU from sleep to dispatch an
            // interrupt: measured, a CPU parked at the sleep instruction
            // never answers a raised flag, so every event after the first
            // would die there. The sim build busy-waits on the flag instead.
            // On the part this stays sleep_mode(), where an interrupt is a
            // legal way to wake.
            continue;
#else
            sleep_mode();
            continue;
#endif
        }
        flags->sample_ready = false;

        char received = 0;
        DECODE_DATA_TYPE audio_in = 0;
        // A demodulation is worth running only when it has a waveform measurement
        // of its own; `worth_pumping` says whether this firing carries one, and
        // the pump is gated on it below.
        bool worth_pumping = true;
#if defined(TYNSEL_SIM_LEMTA)
        // The handler acknowledges the measurement by clearing the flag this
        // model keeps raised, which is TYNSEL_ADC0_RESULT_CLEARED above, so
        // nothing here has to read the result register for its sake. The
        // waveform the decoder demodulates comes from host_sample(), because
        // this model owns the register's high byte, the sign this decoder
        // reads, and would corrupt a waveform taken from it. That firing
        // happens about three times per waveform sample the driver parks, so
        // the return value is what keeps one measurement from being
        // demodulated twice, which stretches the waveform.
        worth_pumping = host_sample(&audio_in) != 0;
        // The handshake diagnostic (the driver's TYNSEL_HANDSHAKE): record the
        // caller's own view of the decision before the pump is gated on it.
        host_diag_wp(worth_pumping);
#else
        audio_in = (DECODE_DATA_TYPE) ADC0.RES;
#endif
        // The pump's return value is the character-complete signal, and the
        // byte it hands over is meaningful only with it; keeping the two apart
        // matters below, where a framed zero byte has to echo as readily as a
        // framed 'A'. The pump itself is only worth running when this firing
        // carries a measurement of its own, which `worth_pumping` says.
        bool framed = false;
        framed = worth_pumping && pump_decoder(&tt_serial, &incoming, COEFF_PAIR(incoming_channel),
                              ds, &audio_in, &received);
        if (framed)
            host_write(received);
#if defined(TYNSEL_SIM_LEMTA)
        if (worth_pumping) {
            int locked, off, mod, filt_a, filt_b;
            unsigned bit, pwr_a, pwr_b;

            dump_state(ds, &locked, &off, &bit, &mod, &pwr_a, &pwr_b, &filt_a, &filt_b);
            host_trace(locked, off, bit, mod, pwr_a, pwr_b, filt_a, filt_b);
        }
#endif

        while (queued < HOST_BUFFER_BYTES &&
               host_read(&queue[(head + queued) & HOST_BUFFER_MASK]))
            queued++;

        if (lead_in)
            lead_in--;
        else if (! sending && queued) {
            byte = queue[head];
            head = (head + 1) & HOST_BUFFER_MASK;
            queued--;
            sending = true;
        }

        // Exactly one encoder call runs per sample. encode_bytes emits the
        // current bit's sample whether or not it takes the offered byte, so a
        // refused offer must not also run encode_carrier: that would advance
        // the waveform a second sample and write only the second, playing
        // every but the final character of a burst at half length. sending
        // is only ever set once the lead-in has counted down, so it alone
        // distinguishes modulating a byte from holding carrier.
        ENCODE_DATA_TYPE out = 0;
        if (sending) {
            if (encode_bytes(&tt_serial, bs, true, outgoing_channel, byte, &out))
                sending = false;
        } else {
            encode_carrier(&tt_serial, bs, true, outgoing_channel, 0, &out);
        }

        DAC0.DATA = (register8_t)out;

        // Nothing starts a conversion here. The datasheet's ADC would do it
        // with a COMMAND write of STCONV, a field the ELF's device layer does
        // not model, and both simulators supply the measurement with the clock
        // event themselves: src/sim/top.c stores the sample and calls the
        // handler, src/sim-avr/sim-avr-top.c writes the ADC cell and raises
        // the vector.
    }
}

static void fini(BYTE_STATE *bs, DECODE_STATE **ds)
{
    (void)bs;
    decode_fini *fini_decoder = CAT(decode_state_fini,DECODE_BITS);
    fini_decoder(*ds);
    *ds = NULL;
}

// The encoder and decoder state are statics rather than main's locals: on
// the emulator the address of a local comes from the core's stack region,
// which the core's own push and pop bookkeeping shares with the call
// sequence, while a static's address comes from the link and is read back
// exactly as written. Nothing on the bench depends on these being locals.
int main()
{
    static BYTE_STATE bs = { .channel = outgoing_channel };
    static DECODE_STATE *ds = NULL;

    init(&bs, &ds);
    run(&bs, ds);
    fini(&bs, &ds);
}
