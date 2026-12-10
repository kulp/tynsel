#!/bin/bash
set -euo pipefail
temp=$(mktemp -d)
here="$(dirname "$0")"
: "${TOP:=$here/..}"
: "${GEN:=$TOP/build/host/gen}"
: "${LISTEN:=$TOP/build/host/listen}"
${TRAP:-trap} "rm -rf $temp" EXIT
head -c500 /dev/urandom | LC_ALL=C tr -c '[:graph:]' ' ' > $temp/str || true
"$GEN" -F $temp/str |
    tee $temp/gen-raw |
    "$LISTEN" -C 0 -W 7 -T 10 -H 10 -O 12 |
    tee "$temp"/decoded |
    cmp "$temp"/str /dev/stdin &&
    echo good || (echo bad: "$temp" ; false)

# The firmware top, compiled and run for the host.
# shellcheck disable=SC2015
"$here"/test-sim.sh > /dev/null &&
    echo "good: sim top" || (echo "bad: sim top, $temp" ; false)
