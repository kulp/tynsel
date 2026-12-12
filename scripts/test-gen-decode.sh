#!/bin/bash
# shellcheck disable=SC2015
set -euo pipefail
temp=$(mktemp -d)
here="$(dirname "$0")"
: "${TOP:=$here/..}"
: "${GEN:=$TOP/build/host/gen}"
: "${LISTEN:=$TOP/build/host/listen}"
${TRAP:-trap} "rm -rf $temp" EXIT

# Channel 0, the pair the modem injects: 1070 and 1270 Hz, 500 printable bytes in
# and back out.
head -c500 /dev/urandom | LC_ALL=C tr -c '[:graph:]' ' ' > "$temp"/str || true
"$GEN" -F "$temp"/str |
    tee "$temp"/gen-raw |
    "$LISTEN" -C 0 -W 7 -T 10 -H 10 -O 12 |
    tee "$temp"/decoded |
    cmp "$temp"/str /dev/stdin &&
    echo "good: channel 0" || (
        echo "bad: channel 0, $temp"
        false
    )

# Channel 1, the pair the teletype answers on: 2025 and 2225 Hz.
head -c500 /dev/urandom | LC_ALL=C tr -c '[:graph:]' ' ' > "$temp"/answer || true
"$GEN" -C 1 -F "$temp"/answer |
    "$LISTEN" -C 1 -W 7 -T 10 -H 10 -O 12 |
    cmp "$temp"/answer /dev/stdin &&
    echo "good: channel 1" || (
        echo "bad: channel 1, $temp"
        false
    )

# Bell 103 framing: a byte with the eighth bit set has no representation in seven
# data bits, and gen reports the drop instead of masking the byte into another one.
printf 'ABC\xC3' | "$GEN" > "$temp"/framed 2> "$temp"/rejected
"$LISTEN" -C 0 -W 7 -T 10 -H 10 -O 12 < "$temp"/framed |
    cmp <(printf 'ABC') /dev/stdin &&
    grep -q 'no representation in 7 data bits' "$temp"/rejected &&
    echo "good: framing" || (
        echo "bad: framing, $temp"
        false
    )

# The firmware top, compiled and run for the host.
"$here"/test-sim.sh > /dev/null &&
    echo "good: sim top" || (
        echo "bad: sim top, $temp"
        false
    )
