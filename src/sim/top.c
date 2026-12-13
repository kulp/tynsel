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
#include <math.h>
#include <string.h>
#include <errno.h>
#include <getopt.h>

#include "avr/io.h"
#include "avr/sleep.h"
#include "decode.h"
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

// The three personalities of one binary: the basename of argv[0] picks which
// one runs. gen-sim and listen-sim present the interfaces of gen and listen,
// but every sample and every byte travels through the firmware's own main
// loop by way of the host.h hooks, so it is the part's code that is being
// exercised rather than a second implementation of the codec.
enum sim_mode { MODE_SIM, MODE_GEN, MODE_LISTEN };
static enum sim_mode mode = MODE_SIM;

// gen mode: the text offered through host_read, with the bytes seven data
// bits cannot represent already dropped and counted, the silence that paces
// the encoder, and the stream the modulated samples go to.
static char *gen_text;
static size_t gen_len, gen_pos;
static unsigned gen_drops;
static unsigned long gen_budget, gen_samples;
static double gen_gain = 0.5;
static unsigned gen_bits = 16;
static FILE *gen_out;

// listen mode: the input sample width and the stream the framed bytes go to.
static unsigned listen_bits = 16;
static FILE *text_out;

// The part's configuration lives in EEPROM, and in the simulator that object
// is ordinary memory the harness may seed before main: the wrapper's flags
// ride that path, exactly as a programmer riding it on the real part would.
extern AUDIO_CONFIG tynsel_incoming;
extern enum channel tynsel_outgoing;
extern SERIAL_CONFIG tynsel_serial;

static void write_gen_sample(int8_t sample);

static void report_and_exit(void)
{
    fprintf(stderr, "sim: %u samples in, %u samples out, %u bytes decoded, %u bytes sent\n",
            samples_in, samples_out, bytes_decoded, bytes_sent);

    if (mode == MODE_GEN && gen_drops)
        fprintf(stderr, "Dropped %u byte(s) with no representation in %u data bits\n",
                gen_drops, (unsigned) tynsel_serial.data_bits);

    if (audio_out)
        fclose(audio_out);
    if (gen_out)
        fclose(gen_out);

    exit(EXIT_SUCCESS);
}

