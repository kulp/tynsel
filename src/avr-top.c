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

#include "coeff.h"
#include "decode.h"
#include "encode.h"
#include "host.h"
#include "sine.h"
#include "state.h"

#include <stddef.h> // for NULL

#include <avr/interrupt.h>
#include <avr/io.h>
#include <avr/sleep.h>

// The clock arithmetic. The oscillator this part provides is 20 MHz (the clock
// controller selects it with CLKCTRL_CLKSEL_OSC20M_gc), and the prescaler divides
// the system clock by 2 * 10, which puts it at 1 MHz. Neither peripheral can be
// fed the sample rate directly: the ADC samples on a pre-scaled copy of this
// clock, and the DAC writes whatever the loop hands it.
#define OSCILLATOR_HZ (20000000UL)
#define CLOCK_PRESCALE_DIVISOR (20UL)
#define CLOCK_MASTER_HZ (OSCILLATOR_HZ / CLOCK_PRESCALE_DIVISOR)

#if CLOCK_MASTER_HZ < 50000 || CLOCK_MASTER_HZ > 1500000
#error "the system clock must stay inside the ADC's 50 kHz to 1.5 MHz window"
#endif
#if CLOCK_MASTER_HZ % SAMPLE_RATE
#error "the system clock must divide into SAMPLE_RATE exactly"
#endif

// Carrier to inject before the modem offers its first byte, in bit-times: one
// bit-time measured as the shortest lead-in the far end can demodulate the first
// start bit from, and eight chosen for margin over that.
#define CARRIER_LEAD_IN_BITS 8
#define HOST_BUFFER_BYTES 8
#define HOST_BUFFER_MASK (HOST_BUFFER_BYTES - 1)
#define CARRIER_LEAD_IN_SAMPLES (CARRIER_LEAD_IN_BITS * SAMPLES_PER_BIT)

// The framing carried on the audio path in both directions. It is a plain
// initialized global rather than EEMEM because on this part a direct linked
// EEPROM variable lands at the RAM address an ordinary load will use, and the
// fiction 0x810000 truncates to zero: the same ten cells the fused map and the
// fuse region occupy, which the C runtime zeroes on its way to main. The
// modem never writes its framing, so it gains nothing from the EEPROM's
// writeability, and the C runtime's own data copy is what puts these values
// in front of the load that reads them, on the emulator and on the part.
static SERIAL_CONFIG tt_serial = { SERIAL_CONFIG_BELL103_INIT };

static SERIAL_CONFIG host_serial __attribute__((used)) = {
    .data_bits   = 8,
    .parity_bits = 0,
    .stop_bits   = 1,
};

static const enum channel incoming_channel = CHAN_ONE;
static const enum channel outgoing_channel = CHAN_ZERO;

static AUDIO_CONFIG incoming = {
    .channel     = incoming_channel,
    .window_size = 8,
    .threshold   = 256,
    .hysteresis  = 10,
    .offset      = 12,
};

// These flags will be tripped by interrupt handlers
typedef struct {
    bool sample_ready:1;
    unsigned :7;
} INTERRUPT_FLAGS;
static volatile INTERRUPT_FLAGS interrupt_flags;
static volatile INTERRUPT_FLAGS *flags = &interrupt_flags;

ISR(ADC0_RESRDY_vect)
{
    flags->sample_ready = true;
}

decode_init CAT(decode_state_init,DECODE_BITS);
decode_pumper CAT(pump_decoder,DECODE_BITS);
decode_fini CAT(decode_state_fini,DECODE_BITS);

encode_pusher CAT(encode_bytes,ENCODE_BITS);
encode_pusher CAT(encode_carrier,ENCODE_BITS);
sines_init CAT(init_sines,ENCODE_BITS);

static void init(BYTE_STATE *bs, DECODE_STATE **ds)
{
    // The clock controller is what paces the loop on this part: the 412's
    // oscillator runs at 20 MHz and the prescaler divides the system clock by
    // 2 * 10, which is the 1 MHz CLOCK_MASTER_HZ the sample loop counts on.
    // Neither peripheral can be fed the sample rate directly.
    CLKCTRL.MCLKCTRLA = CLKCTRL_CLKSEL_OSC20M_gc;
    CLKCTRL.MCLKCTRLB = CLKCTRL_PEN_bm | CLKCTRL_PDIV_10X_gc;

    // The ADC has no tick-count fields on this part: its sampling clock is
    // the system clock pre-scaled by a power of two, so 2^7 ticks of 1 MHz is
    // the cadence it can hold, which is 7812.5 Hz rather than the 8 kHz the
    // encoder is told to generate at. RESRDY is the event that releases the
    // modem from sleep. The datasheet's ADC arms that event with an INTCTRL
    // write, and the ELF's device layer has no such field to write it to, so
    // the arming is not made here; the daemon simulator's header does carry
    // the field, but as one of the inert bytes that stand in for silicon.
    ADC0.CTRLA = ADC_ENABLE_bm;
    ADC0.CTRLC = ADC_PRESC_0_bm | ADC_PRESC_1_bm | ADC_PRESC_2_bm;

    // The DAC has no clocked write mode here either: enabling it with its
    // output buffer is the whole setup, and each DATA write is one sample out.
    DAC0.CTRLA = DAC_ENABLE_bm | DAC_OUTEN_bm;

    // Idle sleep parks the CPU between samples and leaves the peripherals running,
    // which is the datasheet's first sleep mode; deep sleep would cost the
    // decoder and encoder state, both of which live in RAM.
    set_sleep_mode(SLEEP_MODE_IDLE);

    // The SLEEP instruction only wakes when an interrupt handler is waiting,
    // so the interrupt enable flag has to be set before the first park or the
    // modem sleeps forever: the datasheet's sleep section and avr-libc's sleep
    // header both say so, and only a build against the real headers can hear
    // it, which is why src/sim/top.c has never needed it.
    sei();

    sines_init *init_sines = CAT(init_sines,ENCODE_BITS);

    init_sines(&bs->bit_state.sample_state.quadrant, 1.0 /* ignored */);

    decode_init *init_decoder = CAT(decode_state_init,DECODE_BITS);
    *ds = init_decoder();
}

