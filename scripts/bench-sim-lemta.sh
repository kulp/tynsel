#!/bin/bash
# Where the lemta model gate's wall time goes, measured.
#
# The cost is Atmel's own model of the part: a Verilated cycle-accurate
# simulation of the hardware, shipped as a prebuilt .so inside the device family
# package (scripts/sim-gate.sh gets it out of the pinned checkout, where
# test/Makefile's unpack rule unzips '*.so' '*.pdsc' '*.atdf'), so it cannot be
# rebuilt with better flags and the interface exposes no fast-mode switch. Two
# ideas for speeding it up were tried and measured, and both came back the same
# way about the driver:
#
#   Asking the model to run a batch of emulated instructions in one call (its
#   step takes a count, and the pack's Model::core::step loops on that argument)
#   at batches 1, 16 and 256 over 900 waveform samples gave 286 s, 285 s and 281
#   s of emulation, with the captured modulation byte-identical between rows.
#   The driver's per-instruction probes: the ready-flag read, the pump counter
#   and the halt check, each a call into the model's memory map, are noise
#   against the model's own stepping. Running to a breakpoint instead removes
#   the same calls, so it buys nothing either, and no knob for it is kept.
#
# What does move the clock is the waveform's length: 0.31 seconds a sample
# (900 samples cost 286 s of emulation, after the container's 4 s floor of
# driver compile and model boot). gen puts 300 bits of constant carrier before
# the first character and carrier again after the last, which is why
# scripts/sim-gate.sh trims those runs and why `make test-slow` runs the trimmed
# tier while `make test-sim-lemta` keeps the whole waveform.
#
# Rows: the container's floor (two samples), then each count in SAMPLES. Each
# row is one container run, so SAMPLES='300 900' costs about six minutes; add
# the gate's trimmed length (7911) only when the 41m figure needs confirming.
# Nothing here asserts anything, which is scripts/test-sim-lemta.sh's business.
#
#   SAMPLES='300 900' ./scripts/bench-sim-lemta.sh
set -euo pipefail

temp=$(mktemp -d)
here="$(dirname "$0")"
root="$here/.."
${TRAP:-trap} "rm -rf $temp" EXIT
source "$here/sim-gate.sh"

# The library lives inside the lemta checkout, and a host that has never
# cloned it has nothing to measure, so the bench says skip rather than
# fail, the way the gates and the probe do.
if [ -z "${LEMTA_PREFIX:-}" ]; then
  echo "skip: LEMTA_PREFIX is not set to a lemta checkout" >&2
  exit 0
fi
lemta_prefix="$LEMTA_PREFIX"
lib="$lemta_prefix/test/unpacked/simulator/linux64/libattinyxb.so"

gate_skip_missing "the sim-lemta build" "$root/build/sim/sim-lemta-top" \
    "$root/build/sim/sim-lemta.elf" "$root/build/sim/sim-lemta.addr"
gate_skip_missing "the lemta pack library" "$lib"
gate_skip_missing "gen and listen" "$root/build/host/gen" "$root/build/host/listen"

samples="${SAMPLES:-300 900}"

gate_waveform "$root/build/host/gen" "$temp/answer.raw"
full=$(( $(wc -c < "$temp/answer.raw") / 2 ))
printf 'gate waveform %s samples, of which the characters are %s\n' \
    "$full" "$(( ${#GATE_TEXT} * 297 ))"

# The container's fixed cost first: the driver is compiled inside it and the
# model boots, so every row below carries that much time whatever it measures.
head -c 4 "$temp/answer.raw" > "$temp/two.raw"
start=$SECONDS
rc=0
gate_lemta_run "$root" "$root/build/sim/sim-lemta-top" "$root/build/sim/sim-lemta.elf" \
    "$root/build/sim/sim-lemta.addr" "$lib" "$temp/two.raw" "$temp" > /dev/null 2>&1 || rc=$?
floor=$(( SECONDS - start ))
printf 'floor (driver compile, model boot) %3s seconds, status %s\n' "$floor" "$rc"

for n in $samples; do
    head -c $((n * 2)) "$temp/answer.raw" > "$temp/short.raw"
    start=$SECONDS
    rc=0
    gate_lemta_run "$root" "$root/build/sim/sim-lemta-top" "$root/build/sim/sim-lemta.elf" \
        "$root/build/sim/sim-lemta.addr" "$lib" "$temp/short.raw" "$temp" || rc=$?
    secs=$(( SECONDS - start ))
    printf 'samples %6s status %s seconds %5s emulation %5s per sample %.3f\n' \
        "$n" "$rc" "$secs" "$(( secs - floor ))" \
        "$(awk -v e="$((secs - floor))" -v n="$n" 'BEGIN { printf "%.3f", e / n }')"
done
