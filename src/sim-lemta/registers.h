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

// The peripheral map the pack's own model of this part answers to, which is
// what src/sim-lemta/sim-lemta-top.c configures and feeds, and where the
// firmware's own peripheral writes land. Every offset here comes from the
// part description that ships inside the same pack as the model (atdf/ATtiny412.atdf:
// register-group offsets plus each register's offset within its group), and
// the toolchain's device header for this part agrees cell for cell, which is
// why this path needs no replacement modem block the way src/sim-avr/registers.h
// had to supply one.

#ifndef TYNSEL_SIM_LEMTA_REGISTERS_H_
#define TYNSEL_SIM_LEMTA_REGISTERS_H_

#include <stddef.h>
#include <stdint.h>

// The ADC and the DAC, at the addresses the part description gives them in
// the data address space. The model's peripherals are cells the CPU can also
// reach, so feeding one is a memory write. Capturing the other direction
// does not work the same way: run against the model, the firmware reads
// back a conversion of the model's own from the ADC's result register, and
// a byte written to the DAC's cell leaves the waveform the model samples
// unchanged, so the waveform crosses on the libsimavr gate and not here.
// That asymmetry is observed behaviour, established by the register probes
// and by a full audio run that modulated nothing, not a guess about the
// model's internals. The clock master needs no cell here: its oscillator is
// the model's own business, and only the firmware's init touches it,
// through the toolchain's header.
#define TYNSEL_ADC0_ADDRESS 0x0600
#define TYNSEL_DAC0_ADDRESS 0x0680

// Offsets within the ADC's register group, from the same description: the
// enable flag, the command that starts one conversion, the interrupt select
// and its flag, and the measurement result, which is 16 bit wide exactly
// as on the target, which is why this path builds the same 16 bit decoder
// the libsimavr gate builds.
// A conversion runs only while an oscillator drives the clock master, and the
// driver can start none: a write to the command cell leaves it reading 0x00.
// It therefore hands the model a raised readiness flag, the way a measurement
// landing does on the target, and the model's own oscillator-driven conversions
// are what the CPU answers. The result cell stays untouched: the part's
// description marks both result cells rw="R", so a CPU-side write is dropped,
// and a sweep over every mux channel, DAC waveform value, prescaler and
// accumulation mode found the conversion answering the CPU's read with 0x0000
// whatever the DAC holds, so the waveform reaches the decoder through the
// driver's RAM park instead.
#define TYNSEL_ADC0_CTRLA_OFFSET 0x00
#define TYNSEL_ADC0_COMMAND_OFFSET 0x08
#define TYNSEL_ADC0_INTCTRL_OFFSET 0x0a
#define TYNSEL_ADC0_INTFLAGS_OFFSET 0x0b
#define TYNSEL_ADC0_RES_OFFSET 0x10

// The one enable flag worth checking from the driver: a firmware that never
// enabled the ADC loses its samples here exactly as it would on the target,
// and the check belongs to the driver for the same reason src/sim-avr/sim-avr-
// top.c makes it.
#define TYNSEL_ADC0_ENABLE_BIT 0
#define TYNSEL_ADC0_START_BIT 0
#define TYNSEL_ADC0_RESRDY_BIT 0

// The DAC's digital value: what the firmware modulates on the target. The
// driver no longer records it, because on this model the modulation never
// appears at the host link. The enable flag and the output enable are the
// fields the firmware writes.
#define TYNSEL_DAC0_CTRLA_OFFSET 0x00
#define TYNSEL_DAC0_DATA_OFFSET 0x01

// The datasheet numbers its interrupt vectors, and the part description
// lists the ADC's result ready event at 17, which is the vector avr-libc
// installs the firmware's handler at. The driver raises that event by
// setting the readiness flag in the part's interrupt-flags cell rather than
// registering a handler of its own the way src/sim-avr/sim-avr-top.c does:
// the model's CPU consults the interrupt cells as it runs, and the number
// is recorded here because the firmware's ISR, not the driver, is what
// answers to it.
#define TYNSEL_ADC0_RESRDY_VECTOR 17

// The ELF links the data address space above its own, the same fiction src/sim-
// avr/sim-avr-top.c strips before handing an address to the core: the 0x800000
// bit is the segment's claim on the space, not part of the address the CPU
// uses. The model's own RAM starts where this part's description says.
// The other end of the modem: the two RAM buffers the firmware's host_read
// and host_write keep their bytes in, at the address the ELF publishes for
// this struct. The model gives this part 256 bytes of RAM and the firmware's
// call stack grows down into these fields, so the buffers stay small: 8 bytes
// holds one offered burst and the bytes one sample can decode, since the
// driver drains the reply buffer after every event. host_write guards against
// overflow the same way src/sim-avr/host.c does, so a longer reply than the
// queue can hold is dropped, not run off the end of the RAM.
#define TYNSEL_HOST_BUFFER_BYTES 8

struct tynsel_sim_host {
    // The waveform measurement the driver parks for the lemta build's firmware
    // to demodulate, and the diagnostic echo of what the firmware's host_sample
    // actually read back. Both sit at the bottom of the struct, the end farthest
    // from the firmware's call stack, which grows down from the top of the
    // part's 256 bytes of RAM into the fields above; a cell nearer the top
    // would be overwritten by a live stack frame between the driver's park
    // and the firmware's read.
    int16_t sample;                         // one waveform measurement parked
    int16_t echo;                           // host_sample's read-back, diagnostic
    // The model raises the ADC's handler about three times for every waveform
    // sample, so not every firing has a measurement of its own. parks counts
    // the samples the driver has parked, reads the ones the firmware has taken,
    // and the difference is what host_sample() uses to say whether this firing
    // is worth demodulating; the driver watches reads for its own advance.
    int16_t parks;                          // waveform samples the driver parked
    int16_t reads;                          // samples taken, the advance signal
    int16_t trace;                          // decoder lock/off/bit, diagnostic
    int16_t mod;                            // modulation integrator, diagnostic
    uint16_t pwr_a;                         // channel-0 Goertzel power, diagnostic
    uint16_t pwr_b;                         // channel-1 Goertzel power, diagnostic
    int16_t filt_a;                         // channel-0 filter accumulator, diagnostic
    int16_t filt_b;                         // channel-1 filter accumulator, diagnostic
    uint16_t in_len;                        // bytes the host last offered
    uint8_t in_buf[TYNSEL_HOST_BUFFER_BYTES];
    uint16_t out_len;                       // bytes waiting for the host
    uint16_t out_overflow;                  // bytes dropped for want of room
    uint8_t out_buf[TYNSEL_HOST_BUFFER_BYTES];
    // The handshake diagnostic the TYNSEL_HANDSHAKE run reads back: what the
    // firmware's host_sample saw before it decided, what it returned, and what
    // the caller made of that return. At the struct's tail, the end nearest the
    // firmware's stack, so a stack excursion that scribbled on the mailbox would
    // corrupt these too -- which is the measurement, not a defect.
    int16_t diag_reads;                     // reads as host_sample saw it, pre-call
    int16_t diag_parks;                     // parks as host_sample saw it, pre-call
    int16_t diag_ret;                       // host_sample's return value
    int16_t diag_wp;                        // the caller's worth_pumping
};

// The data fiction the ELF links the RAM above: the same subtraction the
// program headers and the published host-link address come off, so the
// struct's own address and the driver's reads land in the same cell.
#define TYNSEL_DATA_FICTION 0x800000u

#endif