// Samples arrive exactly as gen wrote them, one native int16_t per sample,
// which is the same way listen consumes these files. Reading the pair through
// fread rather than assembling it byte by byte keeps the two readers in agreement
// on a big-endian host, where gen's fwrite emits the pair most-significant-first.
// The firmware reads the 16 bit samples off a 10 bit ADC once they are scaled up.
static bool next_sample(int16_t *sample)
{
    if (mode == MODE_GEN) {
        // The generator's own audio: silence, paced only to give the encoder
        // a sample clock for as long as the offered text needs.
        if (gen_samples >= gen_budget)
            return false;
        gen_samples++;
        *sample = 0;
        return true;
    }

    if (listen_bits == 8) {
        int8_t narrow;
        if (fread(&narrow, 1, 1, audio_in) != 1)
            return false;
        *sample = (int16_t) narrow * 256; // the band the front end assumes
    } else if (fread(sample, sizeof *sample, 1, audio_in) != 1) {
        return false;
    }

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
    if (mode == MODE_GEN) {
        if (samples_in)
            write_gen_sample((int8_t) DAC0.DATA);
    } else if (audio_out && samples_in) {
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
    if (mode == MODE_GEN) {
        if (gen_pos >= gen_len)
            return 0;

        *byte = gen_text[gen_pos++];
        bytes_sent++;
        return 1;
    }

    if (host_index >= host_length)
        return 0;

    *byte = host_text[host_index++];
    bytes_sent++;
    return 1;
}

void host_write(char byte)
{
    fwrite(&byte, 1, 1, text_out ? text_out : stdout);
    bytes_decoded++;
}


static void write_gen_sample(int8_t sample)
{
    if (gen_bits == 8) {
        int8_t narrow = (int8_t) lround((double) sample * gen_gain * (2.0 * 16383.0 / 127.0 / 256.0));
        fwrite(&narrow, 1, 1, gen_out);
        return;
    }

    // The encoder's output is the DAC's eight-bit width; the listeners of gen
    // read sixteen-bit samples peaking at 16383 for a gain of one, so the byte
    // is scaled to that peak rather than to the full band, which would drive
    // the front-end limiter into the signal instead of past its transients.
    double value = (double) sample * gen_gain * (2.0 * 16383.0 / 127.0);
    int16_t wide = (int16_t) lround(value);
    uint8_t bytes[sizeof wide];
    bytes[0] = (uint8_t) wide;
    bytes[1] = (uint8_t) ((uint16_t) wide >> 8);
    fwrite(bytes, 1, sizeof bytes, gen_out);
}

static int parse_opt(const char *name, const char *arg, long min, long max, long *out)
{
    char *end = NULL;
    long value = strtol(arg, &end, 0);

    if (*arg == '\0' || (end && *end) || value < min || value > max) {
        fprintf(stderr, "sim: -%s: %s outside %ld..%ld\n", name, arg, min, max);
        return -1;
    }

    *out = value;
    return 0;
}

static int parse_gain(const char *arg, double *out)
{
    char *end = NULL;
    double value = strtod(arg, &end);

    if (*arg == '\0' || (end && *end) || !(value > 0.0 && value <= 1.0)) {
        fprintf(stderr, "sim: -G: %s outside (0,1]\n", arg);
        return -1;
    }

    *out = value;
    return 0;
}

static const char *invoked_as(char *argv[])
{
    const char *slash = strrchr(argv[0], '/');
    return slash ? slash + 1 : argv[0];
}

// The generator's personality: the offered text arrives through host_read and
// the firmware's encoder modulates it, so what leaves the stream is the part's
// own transmission rather than a second synthesis. The sample clock is silence
// long enough for the lead-in, every byte, and one byte of drain.
static int gen_sim_main(int argc, char *argv[])
{
    long channel = 0, bits = 16;
    long data_bits = tynsel_serial.data_bits, parity_bits = tynsel_serial.parity_bits;
    long stop_bits = tynsel_serial.stop_bits, parity = tynsel_serial.parity;
    const char *input_name = NULL, *output_name = NULL;
    int ch;

    while ((ch = getopt(argc, argv, "C:G:D:P:T:p:b:F:o:")) != -1) {
        switch (ch) {
            case 'C': if (parse_opt("C", optarg, 0, 1, &channel)) return EXIT_FAILURE; break;
            case 'G': if (parse_gain(optarg, &gen_gain)) return EXIT_FAILURE; break;
            case 'b': if (parse_opt("b", optarg, 8, 16, &bits)) return EXIT_FAILURE; break;
            case 'D': if (parse_opt("D", optarg, 1, 8, &data_bits)) return EXIT_FAILURE; break;
            case 'P': if (parse_opt("P", optarg, 0, 1, &parity_bits)) return EXIT_FAILURE; break;
            case 'T': if (parse_opt("T", optarg, 1, 8, &stop_bits)) return EXIT_FAILURE; break;
            case 'p': if (parse_opt("p", optarg, PARITY_SPACE, PARITY_ODD, &parity)) return EXIT_FAILURE; break;
            case 'F': input_name = optarg; break;
            case 'o': output_name = optarg; break;
            default:
                fprintf(stderr, "sim: unsupported option\n");
                return EXIT_FAILURE;
        }
    }

    gen_bits = (unsigned) bits;
    tynsel_outgoing = (enum channel) channel;

    // The encoder holds one character in a uint16_t, so a framing wider than
    // that cannot be emitted at all; gen reports the same refusal.
    if (NUM_START_BITS + data_bits + parity_bits + stop_bits > 16) {
        fprintf(stderr, "sim: -D, -P, -T: %u bit-times per character exceeds the 16 bit encoder word\n",
                (unsigned) (NUM_START_BITS + data_bits + parity_bits + stop_bits));
        return EXIT_FAILURE;
    }
    tynsel_serial.data_bits   = (uint8_t) data_bits;
    tynsel_serial.parity_bits = (uint8_t) parity_bits;
    tynsel_serial.stop_bits   = (uint8_t) stop_bits;
    tynsel_serial.parity      = (enum parity) parity;
    gen_out = output_name && strcmp(output_name, "-") ? fopen(output_name, "wb") : stdout;
    if (! gen_out) {
        perror(output_name);
        return EXIT_FAILURE;
    }
    setvbuf(gen_out, NULL, _IONBF, 0);

    FILE *input = input_name && strcmp(input_name, "-") ? fopen(input_name, "rb") : stdin;
    if (! input) {
        perror(input_name);
        return EXIT_FAILURE;
    }

    // The whole text is held up front: host_read must not block, and the drop
    // summary prints once the encoder has had every byte.
    size_t capacity = 4096, length = 0;
    char *buffer = (char *) malloc(capacity);
    int c;
    while ((c = fgetc(input)) != EOF) {
        if (length == capacity) {
            capacity *= 2;
            buffer = (char *) realloc(buffer, capacity);
        }
        buffer[length++] = (char) c;
    }
    size_t kept = 0;
    for (size_t i = 0; i < length; i++) {
        if ((unsigned char) buffer[i] < (1u << tynsel_serial.data_bits))
            buffer[kept++] = buffer[i];
        else
            gen_drops++;
    }
    gen_text = buffer;
    gen_len = kept;
    gen_budget = 216 + kept * 297 + 540; // lead-in, eleven bit-times a byte, drain

    mode = MODE_GEN;
    firmware_main();
    return EXIT_SUCCESS;
}

// The analyzer's personality: the audio arrives at the part's ear and the
// framed bytes leave through host_write, so the decoding is the firmware's own.
// The tuner flags seed the part's configuration object, the same bytes a
// programmer writes to the real part's EEPROM, so they decide the verdicts.
static int listen_sim_main(int argc, char *argv[])
{
    long channel = tynsel_incoming.channel, window = tynsel_incoming.window_size;
    long threshold = tynsel_incoming.threshold, hysteresis = tynsel_incoming.hysteresis;
    long offset = tynsel_incoming.offset, bits = 16;
    const char *input_name = NULL, *output_name = NULL;
    int ch;

    while ((ch = getopt(argc, argv, "C:W:T:H:O:b:F:o:")) != -1) {
        switch (ch) {
            case 'C': if (parse_opt("C", optarg, 0, 1, &channel)) return EXIT_FAILURE; break;
            case 'W': if (parse_opt("W", optarg, 1, 8, &window)) return EXIT_FAILURE; break;
            case 'T': if (parse_opt("T", optarg, 0, 65535, &threshold)) return EXIT_FAILURE; break;
            case 'H': if (parse_opt("H", optarg, 1, 127, &hysteresis)) return EXIT_FAILURE; break;
            case 'O': if (parse_opt("O", optarg, 0, 26, &offset)) return EXIT_FAILURE; break;
            case 'b': if (parse_opt("b", optarg, 8, 16, &bits)) return EXIT_FAILURE; break;
            case 'F': input_name = optarg; break;
            case 'o': output_name = optarg; break;
            default:
                fprintf(stderr, "sim: unsupported option\n");
                return EXIT_FAILURE;
        }
    }
    // Seed the part's configuration object: the same bytes a programmer
    // writes to the real part's EEPROM arrive by this path.
    tynsel_incoming.channel     = (enum channel) channel;
    tynsel_incoming.window_size = (uint8_t) window;
    tynsel_incoming.threshold   = (POWER_OUT_DATA) threshold;
    tynsel_incoming.hysteresis  = (int8_t) hysteresis;
    tynsel_incoming.offset      = (int8_t) offset;

    listen_bits = (unsigned) bits;
    text_out = output_name && strcmp(output_name, "-") ? fopen(output_name, "wb") : stdout;
    if (! text_out) {
        perror(output_name);
        return EXIT_FAILURE;
    }

    audio_in = input_name && strcmp(input_name, "-") ? fopen(input_name, "rb") : stdin;
    if (! audio_in) {
        perror(input_name);
        return EXIT_FAILURE;
    }

    mode = MODE_LISTEN;
    firmware_main();
    return EXIT_SUCCESS;
}

int main(int argc, char *argv[])
{
    const char *program = invoked_as(argv);

    if (strcmp(program, "gen-sim") == 0)
        return gen_sim_main(argc, argv);
    if (strcmp(program, "listen-sim") == 0)
        return listen_sim_main(argc, argv);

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
