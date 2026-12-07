#!/bin/bash
set -euo pipefail
temp=$(mktemp -d)
here="$(dirname "$0")"
: "${TOP:=$here/..}"
: "${GEN:=$TOP/build/host/gen}"
: "${LISTEN:=$TOP/build/host/listen}"
: "${SIM_TOP:=$TOP/build/host/sim-top}"
${TRAP:-trap} "rm -rf $temp" EXIT

source "$here/sim-gate.sh"

# The hearing direction. The teletype answers on channel 1, the firmware
# demodulates that and writes what it hears to the host link. The waveform and
# the wanted text are the shared gate library's, the complete audio gen
# produces, so this gate answers about the same audio and the same string
# scripts/test-sim-avr.sh and scripts/test-sim-lemta.sh do.
printf '%s' "$GATE_TEXT" > "$temp/want"
gate_waveform "$GEN" "$temp/answer.raw"
"$SIM_TOP" -F "$temp/answer.raw" -m 'hello' -o "$temp/injected.raw" 2>/dev/null |
    cat > "$temp/heard"

# The modulation direction. The modem injects channel 0 samples at the 8-bit
# width of the DAC, and a demodulator reads them back byte for byte; the burst
# has to survive whole, not just its last character. That multi-character burst
# is this gate's own question, wider than the single byte scripts/test-sim-avr.sh
# asserts, but the listen tuning is the shared library's, so the widths cannot
# drift apart.
printf 'hello' > "$temp/want-byte"
"$LISTEN" "${MOD_LISTEN_ARGS[@]}" < "$temp/injected.raw" > "$temp/modulated"

cmp "$temp/want" "$temp/heard" &&
    cmp "$temp/want-byte" "$temp/modulated" &&
    echo good || (echo bad: $temp ; false)
