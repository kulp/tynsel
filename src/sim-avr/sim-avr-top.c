/*
 * Copyright (c) 2026 Darren Kulp
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to
 * deal in the Software without restriction, including without limitation the
 * rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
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

// The simulator that runs the real ELF. src/sim/top.c replaces the peripherals
// with its own structs; this file keeps them honest: it runs the compiled
// firmware on a libsimavr core, and because simavr models no part with this
// one's ADC, DAC and clock, the two things the firmware needs from those
// peripherals (a measurement every event, and a clock event to wake it up)
// are supplied by hand through the same accessors the CPU itself uses.
//
// Two properties of the part make this possible, both of them documented by
// the microcontroller datasheet in soylent's datasheets/: the peripherals
// answer to ordinary RAM addresses, so writing to the ADC's result register is
// what feeding a measurement is; and EEPROM is direct linked, so the config
// structs declared EEMEM are reached by an ordinary load rather than the emulated
// EEPROM the AVR family's ioctl interface would use, and the load that finds
// them is the one avr-libc's accessor computes, at the cell the datasheet's
// EEPROM mapping puts the section in. That is why this file loads the ELF's
// .eeprom segment itself rather than trusting an address to line up.
//
// It is a drop-in for sim-top: the same -F, -o and -m options, the same stdout,
// the same byte counts, and scripts/test-sim-avr.sh runs the same two directions
// scripts/test-sim.sh does, firmware and all.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <getopt.h>
#include <limits.h>

#include <sim_avr.h>
#include <sim_elf.h>
#include <sim_interrupts.h>

#include "registers.h"

// The ELF names the firmware was built for, and the closest part simavr has
// a core for, in the order they should be tried. simavr 1.8 has no core for
// this part at all; the fallbacks run the same instructions in a bigger
// address space, and the firmware never touches a register the fallback parts
// model differently.
static const char *const core_names[] = { "attiny412", "attiny4313", "attiny1634" };

// The runaway guard, measured one park at a time: the firmware parks once an
// audio sample, and one sample costs the core 3042 cycles on the gate's
// waveform, 2725 of them before the demodulator started summing its power
// reading out of the window instead of carrying it. A firmware that never
// parks again is a property of one wait, so the guard is too. Held to the
// whole run instead, the same constant failed a run that was merely more
// expensive: 2^26 cycles ran out 491 samples from the end of a 22546-sample
// waveform, at 67109467 cycles spent.
#define CYCLES_PER_PARK_CAP (1u << 16)

static FILE *audio_in;
static FILE *audio_out;
static const char *host_text;
static size_t host_length;

static elf_firmware_t firmware;
static avr_t *core;
static avr_int_vector_t adc_vector;
static uint16_t host_base; // where the ELF's tynsel_sim_host landed
static bool stopped;       // the recorded audio ended
static bool offered;       // the -m burst has reached the ELF's input buffer
static bool echo_asked;    // -e was given, so the ELF's echo cell must be set
static const char *eeprom_image;  // -E names the ELF's EEPROM image, which the
                                   // ELF itself carries no loadable segment for
static unsigned long parks;
static int last_state;
static uint16_t echo_cell; // where the ELF's tynsel_sim_echo landed
static avr_cycle_count_t cycles_at_park; // the cycle count the last park saw

static unsigned int samples_in, samples_out, bytes_decoded, bytes_sent;


static void report_and_exit(int status)
{
    fprintf(stderr, "sim-avr: %u samples in, %u samples out, %u bytes decoded, "
            "%u bytes sent, %lu parks, final state %d\n",
            samples_in, samples_out, bytes_decoded, bytes_sent, parks, last_state);

    if (audio_out)
        fclose(audio_out);

    exit(status);
}

// The ELF's link-time addresses are segment fictions; the CPU sees them
// modulo its own address space, which is what avr_core_watch_* want.
static uint16_t cpu_address(uint32_t linked)
{
    return (uint16_t) linked;
}

// Where the firmware's own EEPROM accessor reads an EEMEM address from. It is
// not the address the pointer holds: avr-libc's block read for this MCU
// subtracts 0xEC00 from the pointer before it copies, which is the datasheet's
// rule that the EEPROM is mapped into data space at 0x1400. Measured out of a
// linked ELF rather than read off a datasheet, because the constant belongs to
// the library object the ELF was linked with, and it is that object's arithmetic
// this driver has to agree with.
#define EEPROM_MAP_OFFSET 0xEC00u

static uint16_t eeprom_cell(uint32_t linked)
{
    return (uint16_t) (cpu_address(linked) - EEPROM_MAP_OFFSET);
}

static uint8_t read_ram(uint16_t address)
{
    return avr_core_watch_read(core, address);
}

static void write_ram(uint16_t address, uint8_t value)
{
    avr_core_watch_write(core, address, value);
}

static uint16_t read_ram_16(uint16_t address)
{
    return (uint16_t) (read_ram(address) | (read_ram(address + 1) << CHAR_BIT));
}

static void write_ram_16(uint16_t address, uint16_t value)
{
    write_ram(address, (uint8_t) value);
    write_ram(address + 1, (uint8_t) (value >> CHAR_BIT));
}

// The host link lives in the ELF's RAM, so these reach through the symbol
// table's address for it. The field layout is the one src/sim-avr/registers.h
// shares with src/sim-avr/host.c.
#define HOST_FIELD(field) (host_base + offsetof (struct tynsel_sim_host, field))

// What the firmware has heard, in order, the way src/sim/top.c prints it.
static void drain_host_reply(void)
{
    uint16_t waiting = read_ram_16(HOST_FIELD(out_len));
    uint8_t heard;

    for (uint16_t i = 0; i < waiting; i++) {
        heard = read_ram(HOST_FIELD(out_buf) + i);
        if (fwrite(&heard, 1, 1, stdout) != 1)
            report_and_exit(EXIT_FAILURE);
        bytes_decoded++;
    }

    write_ram_16(HOST_FIELD(out_len), 0);
}

// Samples arrive as the pairs of bytes gen wrote in the host's byte order,
// which is how the firmware reads the 16 bit sample out of a 10 bit register
// once it has been scaled up, exactly as src/sim/top.c feeds it.
static bool next_sample(int16_t *sample)
{
    uint8_t pair[sizeof (int16_t)];

    if (fread(pair, 1, sizeof pair, audio_in) != sizeof pair)
        return false;

    *sample = (int16_t) (pair[0] | (pair[1] << CHAR_BIT));
    return true;
}

// The clock event. Called once per park, the way a result ready interrupt
// fires once per measurement: hand over the sample that arrived, then wake
// the firmware through the vector the firmware's handler installed itself at.
static void clock_event(void)
{
    // The firmware modulates the DAC before it parks again, so the sample
    // it wrote since the last event is still here. The first park has none.
    if (samples_in && audio_out) {
        uint8_t out_sample = read_ram(TYNSEL_DAC0_ADDRESS + offsetof (struct tynsel_dac, DATA));
        if (fwrite(&out_sample, 1, 1, audio_out) != 1)
            report_and_exit(EXIT_FAILURE);
        samples_out++;
    }

    int16_t sample = 0;
    if (! next_sample(&sample)) {
        stopped = true; // the recorded audio ended, so the run ends with it
        return;
    }

    samples_in++;

    write_ram_16(TYNSEL_ADC0_ADDRESS + offsetof (struct tynsel_adc, RES), (uint16_t) sample);

    // The datasheet's rule that a disabled ADC raises nothing: the enable
    // flag is checked here because simavr's enable regbit cannot reach a
    // register this high, so a firmware that never enabled the ADC is caught
    // rather than politely ignored.
    if (! ((read_ram(TYNSEL_ADC0_ENABLE_REG) >> TYNSEL_ADC0_ENABLE_BIT) & 1)) {
        fprintf(stderr, "sim-avr: the ADC refused the sample at event %u\n", samples_in);
        report_and_exit(EXIT_FAILURE);
    }

    // The C runtime clears the RAM on its way to main, and the vector's
    // enable flag lives in a cell that clear cannot reach, so setting it
    // once at startup is enough.
    if (! avr_raise_interrupt(core, &adc_vector)) {
        fprintf(stderr, "sim-avr: the vector refused the sample at event %u\n", samples_in);
        report_and_exit(EXIT_FAILURE);
    }
}

// The host text the way a teletype types it: one burst, drained a byte at a
// time by the firmware's queue.
static void offer_host_text(void)
{
    uint16_t length = 0;

    for (size_t i = 0; i < host_length; i++) {
        if (i >= TYNSEL_HOST_BUFFER_BYTES)
            break;
        write_ram(HOST_FIELD(in_buf) + (uint16_t) i, (uint8_t) host_text[i]);
        length++;
    }

    write_ram_16(HOST_FIELD(in_len),
                 length);
}

static void park(avr_t *avr, avr_cycle_count_t how_long)
{
    (void) how_long; // simulated time only matters to the wall clock, and nothing here waits

    // This park closes the previous wait and opens the next one, so the cycles
    // from here to the next park are one sample's worth of firmware, which is
    // what the runaway guard compares against.
    cycles_at_park = core->cycle;

    // The burst is offered here rather than at startup because the C runtime
    // clears .bss on its way to main, and the link's buffers live there. The
    // echo cell is in the same region for the same reason, so it is written in
    // the same breath: setting it before main ran would be setting a cell the
    // runtime is about to zero.
    if (! offered) {
        offered = true;
        offer_host_text();
        if (echo_asked)
            write_ram(echo_cell, 1);
    }

    parks++;

    drain_host_reply();
    clock_event();
    if (stopped)
        avr->state = cpu_Stopped;
}

// The firmware's link puts the flash, the RAM and the direct linked EEPROM
// segments at addresses inside their own regions, and avr_load_firmware
// would hand the RAM segment to the core's own RAM, which starts where the
// core's datasheet says rather than where this part's does. This loader
// places every segment where the CPU will actually read it: flash stays
// flash (including the RAM segment's copy, which the C startup copies into
// place on its own), and the direct linked EEPROM segment goes into the cell
// avr-libc's accessor maps its pointer to, because on this part the EEPROM is
// mapped into data space rather than sitting at the pointer a load of it would
// use.
//
// Classification follows avr_load_firmware's: a chunk that the ELF reader
// did not type is judged by the segment its address falls in.
static void load_firmware(void)
{
    for (fw_chunk_t *chunk = firmware.chunks; chunk; chunk = chunk->next) {
        enum mem_type type = chunk->type;
        uint32_t address = chunk->addr;

        if (type == UNKNOWN) {
            if (address < AVR_SEGMENT_OFFSET_DATA)
                type = FLASH;
            else if (address < AVR_SEGMENT_OFFSET_EEPROM)
                type = DATA;
            else if (address < AVR_SEGMENT_OFFSET_FUSES)
                type = EEPROM;
        }

        switch (type) {
            case FLASH:
            case DATA:
                // The RAM segment is loaded as flash; the C startup moves it
                // into RAM, the same way it does on the target.
                memcpy(core->flash + address, chunk->data, chunk->size);
                // The image accessors this MCU compiles to plain loads at the
                // address the linker put the section in, which for the read-only
                // sections is the part's flash mapping 0x8000 higher than the
                // address the code runs from (measured: the coefficient table
                // links at 0x9ac in flash and the ELF's own load of it is at
                // 0x89ac, where avr-libc's pgm_read_word looks). The emulator
                // answers that load from RAM, which the C runtime leaves empty,
                // so the image is copied there at load time: a decoder whose
                // coefficients read as zero never frames anything, and says so
                // by silence rather than by a wrong answer.
                memcpy(core->data + (0x8000u + cpu_address(address)),
                       chunk->data, chunk->size);
                break;
            case EEPROM:
                // Direct linked, so an ordinary load reaches these bytes - but
                // the load avr-libc's accessor computes, not the one the
                // segment's own pointer would suggest.
                for (uint32_t i = 0; i < chunk->size; i++)
                    write_ram(eeprom_cell(address + i), chunk->data[i]);
                // A cell the emulator will not take is worth naming: placing
                // the section anywhere the accessor does not read leaves the
                // config struct reading as zeros, which is a framing nothing
                // can frame rather than a wrong one. A wrong mapping constant
                // survives this check and is what the gates catch.
                for (uint32_t i = 0; i < chunk->size; i++)
                    if (read_ram(eeprom_cell(address + i)) != chunk->data[i]) {
                        fprintf(stderr, "sim-avr: the ELF's .eeprom did not reach "
                                "cell %#x\n", eeprom_cell(address));
                        report_and_exit(EXIT_FAILURE);
                    }
                break;
            default:
                if (chunk->size)
                    fprintf(stderr, "sim-avr: ignoring a %u byte segment at %#x\n",
                            chunk->size, address);
                break;
        }
    }
}

// The ELF's EEPROM content, which the linker puts in the .eeprom section at
// the fiction 0x810000 with no loadable segment covering it, so the ELF reader
// hands this driver no chunk for it the way it does for the flash and the
// RAM. The image comes in as a file, extracted by avr-objcopy the way the
// flat flash image is, and goes to the cell the firmware's own accessor maps
// that section's address to (see eeprom_cell): a plain load of the section's
// pointer reaches the fuse region instead, and reads as zeros.
#define EEPROM_IMAGE_BYTES 512

static void load_eeprom_image(const char *path)
{
    FILE *image = fopen(path, "rb");
    uint8_t bytes[EEPROM_IMAGE_BYTES];
    size_t length;

    if (! image) {
        fprintf(stderr, "cannot read %s: %s\n", path, strerror(errno));
        exit(EXIT_FAILURE);
    }
    length = fread(bytes, 1, sizeof bytes, image);
    if (! feof(image)) {
        fprintf(stderr, "sim-avr: %s's EEPROM image is over %u bytes\n",
                path, (unsigned) EEPROM_IMAGE_BYTES);
        exit(EXIT_FAILURE);
    }
    fclose(image);

    if (! length) {
        fprintf(stderr, "sim-avr: %s holds no EEPROM image\n", path);
        exit(EXIT_FAILURE);
    }

    // The section's link address, which is what the firmware's accessor starts
    // mapping from; the image is that section's contents from offset zero.
    for (size_t i = 0; i < length; i++)
        write_ram(eeprom_cell(AVR_SEGMENT_OFFSET_EEPROM + (uint32_t) i), bytes[i]);

    // A cell the emulator will not take is worth naming: a config struct that
    // reads as zeros is a framing nothing can frame, which the decoder reports
    // as silence rather than as a wrong answer. A wrong mapping constant
    // survives this check and is what the gates catch.
    for (size_t i = 0; i < length; i++)
        if (read_ram(eeprom_cell(AVR_SEGMENT_OFFSET_EEPROM + (uint32_t) i)) != bytes[i]) {
            fprintf(stderr, "sim-avr: the EEPROM image did not reach cell %#x\n",
                    eeprom_cell(AVR_SEGMENT_OFFSET_EEPROM));
            report_and_exit(EXIT_FAILURE);
        }
}

static void usage(void)
{
    fprintf(stderr, "usage: sim-avr-top [-F audio] [-o waveform] [-m text] [-e] "
                    "[-E eeprom-image] firmware.elf\n");
}

int main(int argc, char *argv[])
{
    int ch;
    audio_in = stdin;

    while ((ch = getopt(argc, argv, "F:o:m:eE:")) != -1) {
        switch (ch) {
            case 'F':
                audio_in = fopen(optarg, "rb");
                if (! audio_in) {
                    fprintf(stderr, "cannot read %s: %s\n", optarg, strerror(errno));
                    exit(EXIT_FAILURE);
                }
                break;

            case 'o':
                audio_out = fopen(optarg, "wb");
                if (! audio_out) {
                    fprintf(stderr, "cannot write %s: %s\n", optarg, strerror(errno));
                    exit(EXIT_FAILURE);
                }
                break;

            case 'm': host_text = optarg; host_length = strlen(optarg); break;

            // The one option sim-top has no twin for: it asks the ELF to repeat
            // what it demodulates, which is a property of the firmware's loop
            // rather than of the wire, so it is a cell in the ELF's RAM.
            case 'e': echo_asked = true; break;

            // The ELF's EEPROM image: this part's linker puts the section
            // at an address no loadable segment covers, so the bytes have to
            // be handed over separately, the way the flash image is.
            case 'E': eeprom_image = optarg; break;

            default: usage(); exit(EXIT_FAILURE);
        }
    }

    if (argc - optind != 1) {
        usage();
        exit(EXIT_FAILURE);
    }

    if (elf_read_firmware(argv[optind], &firmware)) {
        fprintf(stderr, "cannot read %s\n", argv[optind]);
        exit(EXIT_FAILURE);
    }

    // The core has to be the one the ELF was linked for, and if simavr does
    // not model it, one whose address space can hold the ELF's. The RAM
    // this part uses sits above every core's own, so the data region is
    // widened before avr_init allocates it.
    for (size_t i = 0; ! core && i < sizeof core_names / sizeof core_names[0]; i++)
        core = avr_make_mcu_by_name(core_names[i]);
    if (! core) {
        fprintf(stderr, "sim-avr: no simavr core for %s or any fallback\n", firmware.mmcu);
        exit(EXIT_FAILURE);
    }
    core->ramend = UINT16_MAX;
    avr_init(core);
    core->run = avr_callback_run_raw;
    core->sleep = park;

    load_firmware();

    if (eeprom_image)
        load_eeprom_image(eeprom_image);

    // The vector the firmware's handler installed itself at. Its enable
    // flag is the driver's latch in GPIOR0 bit 7, which stays set for the
    // whole run: simavr's regbit cannot name a register as high as the ADC,
    // and the datasheet's own disabled-ADC rule is enforced in clock_event
    // where the full address is available.
    adc_vector = (avr_int_vector_t) {
        .vector = TYNSEL_ADC0_RESRDY_VECTOR,
        .enable = (avr_regbit_t) {
            .reg = TYNSEL_ENABLE_LATCH_REG, .bit = TYNSEL_ENABLE_LATCH_BIT, .mask = 1
        },
    };
    avr_register_vector(core, &adc_vector);
    avr_regbit_set(core, adc_vector.enable);

    // The host link's address comes from the ELF's own symbol table, which
    // is where src/sim-avr/host.c's buffer was placed.
    for (uint32_t i = 0; ! host_base && i < firmware.symbolcount; i++)
        if (! strcmp(firmware.symbol[i]->symbol, "tynsel_sim_host"))
            host_base = cpu_address(firmware.symbol[i]->addr);
    if (! host_base) {
        fprintf(stderr, "sim-avr: %s has no host link: rebuilt with src/sim-avr/host.c?\n",
                argv[optind]);
        exit(EXIT_FAILURE);
    }

    // The echo cell is found the same way, and only looked for when -e asks
    // for it: an ELF built without src/avr-top.c's repeater mode keeps working
    // for a driver that never mentions -e, and one built with it but named
    // wrongly here is a mistake worth stopping on rather than a reflection
    // that silently never happens.
    if (echo_asked) {
        for (uint32_t i = 0; ! echo_cell && i < firmware.symbolcount; i++)
            if (! strcmp(firmware.symbol[i]->symbol, "tynsel_sim_echo"))
                echo_cell = cpu_address(firmware.symbol[i]->addr);
        if (! echo_cell) {
            fprintf(stderr, "sim-avr: %s has no echo cell: rebuilt with src/avr-top.c's "
                            "repeater mode?\n", argv[optind]);
            exit(EXIT_FAILURE);
        }
    }

    // Do not buffer either stream: the byte counts and the audio have to line
    // up with the sample that produced them.
    setvbuf(stdout, NULL, _IONBF, 0);
    if (audio_out)
        setvbuf(audio_out, NULL, _IONBF, 0);

    int state;
    while (! stopped && (last_state = state = avr_run(core)) != cpu_Stopped) {
        if (state == cpu_Crashed || core->cycle - cycles_at_park > CYCLES_PER_PARK_CAP) {
            fprintf(stderr, "sim-avr: the core stopped after %u events: "
                    "state %d pc 0x%x, %lu cycles since the last park\n",
                    samples_in, state, core->pc,
                    (unsigned long) (core->cycle - cycles_at_park));
            report_and_exit(EXIT_FAILURE);
        }
    }

    // The last modulation the firmware wrote lands after the final park.
    drain_host_reply();

    if (! stopped) {
        // simavr quit on its own (interrupts off while parked, for instance)
        // and logged why; say which run that was.
        fprintf(stderr, "sim-avr: the core quit after %u events\n", samples_in);
        report_and_exit(EXIT_FAILURE);
    }

    report_and_exit(EXIT_SUCCESS);
}
