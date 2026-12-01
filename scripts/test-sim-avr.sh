#!/bin/bash
set -euo pipefail
temp=$(mktemp -d)
here="$(dirname "$0")"
: "${TOP:=$here/..}"
: "${GEN:=$TOP/build/host/gen}"
: "${LISTEN:=$TOP/build/host/listen}"
: "${SIM_AVR_TOP:=$TOP/build/sim/sim-avr-top}"
: "${SIM_AVR_ELF:=$TOP/build/sim/sim-avr.elf}"
: "${SIM_AVR_EEPROM:=$TOP/build/sim/sim-avr.eeprom}"
${TRAP:-trap} "rm -rf $temp" EXIT

# The same two directions scripts/test-sim.sh checks, with the firmware's
# compiled ELF running on a libsimavr core instead of the plain simulator's
# stand-in peripherals, and a third that has no twin there: the modem repeating
# what it demodulated, which the plain simulator's driver has no way to ask of
# the firmware. Both halves of the build are optional: without libsimavr or the
# AVR compiler there is nothing to run, and the check says so rather than failing.
if [[ ! -x "$SIM_AVR_TOP" || ! -f "$SIM_AVR_ELF" ||
    ! -f "$SIM_AVR_EEPROM" ]]; then
    echo skip: no sim-avr build
    exit 0
fi

# The hearing direction. The teletype answers on channel 1, the firmware
# demodulates that and writes what it hears to the host link.
printf 'hello from the terminal' > "$temp/want"
printf 'hello from the terminal' | "$GEN" -C 1 > "$temp/answer.raw"
"$SIM_AVR_TOP" -E "$SIM_AVR_EEPROM" -F "$temp/answer.raw" \
    -m 'A' -o "$temp/injected.raw" "$SIM_AVR_ELF" 2>/dev/null |
    cat > "$temp/heard"

# The modulation direction. The modem injects channel 0 samples at the 8-bit
# width of the DAC, and a demodulator reads them back. The one byte the host
# link was offered is the host's own question, what it typed has to arrive;
# the wider bursts (2, 5 and 23 bytes measured against this ELF) all come back
# whole, and the whole gate text is the question the reflection below asks,
# which is a different question because nobody typed those bytes.
printf 'A' > "$temp/want-byte"
"$LISTEN" -b 8 -C 0 -W 7 -T 10 -H 10 -O 12 < "$temp/injected.raw" > "$temp/modulated"

# The reflection. -e flips the repeater cell in the ELF's RAM, after which the
# modem feeds every byte its demodulator frames into its own encoder's queue,
# so the waveform that comes out of the DAC cell is the part's re-transmission
# of what it heard rather than of what its host typed. Nothing is typed on this
# run, which is the point: the bytes the encoder emits have no other source, so
# a listen that returns the whole gate text has been read by the firmware's
# decoder, written by the firmware's encoder, and demodulated again by the
# host's.
"$SIM_AVR_TOP" -E "$SIM_AVR_EEPROM" -e -F "$temp/answer.raw" \
    -o "$temp/reflected.raw" "$SIM_AVR_ELF" > /dev/null 2>&1
"$LISTEN" -b 8 -C 0 -W 7 -T 10 -H 10 -O 12 < "$temp/reflected.raw" > "$temp/reflected-text"

cmp "$temp/want" "$temp/heard" &&
    cmp "$temp/want-byte" "$temp/modulated" &&
    cmp "$temp/want" "$temp/reflected-text" &&
    echo good || (echo bad: $temp ; false)
