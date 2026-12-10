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

// The host side of the modem, and the clock. This file owns the peripherals
// src/sim/avr/io.h declares, supplies the two functions src/host.h asks for,
// and turns sleep_mode() into the clock event that wakes the firmware. Compiled
// with -Isrc/sim, src/avr-top.c sees these headers instead of the AVR toolchain's
// (which is not installed on most hosts, and is what leaves the firmware
// otherwise unchecked).

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <getopt.h>

#include "avr/io.h"
#include "avr/sleep.h"
#include "host.h"

// Defined by src/avr-top.c through the ISR() macro of src/sim/avr/interrupt.h.
// Calling it is what a clock event would do on the target.
void ADC0_RESRDY_vect(void);
// The firmware's main, renamed by the Makefile for this build.
int firmware_main(void);

struct sim_adc ADC0;
struct sim_dac DAC0;
struct sim_clkctrl CLKCTRL;
struct sim_tca0 TCA0;
struct sim_evsys EVSYS;
register8_t GPIOR0, GPIOR1, GPIOR2;

static FILE *audio_in;
static FILE *audio_out;
static const char *host_text;
static size_t host_length, host_index;
static register8_t out_sample;
static unsigned int samples_in, samples_out, bytes_decoded, bytes_sent;

static void report_and_exit(void)
{
    fprintf(stderr, "sim: %u samples in, %u samples out, %u bytes decoded, %u bytes sent\n",
            samples_in, samples_out, bytes_decoded, bytes_sent);

    if (audio_out)
        fclose(audio_out);

    exit(EXIT_SUCCESS);
}

// Samples arrive exactly as gen wrote them, one native int16_t per sample,
// which is the same way listen consumes these files. Reading the pair through
// fread rather than assembling it byte by byte keeps the two readers in agreement
// on a big-endian host, where gen's fwrite emits the pair most-significant-first.
// The firmware reads the 16 bit samples off a 10 bit ADC once they are scaled up.
static bool next_sample(int16_t *sample)
{
    if (fread(sample, sizeof *sample, 1, audio_in) != 1)
        return false;

    return true;
}

void set_sleep_mode(enum sleep_modes mode)
{
    (void) mode; // the simulator does not park, it waits for the next sample
}

void sleep_mode(void)
{
    // The firmware writes DAC0.DATA once per event, before it parks again, so
    // the sample it modulated is still here. The first call has none.
    if (audio_out && samples_in) {
        out_sample = DAC0.DATA;
        fwrite(&out_sample, 1, 1, audio_out);
        samples_out++;
    }

    int16_t sample = 0;
    if (! next_sample(&sample))
        report_and_exit(); // the recorded audio ended, so the loop ends with it

    samples_in++;

    ADC0.RES = (register16_t) sample;
    GPIOR0 = 0; // bit 0 is the sample_ready flag the interrupt handler sets
    ADC0_RESRDY_vect();
}

int host_read(char *byte)
{
    if (host_index >= host_length)
        return 0;

    *byte = host_text[host_index++];
    bytes_sent++;
    return 1;
}

void host_write(char byte)
{
    fwrite(&byte, 1, 1, stdout);
    bytes_decoded++;
}

int main(int argc, char *argv[])
{
    int ch;
    audio_in = stdin;

    while ((ch = getopt(argc, argv, "F:o:m:")) != -1) {
        switch (ch) {
            case 'F':
                audio_in = fopen(optarg, "rb");
                if (! audio_in) {
                    fprintf(stderr, "cannot read %s: %s\n", optarg, strerror(errno));
                    exit(EXIT_FAILURE);
                }
                break;

            case 'o':
                audio_out = fopen(optarg, "wb");
                if (! audio_out) {
                    fprintf(stderr, "cannot write %s: %s\n", optarg, strerror(errno));
                    exit(EXIT_FAILURE);
                }
                break;

            case 'm': host_text = optarg; host_length = strlen(optarg); break;

            default: exit(EXIT_FAILURE);
        }
    }

    // Do not buffer either stream: the byte counts and the audio have to line
    // up with the sample that produced them.
    setvbuf(stdout, NULL, _IONBF, 0);
    if (audio_out)
        setvbuf(audio_out, NULL, _IONBF, 0);

    firmware_main();

    return 0;
}
