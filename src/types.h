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

#ifndef TYPES_H_
#define TYPES_H_

#include <stdint.h>

#define STR(X) STR_(X)
#define STR_(X) # X

#define CAT(X,Y) CAT_(X,Y)
#define CAT_(X,Y) X ## Y

#define TYPE(Prefix, Bits, Suffix) \
    CAT(Prefix,CAT(Bits,Suffix))

#define SIZED(Bits) TYPE(int, Bits, _t)

// Specifying the width of `enum channel` avoids `-Wlto-type-mismatch` under
// the firmware's `make WERROR=1` with avr-gcc 15.3, which is why it carries
// one. The width is C++ syntax that only some C compilers accept as an
// extension: clang and GCC 15 and newer do, while older GCC, the gate
// container's 12.5 among them, refuses to parse it. Everyone else gets the
// plain enum; within one link every translation unit takes the same branch,
// so the LTO view of the type stays uniform.
#if defined(__cplusplus) || defined(__clang__) || (defined(__GNUC__) && __GNUC__ >= 15)
enum channel : unsigned char { CHAN_ZERO, CHAN_ONE, CHAN_max };
#else
enum channel { CHAN_ZERO, CHAN_ONE, CHAN_max };
#endif
enum bit { BIT_ZERO, BIT_ONE, BIT_max };
enum parity { PARITY_SPACE, PARITY_MARK, PARITY_EVEN, PARITY_ODD };

typedef struct {
    uint8_t data_bits;
    uint8_t parity_bits;
    uint8_t stop_bits;

    enum parity parity;
} SERIAL_CONFIG;

enum { NUM_START_BITS = 1 };

// Define a consistent configuration. This is an initializer list, not a
// compound literal.
#define SERIAL_CONFIG_BELL103_INIT \
    .data_bits   = 7, \
    .parity_bits = 1, \
    .stop_bits   = 2, \
    .parity      = PARITY_EVEN

#ifndef SAMPLE_RATE
#error "#define SAMPLE_RATE in Hz"
#endif

static const unsigned int BAUD_RATE = 300;
static const unsigned int SAMPLES_PER_BIT = (SAMPLE_RATE + BAUD_RATE / 2) / BAUD_RATE; // round to nearest

#define FREQUENCY_LIST(_) \
    _(CHAN_ZERO, BIT_ZERO, 1070) \
    _(CHAN_ZERO, BIT_ONE , 1270) \
    _(CHAN_ONE , BIT_ZERO, 2025) \
    _(CHAN_ONE , BIT_ONE , 2225) \
    // end macro

#endif
