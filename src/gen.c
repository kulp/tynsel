/*
 * Copyright (c) 2012-2020 Darren Kulp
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

#define _POSIX_C_SOURCE 200809L

#include "encode.h"
#include "sine.h"
#include "state.h"

#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <limits.h>
#include <math.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <termios.h>
#include <unistd.h>

typedef int DATA_TYPE;

struct gen_state {
    SERIAL_CONFIG serial;
    BYTE_STATE byte_state;
    float gain;
    bool realtime;
};

static FILE *open_file(const char *filename, const char *mode, FILE *dflt)
{
    if (strcmp(filename, "-") == 0)
        return dflt;

    return fopen(filename, mode);
}

// Bell 103 carries seven data bits, so a byte with the high bit set has no
// representation. make_word() would quietly mask it off, turning 0xC3 into
// 0x43 on the wire and 0x43 at the far end, so the byte is dropped and counted
// instead of being sent as something the sender never wrote.
static bool representable(const SERIAL_CONFIG *c, char byte)
{
    return (uint8_t)byte < (1u << c->data_bits);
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

static int parse_gain(const char *arg, float *out)
{
    char *end = NULL;
    const float value = strtof(arg, &end);

    if (! *arg || *end != '\0' || value <= 0 || value > 1) {
        fprintf(stderr, "-G: %s is not a gain in 0 < gain <= 1\n", arg);
        return -1;
    }

    *out = value;
    return 0;
}

static void print_usage(FILE *out)
{
    static const SERIAL_CONFIG default_config = { SERIAL_CONFIG_BELL103_INIT };
    fprintf(out,
        "synthesizes Bell 103 FSK audio on stdout from ASCII text on stdin.\n"
        "\n"
        "options:\n"
        "  -h           print this help and exit\n"
        "\n"
        "  -C channel   0 for 1070/1270 Hz, 1 for 2025/2225 Hz (currently 0)\n"
        "  -G gain      scale the generated samples by a float in (0,1]\n"
        "  -T bits      stop bits per character (currently %u)\n"
        "  -P bits      parity bits per character (currently %u)\n"
        "  -D bits      data bits per character (currently %u)\n"
        "  -p parity    parity to use: 0=space, 1=mark, 2=even, 3=odd (currently %u)\n"
        "  -b bits      bit-width of each generated sample (8 or 16, currently 16)\n"
        "  -m text      synthesize given text instead of reading input stream\n"
        "  -F file      read text from file, or stdin when absent or \"-\"\n"
        "  -o file      write audio to file, or stdout when absent or \"-\"\n"
        "  -r value     value=1 generates audio in real time (currently 0)\n"
        ,default_config.stop_bits
        ,default_config.parity_bits
        ,default_config.data_bits
        ,default_config.parity
    );
}

static int parse_opts(struct gen_state *s, int argc, char *argv[], uint8_t *bits, FILE **input_stream, FILE **output_stream)
{
    long value = 0;
    int ch;
    while ((ch = getopt(argc, argv, "C:G:T:P:D:p:b:m:F:o:r:h")) != -1) {
        switch (ch) {
            case 'C':
                if (parse_opt("C", optarg, 0, CHAN_max - 1, &value))
                    return -1;
                s->byte_state.channel = (enum channel) value;
                s->byte_state.bit_state.channel = (enum channel) value;
                break;

            case 'G':
                if (parse_gain(optarg, &s->gain))
                    return -1;
                break;

            case 'T':
                if (parse_opt("T", optarg, 1, 8, &value))
                    return -1;
                s->serial.stop_bits = (uint8_t) value;
                break;

            case 'P':
                if (parse_opt("P", optarg, 0, 1, &value))
                    return -1;
                s->serial.parity_bits = (uint8_t) value;
                break;

            case 'D':
                if (parse_opt("D", optarg, 1, 8, &value))
                    return -1;
                s->serial.data_bits = (uint8_t) value;
                break;

            case 'p':
                if (parse_opt("p", optarg, PARITY_SPACE, PARITY_ODD, &value))
                    return -1;
                s->serial.parity = (enum parity) value;
                break;

            case 'b':
                if (parse_opt("b", optarg, 0, 16, &value))
                    return -1;
                *bits = (uint8_t) value;
                break;

            case 'm': *input_stream         = fmemopen(optarg, strlen(optarg), "r");   break;
            case 'F': *input_stream         = open_file(optarg, "r", stdin );          break;
            case 'o': *output_stream        = open_file(optarg, "w", stdout);          break;

            case 'r':
                if (parse_opt("r", optarg, 0, 1, &value))
                    return -1;
                s->realtime = (bool) value;
                break;

            case 'h':
                print_usage(stdout);
                exit(EXIT_SUCCESS);

            default: fprintf(stderr, "args error before argument index %d\n", optind); return -1;
        }
    }

    // push_raw_word() in encode.c holds one character in a uint16_t, so a framing
    // wider than that cannot be emitted at all.
    {
        const unsigned int bit_times = NUM_START_BITS + s->serial.data_bits
                                     + s->serial.parity_bits + s->serial.stop_bits;

        if (bit_times > 16) {
            fprintf(stderr, "-D, -P, -T: %u bit-times per character exceeds the 16 bit encoder word\n",
                    bit_times);
            return -1;
        }
    }

    return 0;
}

static void null_handler(int ignored)
{
    (void)ignored;
}

sines_init init_sines8;
sines_init init_sines16;

encode_pusher encode_bytes8, encode_carrier8;
encode_pusher encode_bytes16, encode_carrier16;

// returns zero on failure
int main(int argc, char* argv[])
{
    struct gen_state _s = {
        .serial = { SERIAL_CONFIG_BELL103_INIT },
        .byte_state = {
            .channel = CHAN_ZERO,
        },
        .gain      = 0.5,
    }, *s = &_s;

    FILE *input_stream = stdin;
    FILE *output_stream = stdout;
    uint8_t bits = 16;
    int rc = parse_opts(s, argc, argv, &bits, &input_stream, &output_stream);
    if (rc)
        exit(EXIT_FAILURE);

    struct {
        encode_pusher *bytes, *carrier;
        sines_init *sines;
    } encoders[] = {
        [8]  = { encode_bytes8 , encode_carrier8 , init_sines8  },
        [16] = { encode_bytes16, encode_carrier16, init_sines16 },
    };

    if (bits >= sizeof(encoders) / sizeof(encoders[0]) || ! encoders[bits].bytes) {
        fprintf(stderr, "No encoder found for bits=%d\n", bits);
        exit(EXIT_FAILURE);
    }

    encode_pusher *encode_bytes = encoders[bits].bytes;
    encode_pusher *encode_carrier = encoders[bits].carrier;
    sines_init *init_sines = encoders[bits].sines;

    if (! input_stream) {
        fprintf(stderr, "Failed to open input stream : %s\n", strerror(errno));
        exit(EXIT_FAILURE);
    }

    if (! output_stream) {
        fprintf(stderr, "Failed to open output stream : %s\n", strerror(errno));
        exit(EXIT_FAILURE);
    }

    init_sines(&s->byte_state.bit_state.sample_state.quadrant, s->gain);

    size_t dropped = 0;

    if (s->realtime) {
        int input_fd = fileno(input_stream);
        struct timeval tv = { .tv_usec = 1.0 / SAMPLE_RATE * 1000000 };
        struct itimerval it = { .it_interval = tv, .it_value = tv };

        // Do not buffer output at all
        setvbuf(stdout, NULL, _IONBF, 0);

        // Ignore SIGALRM except to wake us up
        signal(SIGALRM, null_handler);

        // Set up periodic SIGALRM
        setitimer(ITIMER_REAL, &it, NULL);

        struct termios tio;
        tcgetattr(input_fd, &tio);
        // Enable extreme non-blocking (return from read() as quickly as possible,
        // possibly with no data)
        tio.c_lflag &= ~ICANON;
        tio.c_cc[VMIN] = 0;
        tio.c_cc[VTIME] = 0;
        tcsetattr(input_fd, TCSANOW, &tio);

        sigset_t set;
        sigemptyset(&set);

        DATA_TYPE out = 0;
        while (true) { // detecting EOF is impossible, so Ctrl-C or Ctrl-\ is expected
            char ch = 0;
            sigsuspend(&set);
            int result = read(input_fd, &ch, 1);

            // The ignoring of the return value of encode_bytes implies that we
            // do not expect the input to arrive at a higher rate than we can
            // encode (about 300/11=27 characters per second). If data does in
            // fact arrive faster than we can process it, bytes that are not
            // accepted by encode_bytes will be dropped (because they will be
            // replaced with a new byte by the next time encode_bytes is
            // called). This is a reasonable behavior for "realtime" mode.
            bool emit_sample = true;
            if (result > 0 && ! representable(&s->serial, ch)) {
                dropped++;
                emit_sample = false;
            } else {
                (void)encode_bytes(&s->serial, &s->byte_state, result > 0, s->byte_state.channel, ch, &out);
            }

            if (result < 0)
                break;

            if (emit_sample)
                fwrite(&out, bits / CHAR_BIT, 1, output_stream);
        }
    } else {
        for (size_t i = 0; i < SAMPLES_PER_BIT; /* incremented inside loop */) {
            DATA_TYPE out = 0;
            if (encode_carrier(&s->serial, &s->byte_state, true, s->byte_state.channel, 0, &out))
                i++;
            fwrite(&out, bits / CHAR_BIT, 1, output_stream);
        }

        char ch = 0;
        rc = fread(&ch, 1, 1, input_stream);
        while (rc == 1) {
            DATA_TYPE out = 0;

            if (representable(&s->serial, ch)) {
                if (encode_bytes(&s->serial, &s->byte_state, true, s->byte_state.channel, ch, &out))
                    rc = fread(&ch, 1, 1, input_stream);
                fwrite(&out, bits / CHAR_BIT, 1, output_stream);
            } else {
                // A byte with no representation contributes no sample at all.
                dropped++;
                rc = fread(&ch, 1, 1, input_stream);
            }
        }

        for (size_t i = 0; i < SAMPLES_PER_BIT; /* incremented inside loop */) {
            DATA_TYPE out = 0;
            if (encode_carrier(&s->serial, &s->byte_state, true, s->byte_state.channel, 0, &out))
                i++;
            fwrite(&out, bits / CHAR_BIT, 1, output_stream);
        }
    }

    // drain the encoder
    {
        DATA_TYPE out = 0;
        while (! encode_carrier(&s->serial, &s->byte_state, true, s->byte_state.channel, 0, &out))
            fwrite(&out, bits / CHAR_BIT, 1, output_stream);
    }

    if (dropped)
        fprintf(stderr, "Dropped %zu byte(s) with no representation in %u data bits\n",
                dropped, (unsigned) s->serial.data_bits);

    return 0;
}
