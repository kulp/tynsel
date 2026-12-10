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

// A stand-in for <avr/eeprom.h>: EEMEM asks the linker to put a configuration
// struct in EEPROM, which is how the teletype's own modem datasheet says such
// settings are kept off the board. A host has one address space, so the
// declaration is nothing here, and the read the firmware makes to bring a
// config struct into RAM is the copy itself.

#ifndef SIM_AVR_EEPROM_H_
#define SIM_AVR_EEPROM_H_

#include <stddef.h>
#include <string.h>

#define EEMEM

// The real header's one accessor this firmware uses: copy n bytes out of the
// EEPROM address the pointer names. On a host that address is the variable.
static inline void eeprom_read_block(void *dst, const void *src, size_t len)
{
    memcpy(dst, src, len);
}

#endif
