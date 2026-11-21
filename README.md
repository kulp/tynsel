# tynsel

**tynsel** tries to be a space- and time-efficient software modem allowing data to be transmitted and received by 300-baud [FSK] using the [Bell 103 dataset]. This is an obsolete technology from the 1980s, and is not meant to be used in new projects, but it could in principle be used to enable the use of ancient hardware.

**Before you use tynsel, look at [minimodem] instead; it is much more capable software than tynsel.**

## Rationale

This code is intentionally written to fit in an AVR [ATTINY412] microcontroller and therefore to use less than 256 bytes of RAM and 4KiB of program space.

The (non-working) implementation in the `avr-top` binary allows for manual checking that the program size is appropriately small. The (working) UNIX implementation in the `gen` and `listen` binaries can interact with the physical (audio) world via tools like [SoX], as shown in examples below.

Someday, the tynsel software might be hosted within a hardware design like [soylent].

## What the silicon must provide

The firmware modulates audio through `DAC0` and takes its sample clock from `ADC0`, whose
readiness interrupt is the only thing that releases the modem from sleep, so the microcontroller
has to provide both peripherals and a single interrupt, that ADC readiness event, which drives
both directions because the speaking side rides the same clock synchronously and needs no event
of its own, plus enough RAM for the encoder and decoder state. The [ATTINY412] named above has
both. A design that places a part without a DAC, such as an ATtiny202, cannot run this firmware;
soylent's board layout currently does, and its README records that as an open item.

Each direction has its own channel: the modem injects the originate pair (1070 and 1270 Hz)
on channel 0 and demodulates the answer pair (2225 and 2025 Hz) on channel 1, which is what the
teletype's own modem datasheet describes. The demodulator needs an 8 sample window for the
answer pair; a narrower one invents a character at the start of a transmission. The MCU name
is the `F_MCU` variable in the `Makefile`, so the part can be changed without touching source.

The `sim-top` target compiles `src/avr-top.c` with the plain host compiler against the stand-in
headers in `src/sim/`, and `scripts/test-sim.sh` round trips text in each direction through
it, so the embedded path is compiled and exercised on a machine with no `avr-gcc`.

## Building

In order to compute the notch filter coefficients, you will need the `signal` package installed for [GNU Octave]:

    octave --eval "pkg install -forge signal control"

The computed header `coeffs_8000_150_.h` is checked in, so an ordinary build needs no Octave. After changing `scripts/gen_notch.m` or the `FREQUENCY_LIST` in `src/types.h`, regenerate it explicitly:

    make REGEN_COEFFS=1 coeffs_8000_150_.h

Unless you are building for an AVR target like the [ATTINY412], you probably want to build just the `gen` and `listen` targets:

    make gen listen

## Basic functionality

The `gen` binary takes ASCII data on `stdin` and produces raw monoaural audio on `stdout` as 16-bit signed integers at 8000Hz by default. The `listen` binary does the reverse, so they can be chained together, as illustrated in the examples below.

Until more documentation is written, you can get an idea of the available options by reviewing the `parse_opts` functions in `src/gen.c` and `src/listen.c`.

## Example usage

The following command will emit "hello":

    echo "hello" | ./gen | ./listen

You can listen to the output using [SoX]'s `play` command:

    echo "hello, world" | ./gen |
        play --rate 8000 --encoding signed --bits 16 --type raw -

By default, `gen` produces produces only enough samples to represent its input, plus a bit of carrier padding at the beginning and end of transmission.

You can use `gen` to generate data in real time, using the `-r 1` option; in this case, input received from the keyboard will be translated and played out your default sound device:

    ./gen -r 1 |
        play --rate 8000 --encoding signed --bits 16 --type raw --no-show-progress -

### Interoperating with [minimodem]

Sending from [minimodem] and receiving in tynsel:

    echo 'hello from minimodem' |
        minimodem --tx 300 --volume 0.5 --file minimodem.wav --samplerate 8000 --stopbits 2
    sox minimodem.wav --encoding signed --bits 16 --type raw - |
        ./listen -C 0

Sending from tynsel and receiving in [minimodem]:

    echo 'hello from tynsel' |
        ./gen -C 0 |
        sox --rate 8000 --encoding signed --bits 16 --type raw - gen.wav
    minimodem --rx 300 --file gen.wav

[FSK]: https://en.wikipedia.org/wiki/Frequency-shift_keying
[Bell 103 dataset]: https://en.wikipedia.org/wiki/Bell_103_modem
[ATTINY412]: https://www.microchip.com/wwwproducts/en/ATTINY412
[SoX]: http://sox.sourceforge.net
[soylent]: https://github.com/kulp/soylent
[minimodem]: http://www.whence.com/minimodem/
[GNU Octave]: https://octave.org
