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

#ifndef HOST_H_
#define HOST_H_

#include <stdbool.h> // host_trace()'s bool under the lemta switch
#include <stdint.h> // host_sample()'s int16_t under the lemta switch

// The other end of the modem: an RS-232 host, or the simulator's stdio. The
// teletype side of the modem is audio, and this side is bytes; the firmware
// knows nothing about how the bytes travel, so exactly one implementation is
// linked in. Both are called from the main loop, never from an interrupt.
//
// host_read() returns nonzero and stores the byte it found, or returns zero
// when nothing is waiting. It must not block: the sample clock does not wait
// for the host, and a sample that goes unhandled is lost by both directions.
int host_read(char *byte);
void host_write(char byte);

#ifdef TYNSEL_SIM_LEMTA
// The lemta model cannot be fed a waveform through the ADC's result register:
// its high byte, the sign this decoder reads, answers only the model's own
// conversion. So the driver parks one signed waveform sample in the host
// struct's RAM and host_sample() hands it to the firmware in place of reading
// ADC0.RES. The handler fires about three times per waveform sample the driver
// parks, so the return value says whether this firing has a measurement of its
// own: it returns nonzero and stores the sample when the driver parked one the
// firmware has not taken yet, and zero otherwise, because demodulating one
// measurement twice stretches the waveform.
int host_sample(int16_t *sample);

// The handshake diagnostic's declaration side: the caller records its own view
// of host_sample()'s decision into the host struct's RAM, so the driver can
// tell a mis-propagated return value from a decline the handshake legitimately
// made. Only the lemta build's host end defines it, hence the guard, the same
// reason host_trace() carries one.
void host_diag_wp(int worth_pumping);

// Diagnostic for the lemta demodulation direction: the firmware reports the
// demodulator's own lock/countdown/bit state into the host struct's RAM so
// the driver, which parks the waveform but cannot see inside the decoder,
// can tell a waveform that fails to lock from one that locks and stalls.
// Only the lemta build's host end (src/sim-lemta/host.c) defines it and only
// its firmware calls it, hence the guard: the other builds have neither the
// definition nor the call.
void host_trace(bool locked, int off, unsigned int bit, int mod,
        unsigned int pwr_a, unsigned int pwr_b, int filt_a, int filt_b);
#endif

#endif
