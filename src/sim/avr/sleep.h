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

// A stand-in for <avr/sleep.h>. On the target the CPU parks in the sleep mode
// selected by set_sleep_mode() until an enabled peripheral event wakes it. In
// the simulator src/sim/top.c owns sleep_mode(): it ends the run when the
// recorded audio runs out, and otherwise fires the clock event that the
// hardware would have fired.

#ifndef SIM_AVR_SLEEP_H_
#define SIM_AVR_SLEEP_H_

enum sleep_modes { SLEEP_MODE_OFF, SLEEP_MODE_IDLE, SLEEP_MODE_SLAVE, SLEEP_MODE_DEEP };

void set_sleep_mode(enum sleep_modes mode);
void sleep_mode(void);

#endif