_Noreturn static void run(BYTE_STATE *bs, DECODE_STATE *ds)
{
    decode_pumper *pump_decoder = CAT(pump_decoder,DECODE_BITS);
    encode_pusher *encode_bytes = CAT(encode_bytes,ENCODE_BITS);
    encode_pusher *encode_carrier = CAT(encode_carrier,ENCODE_BITS);

    uint16_t lead_in = CARRIER_LEAD_IN_SAMPLES;

    // The encoder holds one byte of lookahead and refuses an offer while that
    // slot is occupied, which is the state an offer meets in the middle of a
    // character. So the link is drained into a queue here and a byte is offered
    // until the encoder takes it: a byte that arrives while another is in flight
    // has somewhere to wait.
    char queue[HOST_BUFFER_BYTES];
    uint8_t head = 0;
    uint8_t queued = 0;

    bool sending = false;
    char byte = 0;

    while (true) {
        if (! flags->sample_ready) {
            sleep_mode();
            continue;
        }
        flags->sample_ready = false;

        char received = 0;
        DECODE_DATA_TYPE audio_in = (DECODE_DATA_TYPE)ADC0.RES;
        // The pump's return value is the character-complete signal, and the
        // byte it hands over is meaningful only with it; keeping the two apart
        // matters below, where a framed zero byte has to echo as readily as a
        // framed 'A'.
        bool framed = false;
        framed = pump_decoder(&tt_serial, &incoming, COEFF_PAIR(incoming_channel),
                              ds, &audio_in, &received);
        if (framed)
            host_write(received);

        while (queued < HOST_BUFFER_BYTES &&
               host_read(&queue[(head + queued) & HOST_BUFFER_MASK]))
            queued++;

        if (lead_in)
            lead_in--;
        else if (! sending && queued) {
            byte = queue[head];
            head = (head + 1) & HOST_BUFFER_MASK;
            queued--;
            sending = true;
        }

        // Exactly one encoder call runs per sample. encode_bytes emits the
        // current bit's sample whether or not it takes the offered byte, so a
        // refused offer must not also run encode_carrier: that would advance
        // the waveform a second sample and write only the second, playing
        // every but the final character of a burst at half length. sending
        // is only ever set once the lead-in has counted down, so it alone
        // distinguishes modulating a byte from holding carrier.
        ENCODE_DATA_TYPE out = 0;
        if (sending) {
            if (encode_bytes(&tt_serial, bs, true, outgoing_channel, byte, &out))
                sending = false;
        } else {
            encode_carrier(&tt_serial, bs, true, outgoing_channel, 0, &out);
        }

        DAC0.DATA = (register8_t)out;

        // Nothing starts a conversion here. The datasheet's ADC would do it
        // with a COMMAND write of STCONV, a field the ELF's device layer does
        // not model, and both simulators supply the measurement with the clock
        // event themselves: src/sim/top.c stores the sample and calls the
        // handler, src/sim-avr/sim-avr-top.c writes the ADC cell and raises
        // the vector.
    }
}

static void fini(BYTE_STATE *bs, DECODE_STATE **ds)
{
    (void)bs;
    decode_fini *fini_decoder = CAT(decode_state_fini,DECODE_BITS);
    fini_decoder(*ds);
    *ds = NULL;
}

// The encoder and decoder state are statics rather than main's locals: on
// the emulator the address of a local comes from the core's stack region,
// which the core's own push and pop bookkeeping shares with the call
// sequence, while a static's address comes from the link and is read back
// exactly as written. Nothing on the bench depends on these being locals.
int main()
{
    static BYTE_STATE bs = { .channel = outgoing_channel };
    static DECODE_STATE *ds = NULL;

    init(&bs, &ds);
    run(&bs, ds);
    fini(&bs, &ds);
}
