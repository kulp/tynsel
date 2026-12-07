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

// The host end the firmware runs against the pack's own model of this part.
// Same two RAM buffers as src/sim-avr/host.c, but sized from src/sim-lemta/
// registers.h: the model gives this part 256 bytes of RAM and the firmware's
// call stack grows down into these fields, so the buffers are as small as one
// offered burst and the bytes a single sample can decode. The firmware stops
// mid-loop while the driver pushes and pulls these fields, so the volatile
// keeps the loads and stores visible underneath it.

#include <stdint.h>

#include "host.h"
#include "registers.h"

volatile struct tynsel_sim_host tynsel_sim_host;

int host_read(char *byte)
{
    if (! tynsel_sim_host.in_len)
        return 0;

    *byte = tynsel_sim_host.in_buf[0];

    for (uint16_t i = 1; i < tynsel_sim_host.in_len; i++)
        tynsel_sim_host.in_buf[i - 1] = tynsel_sim_host.in_buf[i];
    tynsel_sim_host.in_len--;

    return 1;
}

void host_write(char byte)
{
    if (tynsel_sim_host.out_len < TYNSEL_HOST_BUFFER_BYTES)
        tynsel_sim_host.out_buf[tynsel_sim_host.out_len++] = byte;
    else
        tynsel_sim_host.out_overflow++;
}

