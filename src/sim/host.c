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

// The host end of the modem as the ELF sees it: src/sim-avr/sim-avr-top.c
// owns the wire, and this file gives the firmware something to call across
// it. Both buffers are RAM the simulator can reach, so the driver pushes the
// bytes it would have typed and pulls the bytes it would have printed, and
// the firmware's side of the two functions is byte for byte what src/sim/top.c
// implements for the plain simulator.

#include <stdint.h>

#include "host.h"
#include "registers.h"

// The volatile keeps the link's loads and stores visible across the driver's
// peek-and-refill: the firmware is stopped mid-loop while the driver reads and
// writes these fields from underneath it.
volatile struct tynsel_sim_host tynsel_sim_host;

// Local echo, off unless something outside the firmware asks for it: the modem
// feeds the byte it has just demodulated into the queue its own encoder works
// from, so the waveform it injects says the same thing as the waveform it heard.
// That is what a transmit-only modem's own repeater mode does, and it is a
// mode rather than a default because a modem with a host on the line has its
// host's typed bytes to carry, and it is not that host's business whether the
// answer comes back on the carrier too. Nothing in the firmware's own build
// path ever sets the cell; the simulator that wants the reflection writes it
// into RAM by the name the link published, the way it reaches the host link.
volatile uint8_t tynsel_sim_echo;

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

    // Echo mode
    if (tynsel_sim_echo && tynsel_sim_host.in_len < TYNSEL_HOST_BUFFER_BYTES) {
        tynsel_sim_host.in_buf[tynsel_sim_host.in_len++] = byte;
    }
}
