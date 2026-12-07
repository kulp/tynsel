/*
 * Copyright (c) 2019-2020 Darren Kulp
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

#include "decode.h"
#include "decode-impl.h"
#include "port.h"

#include <assert.h>
#include <limits.h>

static bool decode(const SERIAL_CONFIG *c, struct bits_state *s, int8_t offset, DECODE_IN_DATA datum, char *out)
{
    const uint8_t before_parity = (uint8_t)(NUM_START_BITS + c->data_bits);
    const uint8_t before_stop   = (uint8_t)(before_parity + c->parity_bits);
    do {
        if (s->bit == 0 && datum >= THRESHOLD && s->last < THRESHOLD) {
            s->off = offset;
        }

        if (s->off < 0)
            break;

        if (s->off == 0) {
            // sample here
            uint8_t this_bit = datum < 0;

            if (s->bit < NUM_START_BITS) {
                // start bit(s)
                if (this_bit != 0) {
                    // Start bit is not 0 -- restart
                    s->byte = 0;
                    s->bit = 0;
                    s->off = -1;
                    break;
                }
            } else if (s->bit >= before_parity && s->bit < before_stop) {
                // parity, skip
            } else if (s->bit >= before_stop) {
                if (this_bit != 1) {
                    // Stop bit was not 1 -- abort this byte
                    s->byte = 0;
                    s->bit = 0;
                    s->off = -1;
                    break;
                }
            } else {
                s->byte |= (char)(this_bit << (s->bit - 1));
            }

            if (s->bit >= before_stop + c->stop_bits - 1) { // accept after required stop bits
                *out = s->byte;
                s->byte = 0;
                s->bit = 0;
                s->off = -1;
                return true;
            } else {
                s->bit++;
            }

            s->off = SAMPLES_PER_BIT;
        }
    } while (0);

    s->last = datum;
    s->off--;
    return false;
}

// The power measurement, summed out of the window it covers. Kept as a
// function rather than a field the pump updates so that a reader holding only
// the state -- the demodulator's dump, which both this driver and `listen`
// call -- sees the same number the integrator was compared against, and so
// that no arithmetic on a stale accumulator can survive a pump.
static POWER_SUM_DATA power_reading(const struct power_state *s)
{
    POWER_SUM_DATA total = 0;
    uint8_t i;

    for (i = 0; i < s->window_size; i++)
        total += s->window[i];

    return total;
}

// A sum of squares over a sliding window, which is a power measurement: the root
// is expensive on the target and monotonic, so AUDIO_CONFIG::threshold is compared
// against the squared scale. The sum is not divided by the window size, so
// widening the window raises the reading without changing the audio at all.
static bool power(const uint8_t window_size, struct power_state *s, POWER_IN_DATA datum, POWER_SUM_DATA *out)
{
    s->window[s->ptr] = (POWER_OUT_DATA)(datum * datum);
    s->window_size = window_size;

    if (s->ptr == window_size - 1)
        s->primed = true;

    // Avoid expensive modulo
    if (++s->ptr >= window_size)
        s->ptr = 0;

    if (s->primed)
        *out = power_reading(s);

    return s->primed;
}

static bool runs(int8_t hysteresis, struct runs_state *s, RUNS_IN_DATA da, RUNS_IN_DATA db, RUNS_OUT_DATA *out)
{
    int8_t inc = (da > db) ?  1 :
                 (da < db) ? -1 :
                              0 ;
    s->current = (RUNS_OUT_DATA)(s->current + inc);

    const int8_t max = (int8_t) hysteresis;
    const int8_t min = (int8_t)-hysteresis;

    if (s->current > max)
        s->current = max;

    if (s->current < min)
        s->current = min;

    s->locked = s->locked || s->current == max || s->current == min;

    *out = s->current;

    return true;
}

static bool filter(const struct filter_config * PROGMEM c, struct filter_state *s, FILTER_IN_DATA datum, FILTER_OUT_DATA *out)
{
    s->in[s->ptr] = datum;

    // Avoid expensive modulo
    #define MOD(x,n) ((x) >= (n) ? (x) - (n) : (x))
    #define INDEX(x,n) (x)[MOD(s->ptr + (n) + 3, 3)]
    #define RAW_COEFF(Type,Index) c->coeff_##Type##Index
    #define COEFF(Type,Index) (FILTER_COEFF)PORT_READ_PROG_WORD(&RAW_COEFF(Type,Index))

    s->out[s->ptr] = 0
        + FILTER_MULT(COEFF(b, 0), EXPAND(INDEX(s->in,  0), FILTER_STATE_DATA))
        + FILTER_MULT(COEFF(b, 1), EXPAND(INDEX(s->in, -1), FILTER_STATE_DATA))
        + FILTER_MULT(COEFF(b, 2), EXPAND(INDEX(s->in, -2), FILTER_STATE_DATA))

        // coefficient a0 is special, and does not appear here
        - FILTER_MULT(COEFF(a, 1), INDEX(s->out, -1))
        - FILTER_MULT(COEFF(a, 2), INDEX(s->out, -2))
        ;

    *out = (FILTER_OUT_DATA)SHRINK(s->out[s->ptr], FILTER_OUT_DATA);

    ++s->ptr;
    s->ptr = (uint8_t)MOD(s->ptr, 3);

    return true;
}

// The demodulator keeps its state behind an incomplete type in the caller
// (src/avr-top.c never sees struct decode_state), so a host that wants to
// watch the demodulator's progress -- here the lemta driver's simulator, to
// tell a waveform that fails to lock from one that locks and stalls -- reads
// it through this. The firmware calls it only under the lemta switch, so the
// extra call costs the other builds nothing.
void CAT(dump_decode_state,DECODE_BITS)(
        const DECODE_STATE *s,
        int *locked,
        int *off,
        unsigned *bit,
        int *mod,
        unsigned *pwr_a,
        unsigned *pwr_b,
        int *filt_a,
        int *filt_b
    )
{
    if (locked)
        *locked = s->run.locked;
    if (off)
        *off = s->dec.off;
    if (bit)
        *bit = s->dec.bit;
    if (mod)
        *mod = s->run.current;
    if (pwr_a)
        *pwr_a = power_reading(&s->power[0]);
    if (pwr_b)
        *pwr_b = power_reading(&s->power[1]);
    if (filt_a)
        *filt_a = s->filt[0].out[(s->filt[0].ptr + 2u) % 3u];
    // filt_b is the other filter's output, not the first one's input history:
    // reading filt[0].in here gave a column that tracked the waveform's raw
    // bytes, which is what made a probe of the two filters look like a filter
    // that died while its partner grew.
    if (filt_b)
        *filt_b = s->filt[1].out[(s->filt[1].ptr + 2u) % 3u];
}

bool CAT(pump_decoder,DECODE_BITS)(
        const SERIAL_CONFIG *c,
        const AUDIO_CONFIG *audio,
        const struct filter_config *coeffs,
        DECODE_STATE *s,
        void *p,
        char *out
    )
{
    DECODE_DATA_TYPE *in = (DECODE_DATA_TYPE*)p;

    FILTER_OUT_DATA f[2] = { 0 };
    if (
            ! filter(&coeffs[BIT_ZERO], &s->filt[0], *in, &f[0])
        ||  ! filter(&coeffs[BIT_ONE ], &s->filt[1], *in, &f[1])
        )
        return false;

    POWER_SUM_DATA ra = 0, rb = 0;
    if (
            ! power(audio->window_size, &s->power[0], (int8_t)SHRINK((FILTER_OUT_DATA)(f[0] - *in), int8_t), &ra)
        ||  ! power(audio->window_size, &s->power[1], (int8_t)SHRINK((FILTER_OUT_DATA)(f[1] - *in), int8_t), &rb)
        )
        return false;

    if (ra < audio->threshold && rb < audio->threshold)
        return false;

    RUNS_OUT_DATA ro = 0;
    if (! runs(audio->hysteresis, &s->run, ra, rb, &ro))
        return false;

    // Until the integrator has reached a bound, a rise through zero here is the
    // filters warming up rather than the start bit of a character, and the byte
    // read from it is one the caller never sent.
    if (! s->run.locked)
        return false;

    return decode(c, &s->dec, audio->offset, ro, out);
}