#ifdef TYNSEL_SIM_LEMTA
// Where the demodulation direction stands. The all-ones stall is RESOLVED, and
// its cause is now pinned the other way from first thought: this model DOES
// answer the pgm_read_word image load. The pack's own flash-tester demo (the
// lemta checkout's pgm-demo.c, run under this model) reads a PROGMEM table
// through pgm_read_word and gets the table's words back, not all ones, once
// the image is programmed into the prog space the way this driver does. The
// trace (dump_decode_state, read back by the driver into the trace field) now
// shows the demodulator locking and decoding bytes.
//
// What stays open is byte-exact framing, a narrower gap than the stall.
// head -c 8400 of gen -C 1's waveform for 'hello from the terminal' decodes to
// three bytes here (an 0xff warm-up byte then two more) where listen, on the
// same waveform and the same -W 8 -T 256 -H 10 -O 12 parameters, hears the
// whole string. A coefficient readout (the decoder's own coeff_b0 cells parked
// into the host struct and read back) showed it reads 15472 and 15476, exactly
// DEFINE_COEFF(0.944342) and DEFINE_COEFF(0.944585), so this model resolves
// the direct pointer to the table precisely and the coefficient load is NOT
// what is left. The demodulator locks, clears its start-bit-edge sentinel after
// the waveform's lead-in (about three hundred samples in, where listen does the
// same), and then frames only three valid bytes where listen frames all
// twenty-three: the bit values after the edge diverge. With the coefficients,
// waveform, channel and parameters all confirmed equal, the only thing still
// differing between this ELF and the libsimavr one is how the two models answer
// the cells the demodulator reads between the edge and those bits, the ADC
// result-flag cadence and the waveform's arrival timing. The waveform's arrival
// timing HAS since been pinned down and fixed in the driver (src/sim-lemta/sim-
// lemta-top.c now parks the next waveform sample at the instant host_sample()
// reads, one sample per decoder pump, instead of once per three pumps); with
// that in, the demodulator locks, counts SAMPLES_PER_BIT (27 at the 8 kHz rate)
// so the delivery is now one for one.
//
// An earlier round concluded the coefficient read path was the wall, but that
// was measured against a malformed hand-cut waveform on which even `listen`
// decodes nothing, so its 'never locks' / '@' readings were artifacts and are
// retracted. Re-measured on a real `gen -C 1` waveform that `listen` decodes
// byte-exact (`he`): the model build's decoder reads the table as
// `c->coeff_b0` through pgm_read_word, the image load this model answers from
// the flash the driver programs; a coefficient readout parked the decoder's own
// `coeff_b0` cells into the host struct and read them back, and channel 1's
// first coefficient is 15472 = DEFINE_COEFF (0.944342), so the correct
// coefficients DO reach the cell the decoder loads. With them the
// demodulator now locks and counts framing bits (the trace reaches bit 9) but
// never completes a byte: framing stalls at the stop-bit boundary, so it emits
// 0 bytes. The coefficients, waveform values, channel and delivery cadence are
// all confirmed equal to listen's and libsimavr's, so the remaining gap is a
// decode-runtime divergence between this pack model and libsimavr on identical
// inputs. This is now shown directly, not inferred: `sim-avr-top -F he18.raw
// sim-avr.elf` runs the SAME firmware over the SAME waveform and reports "2
// bytes decoded" (hears 'he'), while the lemta model over that same file decodes
// 0. The codec, the framing parameters, the coefficients and the delivery cadence
// are therefore all correct (libsimavr clears them); what differs is how the two
// models execute the identical compiled decoder on identical RAM, where this pack
// model's modulation diverges at the character's stop bits and stalls framing.
//
// That divergence is now pinned by the modulation integrator (`runs_state::current`,
// which the decoder dump now reports and both the lemta driver and `listen` dump per
// pump): over the SAME waveform, `listen`'s stream oscillates - it locks by event 24,
// then sits at the -10 hysteresis bound (channel-1 power dominating) and ramps through
// +/-1..9 at each bit transition, which is the bit stream that frames 'he'. The model's
// stream over that same waveform locks by event 66 but SATURATES at +10 (channel-0 power
// dominating) and stays there for ~26788 of 26898 pumps, so the decoder sees a single
// constant channel and completes no character. Coefficients are byte-faithful (the
// table's channel-1 entry is 15472/607, the value the image load returns) and the
// waveform reaching the decoder is correct, so the divergence is in the per-channel
// Goertzel powers the model computes. Dumping those powers (the dump now also reports
// `power[0].sum`/`power[1].sum`): the model's channel-0 power averages ~40560 where
// listen's averages ~587 (a ~70x inflation), while the model's channel-1 power ~3638
// is close to listen's ~3925. So ONLY channel-0's filter output (`f[0]`, the residual
// `(f[0] - in) >> 8` it squares) is badly wrong on the model, ~18000 off the waveform,
// which keeps channel-0 power above channel-1 forever and freezes the modulation at
// +10. The first fix tried - widening `FILTER_MULT`'s product from the target's 32-bit
// `long` to `int64_t` - did NOT move the model's channel-0 power at all, so the 32-bit
// multiply is NOT the culprit; the divergence is in how this pack model runs the recursive
// Goertzel filter (its `s->out[]` feedback) for that one channel. Localizing it further
// needs the filter output (`f[0]`, and `filt[0].out[]`) dumped per pump and diffed; the
// fix, if any, is in expressing that arithmetic so libattinyxb evaluates it as avr-gcc/libsimavr
// do. Measured since, and that blame is superseded: gen's complete `hi` waveform (16309
// samples, which does carry framing) run through this model's ELF comes back as `hi`, two
// bytes decoded, the integrator locking at event 78, and over that waveform the model's
// per-pump filter outputs match listen's in distribution to within 0.3 percent. So the
// channel-0 inflation above was a property of measuring a Goertzel filter on a carrier-only
// cut, and there is no per-channel arithmetic left to express differently. That run's
// build carries the decode-state zeroing that lemta-findings.md records as reverted; the
// reverted firmware over a complete waveform is the measurement that separates the two
// changes. The causes ruled out along the way still hold and were not the fix: a stack overrun
// of the static DECODE_STATE (noinline
// changes nothing; the state sits at the bottom of this part's 256 bytes of
// RAM (Origin 0x803f00, Length 0x100) and tynsel_sim_host starts at 0x803f63,
// 42 bytes, past the state and the firmware's own loop state with room left
// over in the region, no overlap, which avr-nm and the ELF's program
// headers show), the waveform value (host_sample returns
// exactly what was parked, waveform.raw's leading int16 samples 101, 8191, -303,
// -8177 match the trace sample for sample), the delivery cadence (one
// consecutive sample per pump call), the channel (CHAN_ONE matches gen -C 1),
// the demodulator parameters, and the Goertzel accumulator width (USE_FLOATING_
// POINT is defined nowhere, so listen uses the same int16 FILTER_STATE_DATA
// and long FILTER_MULT product and decodes fine; widening it to int32 does not
// compile because EXPAND would shift an int16 input by 16 bits). The modulation
// direction and the RAM host-link crossing pass; the gate scripts/test-sim-lemta.sh
// runs asserts both of those and reports the hearing direction rather than pinning it
// byte for byte, which is what lemta-findings.md leaves open.
//
// The waveform measurement for the demodulation direction. The model owns
// the ADC's result register (its high byte answers a conversion of its own),
// so a waveform cannot be pushed through that peripheral here; the driver
// parks one signed sample in this struct's RAM instead, and the lemta
// firmware reads it back through this accessor in place of ADC0.RES. It
// hands over the measurement the driver left and always succeeds, mirroring
// how host_read returns what the host side put there. The echo records what
// was actually read back, so the driver can tell a parked value the firmware
// missed from one it consumed.
int host_sample(int16_t *sample)
{
    // The model raises the ADC's handler about three times for every waveform
    // sample the driver parks, so most firings have no measurement of their own.
    // Handing the firmware the parked value again demodulates one sample twice,
    // which stretches the waveform; the notch filters do not survive that, and
    // it is measurable on the host alone (every waveform sample repeated twice
    // decodes to nothing). The two counts say which firing is a real sample.
    // The cell is always read back, so the firmware's variable is never left
    // holding whatever the last firing put in it.
    *sample = tynsel_sim_host.sample;

    // The handshake diagnostic (the driver's TYNSEL_HANDSHAKE): the counts as
    // this call saw them, before the decision, so a declined firing and a
    // mis-propagated return value tell apart on the driver's log.
    tynsel_sim_host.diag_reads = tynsel_sim_host.reads;
    tynsel_sim_host.diag_parks = tynsel_sim_host.parks;

    if (tynsel_sim_host.reads == tynsel_sim_host.parks) {
        tynsel_sim_host.diag_ret = 0;
        return 0;
    }

    tynsel_sim_host.echo = *sample;
    tynsel_sim_host.reads++;
    tynsel_sim_host.diag_ret = 1;
    return 1;
}

