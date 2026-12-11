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

// The 20MHz clock is divided down to 1MHz.
#define OSCILLATOR_HZ (20000000UL)
#define CLOCK_PRESCALE_DIVISOR (20UL)
#define CLOCK_MASTER_HZ (OSCILLATOR_HZ / CLOCK_PRESCALE_DIVISOR)

#if CLOCK_MASTER_HZ < 50000 || CLOCK_MASTER_HZ > 1500000
#error "the system clock must stay inside the ADC's 50 kHz to 1.5 MHz window"
#endif
#if CLOCK_MASTER_HZ % SAMPLE_RATE
#error "the system clock must divide into SAMPLE_RATE exactly"
#endif

// The sample schedule is run by TCA0, with one period being TOP + 1 ticks: at
// 1 MHz, 125 gives the 8000 Hz sample rate.
#define SAMPLE_TICKS (CLOCK_MASTER_HZ / SAMPLE_RATE)
#define TCA_TOP_VALUE (SAMPLE_TICKS - 1)
#if TCA_TOP_VALUE < 1 || TCA_TOP_VALUE > 0xFFFF
#error "the sample period must fit the timer's 16 bit period register"
#endif

// The ADC clock is a divided form of the master clock.
#define ADC_PRESC_DIVISOR (4UL)
#define ADC_CONVERSION_CLOCKS (13UL)
#if (CLOCK_MASTER_HZ / ADC_PRESC_DIVISOR) < 50000 || (CLOCK_MASTER_HZ / ADC_PRESC_DIVISOR) > 1500000
#error "the ADC clock must stay inside the 50 kHz to 1.5 MHz window"
#endif
#if ADC_CONVERSION_CLOCKS * ADC_PRESC_DIVISOR + ADC_PRESC_DIVISOR / 2 + 2 > SAMPLE_TICKS
#error "one conversion must complete inside the sample period"
#endif

// Bit-times of carrier to inject before the modem offers its first byte, to
// allow for the far side's integrators to warm up.
#define CARRIER_LEAD_IN_BITS 8
#define CARRIER_LEAD_IN_SAMPLES (CARRIER_LEAD_IN_BITS * SAMPLES_PER_BIT)

#define HOST_BUFFER_BYTES 8
#define HOST_BUFFER_MASK (HOST_BUFFER_BYTES - 1)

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
    // The master clock is divided from the main oscillator.
    CLKCTRL.MCLKCTRLA = CLKCTRL_CLKSEL_OSC20M_gc;
    CLKCTRL.MCLKCTRLB = CLKCTRL_PEN_bm | CLKCTRL_PDIV_10X_gc;

    // TCA0's overflow leaves on the synchronous channel, the ADC's user
    // multiplexer takes that channel, and the ADC's start-event input is armed
    // to listen on it.
    EVSYS.SYNCCH0 = EVSYS_SYNCCH0_TCA0_OVF_LUNF_gc;
    EVSYS.ASYNCUSER1 = EVSYS_ASYNCUSER1_SYNCCH0_gc;

    // RESRDY is the event that releases the modem from sleep, and freerun is
    // left off: the timer's overflow starts each conversion through the event
    // system, at exactly the sample rate.
    ADC0.CTRLA = ADC_ENABLE_bm;
    ADC0.INTCTRL = ADC_RESRDY_bm;
    ADC0.CTRLC = ADC_PRESC_0_bm;
    ADC0.EVCTRL = ADC_STARTEI_bm;

    // The counter counts up from BOTTOM and wraps at TOP, and a period is TOP
    // + 1 ticks, so one conversion lands every SAMPLE_TICKS master-clock
    // cycles.
    TCA0_SINGLE_PER = TCA_TOP_VALUE;
    TCA0_SINGLE_CTRLA = TCA_SINGLE_ENABLE_bm;

    // Turn on the DAC.
    DAC0.CTRLA = DAC_ENABLE_bm | DAC_OUTEN_bm;

    // Idle sleep parks the CPU between samples and leaves the peripherals running.
    set_sleep_mode(SLEEP_MODE_IDLE);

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
        // The pump's return value is the character-complete signal.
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

        // Each DATA write into the DAC yields one sample emitted.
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
