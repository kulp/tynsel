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

// A layer over the AVR toolchain's <avr/io.h>, picked up by the sim-avr build
// through -Isrc/sim-avr. The toolchain's device header for this part types
// the ADC and the DAC with the modern family register sets, which carry no
// waveform clocking fields at all, and it omits the clock peripheral the
// datasheet describes outright. This file replaces those peripherals with
// the datasheet's, from src/sim-avr/registers.h, and leaves everything else
// (the sleep modes, sei, EEMEM, the ISR() machinery) to the real headers.
// The firmware's own peripheral vocabulary comes from here, and src/sim-avr
// /sim-avr-top.c reads the same registers through the same map, so the two
// cannot drift apart.

#ifndef TYNSEL_SIM_AVR_IO_H_
#define TYNSEL_SIM_AVR_IO_H_

#ifdef TYNSEL_SIM_LEMTA
// The firmware built for the pack's own model of this part takes the toolchain's
// real device header instead of this file, because that header's map is the one
// the model answers to: it raises the ADC's result flag from the interrupt
// control the datasheet gives the part, its clock peripheral answers CLKCTRL,
// and its DAC cell answers the stimulus the interface writes. What this file
// replaces is exactly the silicon the model has and a reverse-engineered modem
// block does not, so under the switch there is nothing to replace and the real
// header is taken as it is.
#include_next <avr/io.h>
#else

#include "../registers.h"

// The real header first, so sei(), cli(), sleep_mode(), EEMEM and the vector
// macros the firmware uses all keep their toolchain definitions.
#include_next <avr/io.h>

// The toolchain's spellings of these peripherals and flags, all wrong for
// the datasheet's modem block or absent from it, are dropped before the
// replacements arrive.
#undef ADC0
#undef DAC0
#undef CLK
#undef ADC_ENABLE_bm
#undef ADC_SYNCINT_bm
#undef ADC_RESYNC_bm
#undef ADC_CLKS_1x_bm
#undef ADC_UCLK_bm
#undef ADC_CSYNC_bm
#undef ADC_RESRDY_bm
#undef DAC_ENABLE_bm
#undef DAC_OUTEN_bm
#undef DAC_WSYNC_bm
#undef DAC_WUCLK_bm
#undef TIM_PSCEN_bm
#undef TIM_PPVAL_bm
#undef TIM_PSCSCALE

// The registers themselves. Both are plain RAM on this part, so a load or a
// store reaches them, which is what makes src/sim-avr/sim-avr-top.c's job
// possible at all.
#define ADC0 (*(struct tynsel_adc *) TYNSEL_ADC0_ADDRESS)
#define DAC0 (*(struct tynsel_dac *) TYNSEL_DAC0_ADDRESS)
#define CLK (*(struct tynsel_clk *) TYNSEL_CLK_ADDRESS)

// The flags the firmware writes. The enable flags carry their datasheet bit
// positions, because src/sim-avr/sim-avr-top.c reads the ADC's enable flag
// before it fires a sample, so a firmware that forgot to enable the ADC loses
// its samples in the simulator too. The rest are zero for the reason src/sim
// /avr/io.h gives: nothing in this build acts on them.
#define ADC_ENABLE_bm (1u << 0)
#define ADC_SYNCINT_bm 0
#define ADC_RESYNC_bm 0
#define ADC_CLKS_1x_bm 0
#define ADC_UCLK_bm 0
#define ADC_CSYNC_bm 0
#define ADC_RESRDY_bm 0

#define DAC_ENABLE_bm (1u << 0)
#define DAC_OUTEN_bm 0
#define DAC_WSYNC_bm 0
#define DAC_WUCLK_bm 0

// The clock's prescaler selects, which the datasheet spreads over two fields
// of the one write. The simulator has no oscillator, so only the register the
// firmware writes has to exist.
#define TIM_PSCEN_bm 0
#define TIM_PPVAL_bm 0
#define TIM_PSCSCALE(x) (0)

// Configuration change protection is a timed write sequence on the target and
// a no-op here, as it is in src/sim/avr/io.h.
#define CLK_WriteProtection_Disable() ((void) 0)
#define CLK_WriteProtection_Restore() ((void) 0)

#endif // TYNSEL_SIM_LEMTA

#endif
