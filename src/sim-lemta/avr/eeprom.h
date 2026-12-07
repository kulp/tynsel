/*
 * Copyright (c) 2026 Darren Kulp
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of the software and associated documentation files (the "Software"), to
 * deal in the Software without restriction, including without limitation the
 * rights to use, copy, modify, merge, publish, distribute, sublicense, and/or
 * sell copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS
 * IN THE SOFTWARE.
 */

// A stand-in for <avr/eeprom.h>, for the build that runs the firmware on the
// lemta pack's model of this part. The toolchain's real header is what the
// hardware build gets, and this flavor keeps it for <avr/io.h>, <avr/interrupt
//.h> and <avr/sleep.h>, because the registers and the interrupt flag are exactly
// what that model is being consulted about. The EEPROM is not: the model's
// memory map is the two segments its interface names, the flash the CPU
// executes from and the RAM the C runtime clears, and a write into either
// outside the region the part's own description gives comes back refused.
// That is measured, not guessed: with the real header this part links a 16-byte
// .eeprom load segment at the fiction 0x810000, whose address the loader
// maps into the data segment as 0x10000, and the part description says the
// RAM is at 0x803f00 for 0x100 bytes, so the model answers that write with
// no and the loader calls that fatal, before the firmware has run a byte.
//
// So the configuration the datasheet says lives in EEPROM has to sit where
// the CPU can read it here, and where that is is also measured: leaving it
// `const` with no section at all puts it in .rodata, and this part's flash
// answers exactly 0x8b02 bytes, which is 16 shorter than the text plus the
// config, so the model refuses the last 16 bytes of it and the firmware never
// starts. The RAM the same description gives has room, so this stand-in
// gives EEMEM a section of its own in .data, the way the plain simulator's
// stand-in simply declares the configuration an ordinary variable: either way
// the read that brings a config struct into RAM is a copy the CPU can do.

#ifndef SIM_LEMTA_AVR_EEPROM_H_
#define SIM_LEMTA_AVR_EEPROM_H_

#include <stddef.h>
#include <string.h>

#define EEMEM __attribute__((section (".data")))

// The real header's one accessor this firmware uses: copy n bytes out of the
// address the pointer names. Under the model that address is the variable.
static inline void eeprom_read_block(void *dst, const void *src, size_t len)
{
    memcpy(dst, src, len);
}

#endif
