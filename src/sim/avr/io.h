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

// A stand-in for <avr/io.h>, written for this repository so that src/avr-top.c
// can be compiled and run on a host. It models only what the firmware touches,
// and it models the register fields by name the way the microcontroller datasheet
// in soylent's datasheets/ names them. The peripheral definitions are declared
// here and defined by src/sim/top.c, which is also the thing that drives them.

#ifndef SIM_AVR_IO_H_
#define SIM_AVR_IO_H_

#include <stdbool.h>
#include <stdint.h>

typedef uint8_t register8_t;
typedef uint16_t register16_t;

// Bit fields and flags named the way avr-libc spells them. The simulator does
// not model the hardware behind them, so they are all zero: a firmware bug that
// depends on one of them actually setting a bit will not be caught here.
#define ADC_ENABLE_bm 0
#define ADC_PRESC_0_bm 0
#define ADC_PRESC_1_bm 0
#define ADC_PRESC_2_bm 0
#define ADC_RESRDY_bm 0
#define ADC_STCONV_bm 0

#define DAC_ENABLE_bm 0
#define DAC_OUTEN_bm 0

#define CLKCTRL_CLKSEL_OSC20M_gc 0
#define CLKCTRL_PEN_bm 0
#define CLKCTRL_PDIV_10X_gc 0

struct sim_adc {
    register16_t RES;   // the last measurement; 10 bits on the target
    register8_t CTRLA, CTRLB, CTRLC, CTRLD, CTRLE, COMMAND, INTCTRL;
};

struct sim_dac {
    register8_t DATA;   // the waveform sample written out
    register8_t CTRLA;
};

struct sim_clkctrl {
    register8_t MCLKCTRLA, MCLKCTRLB, MCLKLOCK, MCLKSTATUS;
};

extern struct sim_adc ADC0;
extern struct sim_dac DAC0;
extern struct sim_clkctrl CLKCTRL;
extern register8_t GPIOR0, GPIOR1, GPIOR2;

#endif
