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

// The one copy of the peripheral map, shared by src/sim-avr/avr/io.h (which
// the firmware sees through -Isrc/sim-avr) and src/sim-avr/sim-avr-top.c
// (which drives a libsimavr core and needs the same addresses and field
// offsets to push ADC0 samples into the ELF and read DAC0.DATA back out).
// The addresses and the register sets come from the microcontroller datasheet
// in soylent's datasheets/; the names of the fields and flags are the ones
// avr-libc uses for the same registers.

#ifndef TYNSEL_SIM_AVR_REGISTERS_H_
#define TYNSEL_SIM_AVR_REGISTERS_H_

#include <stddef.h>
#include <stdint.h>

// The teletype modem's ADC and DAC, as the datasheet maps them. On this part
// they live at ordinary RAM addresses, so an ordinary load or store reaches
// them, which is how src/sim-avr/sim-avr-top.c feeds and captures samples.
#define TYNSEL_ADC0_ADDRESS 0x0600
#define TYNSEL_DAC0_ADDRESS 0x0680
#define TYNSEL_CLK_ADDRESS 0x0700

// The datasheet numbers its interrupt vectors, and the ADC result ready
// handler lands at 17: avr-libc's own device header agrees, which puts the
// handler's vector at address 0x22. libsimavr's dispatch multiplies a
// vector's number by this family's two byte vector spacing and jumps to
// that product, so the number and not the address is what goes here.
#define TYNSEL_ADC0_RESRDY_VECTOR 17

// The register fields the firmware touches, in datasheet order. The toolchain's
// device header types these two peripherals with the modern family register
// sets, which have no waveform clocking fields at all, so this file replaces
// those types rather than extending them.
struct tynsel_adc {
    uint16_t RES;       // the last measurement; 10 bits on the target
    uint8_t CTRLA, CTRLB, CTRLC, CTRLD;
    uint8_t INTCTRL;    // the result-ready arming the firmware writes; inert in this map
    uint8_t TCMR, TCCR; // waveform clock: measure and read intervals
    uint8_t EVCTRL;     // the start-event arming the firmware writes; inert in this map
};

struct tynsel_dac {
    uint8_t DATA;       // the waveform sample written out
    uint8_t CTRLA, CTRLB, CTRLC, CTRLD;
    uint8_t TCMR, TCCR; // waveform clock: measure and write intervals
};

struct tynsel_clk {
    uint8_t CTRLA, CTRLB, CTRLC, CTRLD;
};

// The other end of the modem, as src/sim-avr/host.c defines it in RAM and
// src/sim-avr/sim-avr-top.c fills and drains it. The firmware only ever
// exchanges one byte at a time with its host, so two buffers and their
// lengths are the whole link, and the driver empties the output buffer after
// every sample it pumps. The part's RAM is 576 bytes, and the firmware's own
// state already takes most of it, so the buffers stay small: one full
// character burst each is all the link can hold at a time.
#define TYNSEL_HOST_BUFFER_BYTES 32

struct tynsel_sim_host {
    uint16_t in_len;                        // bytes the host last offered
    uint8_t in_buf[TYNSEL_HOST_BUFFER_BYTES];
    uint16_t out_len;                       // bytes waiting for the host
    uint16_t out_overflow;                  // bytes dropped for want of room
    uint8_t out_buf[TYNSEL_HOST_BUFFER_BYTES];
};

// The flags the firmware writes, in two kinds. The enable bits carry their
// datasheet positions, because src/sim-avr/sim-avr-top.c checks the ADC's
// enable flag before it fires a sample: a firmware that forgets to enable the
// ADC then stops getting samples here instead of silently working, which is
// the one check src/sim/avr/io.h gives up by zeroing every flag. The rest
// stay zero for the plain simulator's reason: nothing here acts on them.
#define TYNSEL_ADC0_ENABLE_REG (TYNSEL_ADC0_ADDRESS + offsetof (struct tynsel_adc, CTRLA))
#define TYNSEL_DAC0_ENABLE_REG (TYNSEL_DAC0_ADDRESS + offsetof (struct tynsel_dac, CTRLA))
#define TYNSEL_ADC0_ENABLE_BIT 0 // the enable flag's position within CTRLA
#define TYNSEL_DAC0_ENABLE_BIT 0

// simavr gates a vector's dispatch on an enable flag it names with a register
// number and a bit, and it writes that cell straight into the core's RAM.
// The cell has to be one nothing else writes: the firmware's own free byte
// (GPIOR0) is the direct linked EEPROM's home in this ELF's map, and the
// peripherals own everything from the vectors up to the RAM. This cell sits
// below the vector table, in the low range the datasheet reserves, so only
// the driver ever writes it.
#define TYNSEL_ENABLE_LATCH_REG 0x001c // the driver's latch, nobody else's
#define TYNSEL_ENABLE_LATCH_BIT 7

// The interrupt vector the driver registers needs no raised flag register,
// because it only fires once the firmware has enabled the ADC, exactly like
// src/sim/top.c calls the handler outright. The datasheet's result flag stays
// in the device header, where only the firmware reads it.

#endif
