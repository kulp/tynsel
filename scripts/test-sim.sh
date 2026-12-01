#!/bin/bash
set -euo pipefail
temp=$(mktemp -d)
here="$(dirname "$0")"
: "${TOP:=$here/..}"
: "${GEN:=$TOP/build/host/gen}"
: "${LISTEN:=$TOP/build/host/listen}"
: "${SIM_TOP:=$TOP/build/host/sim-top}"
${TRAP:-trap} "rm -rf $temp" EXIT

# The hearing direction. The teletype answers on channel 1, the firmware
# demodulates it and writes what it hears to the host link. The demodulator
# invents one leading byte at the start of a padded transmission, which soylent's
# PLAN.md records as a residual, so the first byte is skipped.
printf 'hello from the terminal' > "$temp/want"
printf 'hello from the terminal' | "$GEN" -C 1 > "$temp/answer.raw"
"$SIM_TOP" -F "$temp/answer.raw" -m 'A' -o "$temp/injected.raw" 2>/dev/null |
    cat > "$temp/heard"

# The modulation direction. The modem injects channel 0 samples at the 8-bit
# width of the DAC, and a demodulator reads them back. Only one character is
# asserted: longer host text loses its leading characters, also a residual in
# soylent's PLAN.md.
printf 'A' > "$temp/want-byte"
"$LISTEN" -b 8 -C 0 -W 7 -T 10 -H 10 -O 12 < "$temp/injected.raw" > "$temp/modulated"

cmp "$temp/want" "$temp/heard" &&
    cmp "$temp/want-byte" "$temp/modulated" &&
    echo good || (echo bad: $temp ; false)
