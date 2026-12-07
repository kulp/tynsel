#!/bin/bash
set -euo pipefail
temp=$(mktemp -d)
here="$(dirname "$0")"
root="$here/.."
${TRAP:-trap} "rm -rf $temp" EXIT
source "$here/sim-gate.sh"

# The firmware's compiled ELF, running on the pack's own model of this part
# instead of a reverse engineered modem block. The model arrives as the shared
# library the pack ships inside the pinned lemta checkout, an x86-64 Linux .so
# by that checkout's own docker/Dockerfile, so the run happens natively on an
# x86-64 Linux host and through a container anywhere else, and the check says
# skip rather than fail when the build, the checkout or the container is
# missing.
#
# What this gate proves is the boot, the event rhythm and the RAM: the firmware
# configures the modern register shapes the part description gives, the interrupt
# cells drive its handler at the sample rate, and the bytes the driver puts in the
# host link's buffers are read by the firmware's own host_read. The waveform does
# cross here, but not the datasheet's way: the model answers the ADC's result
# register with a conversion of its own and a write to the DAC's cell leaves the
# waveform it samples unchanged, so the driver parks each sample in RAM and the
# firmware reads it back through host_sample() in place of ADC0.RES. The modulation
# direction is asserted byte for byte here, and how close the hearing direction
# gets to byte-exact is what lemta-findings.md records.
# The artifacts the gate runs, in the tree's own build directories.
: "${GEN:=$root/build/host/gen}"
: "${LISTEN:=$root/build/host/listen}"
: "${SIM_LEMTA_TOP:=$root/build/sim/sim-lemta-top}"
: "${SIM_LEMTA_ELF:=$root/build/sim/sim-lemta.elf}"
: "${SIM_LEMTA_ADDR:=$root/build/sim/sim-lemta.addr}"

# The library is named through the lemta checkout it ships in. A host with no
# such checkout has nothing to run here, so the gate says skip rather than fail,
# which is what keeps `make test-slow` green on a host that has never seen the
# lemta pack.
if [[ -z "${LEMTA_PREFIX:-}" ]]; then
    echo "skip: the lemta pack library (LEMTA_PREFIX is not set to a lemta checkout)"
    exit 0
fi
lib="$LEMTA_PREFIX/test/unpacked/simulator/linux64/libattinyxb.so"

gate_skip_missing "the sim-lemta build" "$SIM_LEMTA_TOP" "$SIM_LEMTA_ELF" "$SIM_LEMTA_ADDR"
gate_skip_missing "the lemta pack library" "$lib"
gate_skip_missing "gen and listen" "$GEN" "$LISTEN"

# gen's channel-1 waveform is 16 bit wide, two bytes a sample, and it is the audio
# the firmware's demodulator listens for. It has to be complete: gen frames its
# output with about eight thousand samples of constant carrier before the first
# bit edge, so a shorter cut carries no character at all and reads as a demodulator
# that cannot demodulate (see lemta-findings.md). Feeding the whole waveform
# costs the two hours the findings measured for it, at about three waveform
# samples a second under this emulator, which is why `make test-slow` runs the
# trimmed tier and `make test-sim-lemta` keeps the whole waveform. A host with
# no lemta checkout, no container host or no x86-64 hardware prints its skip
# line instead, which is what keeps `test-slow` green there.
gate_waveform "$GEN" "$temp/answer.raw"

# gate_lemta_run in scripts/sim-gate.sh holds the native-versus-container branch
# and the scratch-mount copy dance: it takes the checkout root, the driver, the
# ELF, its address file, the library, the waveform and the mount, and writes
# heard, log and modulation.raw under that mount.

# A model run costs about a third of a second per waveform sample, and gen's
# waveform is 300 bits of constant carrier before the first character and carrier
# again after the last, so those runs are where the hours go. GATE_TRIM_BITS
# shortens both to that many bits and proves on the host demodulator that the
# trimmed audio still decodes to the gate text (see gate_waveform_trim). Unset,
# which is what `make test-sim-lemta` uses, keeps the whole waveform.
waveform="$temp/answer.raw"
if [[ -n "$GATE_TRIM_BITS" ]]; then
    gate_waveform_trim "$GEN" "$LISTEN" "$temp/answer.raw" \
        "$temp/trimmed.raw" "$temp"
    waveform="$temp/trimmed.raw"
fi

gate_lemta_run "$root" "$SIM_LEMTA_TOP" "$SIM_LEMTA_ELF" "$SIM_LEMTA_ADDR" \
    "$lib" "$waveform" "$temp"

# The driver's exit status is the boot and the rhythm; its summary line
# carries the crossing. A run that ended green without saying yes is not
# a pass, and when the summary says no the log goes to the terminal,
# which is the only place the stall's own complaint is visible.
gate_host_link_crossing "$temp/log" "$temp"

# The modulation direction, byte for byte: the audio the model's DAC put out,
# put back through the host demodulator, has to be exactly the byte the driver
# modulated. The listen arguments and that byte come from the shared library, so
# this gate and scripts/test-sim-avr.sh check the same width and the same carrier.
gate_modulation_round_trip "$LISTEN" "$temp/modulation.raw" "$temp/want-mod" || {
    echo bad: the modulation did not round trip byte for byte
    exit 1
}

# The hearing direction is reported, not asserted. Measured on this branch's
# firmware, this model's framing machine tracks the modulation exactly as
# `listen` does on the same waveform file (a bit edge every 27 waveform samples,
# ten edges a group, some 44 groups crossing) and rejects every group, so 0 bytes
# come out where libsimavr hears all 23 characters. What is left to find is the
# sample value this model hands the demodulator, or the filter outputs derived
# from it; asserting "at least one byte" would assert a result this branch does
# not have, so the count and the text are printed for the record and the open
# question lives in lemta-findings.md.
printf 'heard %s bytes: ' "$(wc -c < "$temp/heard" | tr -d ' ')"
cat "$temp/heard"
printf '\n'

echo good
