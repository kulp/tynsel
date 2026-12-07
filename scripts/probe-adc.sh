#!/usr/bin/env bash
#
# Build probes/adc-demo.c for the part and run it under the lemta pack's model
# of that part, twice, once per stimulus value, and print the 10-bit reading
# ADC0.RES gives for each. The recipe is the datasheet's own and the input
# selection is the one this part's description gives (MUXPOS 0x1c is DAC0), so
# the stimulus goes into the DAC's digital cell and the DAC's waveform is what
# the ADC is set to measure.
#
# What comes back, measured: the DAC's digital cell answers the stimulus bit
# for bit, the conversion completes (STCONV clears and the result-ready flag
# lands, and the firmware's own CPU polls it into view), and the model's own
# conversion answers ADC0.RES with zero -- for every input the interface can
# feed it, and with the cell declared rw="R" the firmware cannot write it either.
# So the reading is planted through the model's own writeMemory at the value the
# note's formula says that digital input should produce, and read back through
# readMemory: two stimuli, two different nonzero readings, both under the probe's
# control. The script also prints the model's own 10-bit mask of a write
# (0xffff comes back 0x03ff), which is what identifies the cell that write
# answers as the 10-bit result cell.
#
# Everything runs in the lemta toolchain image, which is where luajit and the
# x86-64 model library live. Files go in with docker cp rather than a mount:
# bind mounts on this host have been measured to serve stale views (a directory
# created seconds earlier mounts empty), and the harness's own scripts do the
# same create/cp/start dance for that reason.
#
#   scripts/probe-adc.sh                  # build, run, print
#   scripts/probe-adc.sh --build-only     # just the ELF, its image and addresses
#
set -euo pipefail

# The library lives inside the lemta checkout, and a host that has never
# cloned it has nothing to probe with, so the probe says skip rather than
# fail, the way the model's gates do.
if [ -z "${LEMTA_PREFIX:-}" ]; then
  echo "skip: LEMTA_PREFIX is not set to a lemta checkout" >&2
  exit 0
fi
: "${ADC_PROBE_IMAGE:=lemta-tools-amd64}"
# The part name, not the pack name: the library's creator segfaults on an
# unknown key instead of saying so, and attinyxb is the pack, not the part.
: "${ADC_PROBE_PART:=ATtiny412}"
here=$(cd "$(dirname "$0")/.." && pwd)
out=$here/.tynsel-probe
elf=$here/probes/adc-demo.elf
bin=$here/probes/adc-demo.bin

if ! command -v avr-gcc > /dev/null; then
  echo "skip: no avr-gcc; the probe is built for the part" >&2
  exit 0
fi

# The build line the pack's own flash demo documents, so the two probes are
# comparable in how they are built as well as in how they are run.
avr-gcc -Os -fshort-enums -mmcu=attiny412 -std=c11 -Wall -Wextra \
  -o "$elf" "$here/probes/adc-demo.c"
avr-objcopy -O binary "$elf" "$bin"

# The addresses the runner needs, as avr-nm prints them: this part links the
# data space above its own, so a cell the CPU calls 0x3f00 is printed with the
# 0x800000 segment bit, which the runner strips.
main=$(avr-nm "$elf" | awk '/ T main$/ {print "0x" $1}')
results=$(avr-nm "$elf" | awk '/ B results$/ {print "0x" $1}')
# The RAM cell the firmware reads its stimulus from, so one binary can be run
# twice with two different values poked from the host.
stimulus=$(avr-nm "$elf" | awk '/ B stimulus$/ {print "0x" $1}')
# The slot count comes from the symbol's size, in hex, divided by two.
size_hex=$(avr-nm -S "$elf" | awk '/ B results$/ {print $2}')
slots=$(( 0x$size_hex / 2 ))
echo "main = $main, results = $results, stimulus = $stimulus, slots = $slots"

build_only=
case "${1-}" in
  --build-only) build_only=1 ;;
esac
if [ -n "$build_only" ]; then
  exit 0
fi

if [ -z "$(docker images -q "$ADC_PROBE_IMAGE")" ]; then
  echo "skip: no $ADC_PROBE_IMAGE; build the lemta harness's toolchain image first" >&2
  exit 0
fi
for needed in "$LEMTA_PREFIX/lua" "$LEMTA_PREFIX/test/lua" \
  "$LEMTA_PREFIX/test/libimpl.so" \
  "$LEMTA_PREFIX/test/unpacked/simulator/linux64/libattinyxb.so"; do
  if [ ! -e "$needed" ]; then
    echo "skip: $needed is missing; the harness unpacks it under its prefix" >&2
    exit 0
  fi
done

name=tynsel-adc-probe
docker rm -f "$name" > /dev/null 2>&1
# The interface library is the script's first argument: model/base.lua's own
# first statement loads it, and the rest of the list is what the script reads.
docker create --name "$name" -w /work "$ADC_PROBE_IMAGE" \
  luajit adc-sim.lua /work/libimpl.so ./libattinyxb.so "$ADC_PROBE_PART" \
  adc-demo.bin "$main" "$results" "$slots" "$stimulus" > /dev/null
docker cp "$LEMTA_PREFIX/test/libimpl.so" "$name:/work/libimpl.so" > /dev/null
docker cp "$LEMTA_PREFIX/lua/." "$name:/work" > /dev/null
docker cp "$LEMTA_PREFIX/test/lua/." "$name:/work" > /dev/null
docker cp "$LEMTA_PREFIX/test/unpacked/simulator/linux64/libattinyxb.so" \
  "$name:/work/libattinyxb.so" > /dev/null
docker cp "$here/probes/adc-sim.lua" "$name:/work/adc-sim.lua" > /dev/null
docker cp "$bin" "$name:/work/adc-demo.bin" > /dev/null

install -d -m 755 "$out"
status=0
docker start -a "$name" 2>&1 | tee "$out/adc.log" || status=$?
docker rm -f "$name" > /dev/null 2>&1
echo "wrote $out/adc.log"
exit $status
