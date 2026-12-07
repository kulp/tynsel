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

source "$here/sim-gate.sh"

# The same two directions scripts/test-sim.sh checks, with the firmware's
# compiled ELF running on a libsimavr core instead of the plain simulator's
# stand-in peripherals, and a third that has no twin there: the modem repeating
# what it demodulated, which the plain simulator's driver has no way to ask of
# the firmware. Both halves of the build are optional: without libsimavr or the
# AVR compiler there is nothing to run, and the check says so rather than failing.
gate_skip_missing "the sim-avr build" "$SIM_AVR_TOP" "$SIM_AVR_ELF" "$SIM_AVR_EEPROM"

# The hearing direction. The teletype answers on channel 1, the firmware
# demodulates that and writes what it hears to the host link. The waveform and
# the wanted text come from the shared gate library, so this gate and the model
# gate answer about the same audio and the same string.
printf '%s' "$GATE_TEXT" > "$temp/want"
gate_waveform "$GEN" "$temp/answer.raw"
"$SIM_AVR_TOP" -E "$SIM_AVR_EEPROM" -F "$temp/answer.raw" \
    -m 'A' -o "$temp/injected.raw" "$SIM_AVR_ELF" 2>/dev/null |
    cat > "$temp/heard"

# The modulation direction. The modem injects channel 0 samples at the 8-bit
# width of the DAC, and a demodulator reads them back. The one byte the host
# link was offered is the host's own question, what it typed has to arrive;
# the wider bursts (2, 5 and 23 bytes measured against this ELF) all come back
# whole, and the whole gate text is the question the reflection below asks,
# which is a different question because nobody typed those bytes. Only one byte
# is asserted here, the way scripts/sim-gate.sh's round trip asserts it, so
# both gates ask the same question of the same audio.
gate_modulation_round_trip "$LISTEN" "$temp/injected.raw" "$temp/want-byte" || {
    echo bad: the modulation did not round trip byte for byte
    echo "bad: $temp"
    false
}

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
"$LISTEN" "${MOD_LISTEN_ARGS[@]}" < "$temp/reflected.raw" |
    cmp -s - "$temp/want" || {
    echo bad: the bytes the modem demodulated did not come back as audio
    echo "bad: $temp"
    false
}

cmp "$temp/want" "$temp/heard" && echo good || (echo bad: $temp ; false)
