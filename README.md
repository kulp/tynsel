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

The `sim-avr-top` target also builds `sim-avr.elf`, the same `src/avr-top.c` compiled by
`avr-gcc` for `F_MCU`, and runs that ELF under a libsimavr core: the driver pushes each audio
sample into the part's ADC cell, wakes the firmware through the clock's interrupt vector, and
reads the modulation back out of the DAC cell, so the interrupt and sleep semantics of real
silicon are part of the test rather than assumed by it. `scripts/test-sim-avr.sh` checks the
same two directions `scripts/test-sim.sh` checks, and a third that has no twin
there because the plain simulator's driver has nothing to ask of the firmware:
`-e` flips a cell in the ELF's RAM that puts the modem in repeater mode, where
every byte its demodulator frames also goes into its own encoder's queue, so
the waveform read back out of the DAC cell is the part's re-transmission of what
it heard rather than of what its host typed. Nothing is typed on that run, and
the host demodulator returns the whole gate text from the reflected audio, which
is the one place in the test path where a byte travels from the firmware's
decoder to the firmware's encoder with no host on either side of it. Both halves
are optional the way `avr-top` is: with no `avr-gcc` or no libsimavr the targets are skipped with a warning and the check
prints `skip:` instead of failing.

The `sim-lemta-top` target runs that same ELF on the pack's own model of the part, the shared
library that ships inside the pinned [lemta] checkout. Where `src/sim-avr/avr/io.h` replaces
the modem block the datasheet describes, this path compiles the firmware against the toolchain's
real device headers, and the model reads the part description that ships in the same pack as
the library, so the datasheet's numbers are checked against two independent implementations
rather than one. `src/sim-lemta` holds the driver and the firmware's end of the host link: it
loads the linked ELF through the ELF's
own program headers, which are what say which bytes of the file answer to flash and
which to the RAM, writes a result into the ADC's register group and raises the
readiness flag the way a real measurement landing does, and reaches the host link at the
address `avr-nm` published when the ELF linked, which is where the firmware's own `host_read`
and `host_write` keep their buffers. The model answers the ADC's result register with a
conversion of its own rather than the sample the driver parked, which is why the waveform
the firmware demodulates reaches the decoder through RAM: `host_sample()` hands over the
byte the driver wrote in the buffer the decoder loads with a plain load. The DAC's cell
answers with the waveform the model generates from the modulation the firmware writes, and
advances about three times as often as those writes, so the modulation direction is recorded
one byte per change of that cell; that recording decodes back to the character the host link
was offered, byte for byte, which the gate asserts. What stays short of the libsimavr gate
is the hearing direction, whose status on a complete waveform this gate reports rather than
asserts. What this gate proves is that the firmware boots against the modern register shapes,
runs at the event rhythm the interrupt cells give it, reads the RAM the driver wrote, and
modulates byte for byte. The
result register is 16 bit wide exactly as on the target, so this ELF builds the same codec
widths as the libsimavr gate: 8 bit out through the DAC, 16 bit in through the ADC. The
modern register sets the toolchain types these peripherals
with carry no waveform clocking fields at all, so the lemta branch of `init` points the
part's clock master at the 32 kHz oscillator instead. `scripts/test-sim-lemta.sh` checks that
boot, that rhythm, that crossing and that modulation round trip, and reports what the model
hears rather than asserting it. Where the model's ADC handler never fires, the driver
bounds the events that hand the decoder no measurement, so the tier comes back bad
with a line naming the count instead of running until it is killed, as lemta-findings.md
records that host. `make test-slow` runs this gate with the waveform's
carrier runs trimmed to 20 bits either side of the characters, which is 41m instead
of 1h55m on the host that measured it, because the model costs about a third of a
second per waveform sample; `scripts/sim-gate.sh` proves that trimmed audio decodes
to the same text before any of it is spent on the model, and `make test-sim-lemta`
keeps the whole waveform. Neither tier is in `make test`, which stays the fast host
suite. The library is x86-64 Linux code by the checkout's own
`docker/Dockerfile`, so the
check runs natively on that platform and through a container elsewhere, and it prints `skip:`
when the checkout, the library or the container host is missing, the way the libsimavr check
does.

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
[lemta]: https://github.com/kulp/lemta
