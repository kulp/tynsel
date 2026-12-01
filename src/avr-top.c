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

#include <avr/eeprom.h>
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

static SERIAL_CONFIG tt_serial EEMEM = { SERIAL_CONFIG_BELL103_INIT };

static SERIAL_CONFIG host_serial EEMEM __attribute__((used)) = {
    .data_bits   = 8,
    .parity_bits = 0,
    .stop_bits   = 1,
};

static const enum channel incoming_channel = CHAN_ONE;
static const enum channel outgoing_channel = CHAN_ZERO;

static AUDIO_CONFIG incoming EEMEM = {
    .channel     = incoming_channel,
    .window_size = 6,
    .threshold   = 256,
    .hysteresis  = 10,
    .offset      = 12,
};

// These flags will be tripped by interrupt handlers
typedef struct {
    bool sample_ready:1;
    unsigned :7;
} INTERRUPT_FLAGS;
static volatile INTERRUPT_FLAGS *flags = (volatile INTERRUPT_FLAGS *)&GPIOR0;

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
    DAC0.DATA = 0x7f; // half-scale output
    DAC0.CTRLA |= DAC_ENABLE_bm | DAC_OUTEN_bm;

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

        if (! sending)
            sending = host_read(&byte) != 0;

        ENCODE_DATA_TYPE out = 0;
        if (sending && encode_bytes(&tt_serial, bs, true, outgoing_channel, byte, &out))
            sending = false;
        else
            encode_carrier(&tt_serial, bs, true, outgoing_channel, 0, &out);

        DAC0.DATA = (register8_t)out;
    }
}

static void fini(BYTE_STATE *bs, DECODE_STATE **ds)
{
    (void)bs;
    decode_fini *fini_decoder = CAT(decode_state_fini,DECODE_BITS);
    fini_decoder(*ds);
    *ds = NULL;
}

int main()
{
    BYTE_STATE bs = { .channel = outgoing_channel };
    DECODE_STATE *ds = NULL;

    init(&bs, &ds);
    run(&bs, ds);
    fini(&bs, &ds);
}
