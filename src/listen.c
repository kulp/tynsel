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

#include "coeff.h"
#include "decode.h"

#include <getopt.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static FILE *open_file(const char *filename, const char *mode, FILE *dflt)
{
    if (strcmp(filename, "-") == 0)
        return dflt;

    return fopen(filename, mode);
}

static int parse_opt(const char *name, const char *arg, long min, long max, long *out)
{
    char *end = NULL;
    const long value = strtol(arg, &end, 0);

    if (! *arg || *end != '\0' || value < min || value > max) {
        fprintf(stderr, "-%s: %s is not an integer in range %ld..%ld\n",
                name, arg, min, max);
        return -1;
    }

    *out = value;
    return 0;
}

static int parse_opts(AUDIO_CONFIG *c, int argc, char *argv[], uint8_t *bits, FILE **input_stream, FILE **output_stream)
{
    long value = 0;
    int ch;
    while ((ch = getopt(argc, argv, "C:W:T:H:O:b:F:o:")) != -1) {
        switch (ch) {
            case 'C':
                if (parse_opt("C", optarg, 0, CHAN_max - 1, &value))
                    return -1;
                c->channel = (enum channel) value;
                break;

            case 'W':
                if (parse_opt("W", optarg, 1, MAX_POWER_SAMPLES, &value))
                    return -1;
                c->window_size = (uint8_t) value;
                break;

            case 'T':
                if (parse_opt("T", optarg, 0, UINT16_MAX, &value))
                    return -1;
                c->threshold = (POWER_OUT_DATA) value;
                break;

            case 'H':
                if (parse_opt("H", optarg, 1, INT8_MAX, &value))
                    return -1;
                c->hysteresis = (int8_t) value;
                break;

            case 'O':
                if (parse_opt("O", optarg, 0, SAMPLES_PER_BIT - 1, &value))
                    return -1;
                c->offset = (int8_t) value;
                break;

            case 'b':
                if (parse_opt("b", optarg, 0, 16, &value))
                    return -1;
                *bits = (uint8_t) value;
                break;

            case 'F': *input_stream  = open_file(optarg, "r", stdin );  break;
            case 'o': *output_stream = open_file(optarg, "w", stdout);  break;

            default: fprintf(stderr, "args error before argument index %d\n", optind); return -1;
        }
    }

    return 0;
}

decode_init decode_state_init8;
decode_init decode_state_init16;

decode_pumper pump_decoder8;
decode_pumper pump_decoder16;

decode_fini decode_state_fini8;
decode_fini decode_state_fini16;

int main(int argc, char *argv[])
{
    FILE *input_stream = stdin;
    FILE *output_stream = stdout;

    AUDIO_CONFIG audio = {
        .channel     = CHAN_ZERO,
        .window_size = 7,
        .threshold   = 10,
        .hysteresis  = 10,
        .offset      = 12,
    };

    uint8_t bits = 16;
    if (parse_opts(&audio, argc, argv, &bits, &input_stream, &output_stream))
        exit(EXIT_FAILURE);

    struct {
        decode_init *init;
        decode_pumper *pump;
        decode_fini *fini;
    } decoders[] = {
        [8]  = { decode_state_init8,  pump_decoder8,  decode_state_fini8  },
        [16] = { decode_state_init16, pump_decoder16, decode_state_fini16 },
    };

    if (bits >= sizeof(decoders) / sizeof(decoders[0]) || ! decoders[bits].init) {
        fprintf(stderr, "No decoder found for bits=%d\n", bits);
        exit(EXIT_FAILURE);
    }

    decode_init   *init_decoder = decoders[bits].init;
    decode_pumper *pump_decoder = decoders[bits].pump;
    decode_fini   *fini_decoder = decoders[bits].fini;

    DECODE_STATE *state = init_decoder();

    // Do not buffer output at all
    setvbuf(output_stream, NULL, _IONBF, 0);

    const SERIAL_CONFIG config = { SERIAL_CONFIG_BELL103_INIT };

    while (true) {
        int in = 0;
        int result = fread(&in, bits / CHAR_BIT, 1, input_stream);

        if (result != 1) {
            if (feof(input_stream))
                break;

            perror("fread failed");
            exit(EXIT_FAILURE);
        }

        char out = 0;
        if (pump_decoder(&config, &audio, COEFF_PAIR(audio.channel), state, &in, &out))
            fputc(out, output_stream);
    }

    fini_decoder(state);

    return 0;
}

