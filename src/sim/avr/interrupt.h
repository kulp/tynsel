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

// A stand-in for <avr/interrupt.h>. On the target the attribute makes the
// compiler save and restore the registers an interrupt can disturb; here an
// interrupt handler is an ordinary function that src/sim/top.c calls at the
// moment the clock would have fired. The interrupt enable flag lives in the
// CPU's status register, which a host does not have, so the macro that sets
// it is empty here: the plain simulator owns the moment of the call outright,
// which is also why it cannot notice a firmware that forgets to set it.

#ifndef SIM_AVR_INTERRUPT_H_
#define SIM_AVR_INTERRUPT_H_

#define ISR(NAME) void NAME(void)

#define sei() ((void) 0)

#endif