// Diagnostic for the demodulation direction: the driver parks a waveform but
// cannot see inside the decoder, so the firmware reports the demodulator's
// own state each sample. locked is whether the hysteresis has committed to a
// channel, off the countdown to the next sampled bit, bit the data bits read
// so far. A waveform that locks and counts down frames characters; one that
// never locks explains a demodulation that emits nothing.
void host_trace(bool locked, int off, unsigned int bit, int mod, unsigned int pwr_a, unsigned int pwr_b, int filt_a, int filt_b)
{
    tynsel_sim_host.filt_a = (int16_t) filt_a;
    tynsel_sim_host.filt_b = (int16_t) filt_b;
    tynsel_sim_host.pwr_a = (uint16_t) pwr_a;
    tynsel_sim_host.pwr_b = (uint16_t) pwr_b;
    tynsel_sim_host.mod = (int16_t) mod;
    tynsel_sim_host.trace = (int16_t) ((locked << 15) |
        ((off & 0x7f) << 8) | (bit & 0xff));
}

// The handshake diagnostic's other half: the caller's own view of the decision
// host_sample returned, which is what tells a mis-propagated return value from
// a decline the handshake legitimately made.
void host_diag_wp(int worth_pumping)
{
    tynsel_sim_host.diag_wp = worth_pumping ? 1 : 0;
}
#endif
