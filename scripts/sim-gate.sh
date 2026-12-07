#!/bin/bash
# Shared parts of the three simulator gates (scripts/test-sim.sh's plain-simulator
# pair, scripts/test-sim-avr.sh's libsimavr pair, and scripts/test-sim-lemta.sh, the
# gate that runs the firmware under the pack's own model). Source it, do not run it:
# the caller owns the temp directory, the skip wording, and which assertions it
# makes. Both simulator gates assert both audio directions byte for byte; the
# plain-simulator pair checks what it can without a real modem.
#
# Everything in here used to be pasted into each script separately, which is
# how gates that are meant to answer about the same audio came to disagree
# about it: one gate asserted that the hearing direction produced the gate
# text while the model gate printed how close it got without asserting it,
# and a waveform cut too short to contain a character
# reads as a demodulator that cannot demodulate at all (see lemta-findings.md).
# Keeping the waveform, the container run, the modulation round trip and the
# host link crossing in one place is what stops that drift.

# What the host demodulator has to be told to read back a modulation the part's
# own DAC put out: channel 0 is the carrier the modem injects, the 8 bit width is
# the DAC's, and these are the tuning values the framing tests use. One name, so
# the gates cannot quietly check different widths.
MOD_LISTEN_ARGS=(-b 8 -C 0 -W 7 -T 10 -H 10 -O 12)

# The text every gate demodulates, and the one byte every gate modulates. A
# channel-1 waveform is what the firmware's demodulator listens for.
# Overridable for a diagnostic: a model run costs about a third of a second per
# waveform sample, so a two-character waveform is a tenth of the gate's cost
# while still containing whole framed characters. Every gate's own verdict is
# about the default text, so that is what they answer about by default.
GATE_TEXT=${GATE_TEXT:-'hello from the terminal'}
GATE_MOD_BYTE='A'

gate_skip_missing() {
    # Prints what is missing and exits green, which is how an optional half of
    # the build stays out of the way of a host that cannot build it. The caller's
    # own name for the thing is the second argument, because the message has to
    # say what a reader would have to install.
    local description=$1
    shift
    local path
    for path in "$@"; do
        [[ -e "$path" ]] || { echo "skip: $description (missing $path)"; exit 0; }
    done
}

gate_waveform() {
    # gen's channel-1 waveform for the gate text, at the width the ELF's decoder
    # reads. Every gate feeds this file to its driver, so every gate answers
    # about the same audio. A cut that stops inside the carrier lead-in gen emits
    # carries no character at all, which is what made a short cut read as a model
    # that cannot demodulate; gate_waveform_trim below is the way to cut it short
    # and keep the characters.
    local gen=$1 out=$2
    printf '%s' "$GATE_TEXT" | "$gen" -C 1 > "$out"
}

# What the host demodulator has to be told to read back the waveform's own
# channel: 16 bit wide, channel 1, the tuning values the framing tests use. The
# modulation round trip above reads channel 0 at 8 bit, which is the DAC's shape,
# so the two arrays are not interchangeable.
DEMOD_LISTEN_ARGS=(-b 16 -C 1 -W 7 -T 10 -H 10 -O 12)

# gen's framing geometry, measured on this tree rather than assumed: 300 bits of
# constant carrier before the first character (8100 samples at 27 samples a bit),
# then 11 bit-times a character (297 samples: one start, seven data, one parity,
# two stop), then carrier again to the end. The demodulator needs one modulation
# period to lock, not 300 bits, so the carrier runs can be shortened as long as
# the cut lands on a bit boundary. GATE_TRIM_BITS says how many bits survive on
# each side; leaving it unset keeps the whole waveform.
GATE_LEAD_IN_SAMPLES=8100
GATE_SAMPLES_PER_BIT=27
GATE_SAMPLES_PER_CHAR=$(( 11 * GATE_SAMPLES_PER_BIT ))
: "${GATE_TRIM_BITS=}"

gate_waveform_trim() {
    # Cut the waveform to the characters plus GATE_TRIM_BITS of carrier either
    # side, then prove the cut kept them: the host demodulator has to answer the
    # gate text for the trimmed file exactly as it does for the whole one, which
    # costs about a second. Worth the trouble because a model run costs 0.31
    # seconds a waveform sample: 22546 samples is 1h55m, the 23-character
    # waveform trimmed to 20 bits of carrier either side is 7911 samples and 41m.
    # A trim that loses a character is caught here, not after an hour of emulation.
    local gen=$1 listen=$2 waveform=$3 trimmed=$4 temp=$5
    local keep skip take
    keep=$(( GATE_TRIM_BITS * GATE_SAMPLES_PER_BIT ))
    skip=$(( GATE_LEAD_IN_SAMPLES - keep ))
    take=$(( keep + ${#GATE_TEXT} * GATE_SAMPLES_PER_CHAR + keep ))

    dd if="$waveform" of="$trimmed" bs=2 skip="$skip" count="$take" 2> /dev/null

    printf '%s' "$GATE_TEXT" | "$listen" "${DEMOD_LISTEN_ARGS[@]}" < "$trimmed" > "$temp/guard-trimmed"
    printf '%s' "$GATE_TEXT" | "$listen" "${DEMOD_LISTEN_ARGS[@]}" < "$waveform" > "$temp/guard-full"
    cmp -s "$temp/guard-trimmed" "$temp/guard-full" || {
        echo "bad: the trimmed waveform decodes differently from the whole one"
        printf 'wanted %s, whole %s, trimmed %s\n' \
            "$GATE_TEXT" "$(cat "$temp/guard-full")" "$(cat "$temp/guard-trimmed")" >&2
        exit 1
    }
    printf 'trimmed waveform %s samples of %s, decodes the same\n' \
        "$take" "$(( $(wc -c < "$waveform") / 2 ))"
}

gate_modulation_round_trip() {
    # The modulation direction, byte for byte: the audio the model's DAC put out
    # goes back through the host demodulator, which has to return exactly the byte
    # the driver modulated. Only one byte is asserted, the way scripts/test-sim-
    # avr.sh asserts it, because longer host text loses its leading characters
    # there too.
    local listen=$1 captured=$2 want_file=$3
    printf '%s' "$GATE_MOD_BYTE" > "$want_file"
    "$listen" "${MOD_LISTEN_ARGS[@]}" < "$captured" |
        cmp -s - "$want_file"
}

gate_lemta_run() {
    # Run the firmware ELF under the pack's own model of this part. The library
    # is x86-64 Linux code by the pinned checkout's own docker/Dockerfile, so on
    # that platform it runs natively and anywhere else it runs through a
    # container. The container gets a single writable scratch mount holding the
    # library, the source it compiles the driver from, and the ELF with its
    # address file, because a Docker Desktop host will not mount the checkout's
    # own tree at all. Writes heard, log and modulation.raw under the mount.
    local root=$1 driver=$2 elf=$3 addr=$4 lib=$5 waveform=$6 mount=$7
    # The container's command is one quoted string, so the two things the host
    # decides go into it as far as the container's shell can see them: the byte
    # to modulate, through the environment, and the decoder trace, as a literal
    # prefix that is either "TYNSELMOD=1 " or nothing. Without that prefix there
    # is no way to see the model's demodulator think on a host that is not x86-64
    # Linux, and that thinking is what the byte-exact gap has to be measured in.
    local mod_prefix=
    [[ -z "${TYNSELMOD:-}" ]] || mod_prefix='TYNSELMOD=1 '
    [[ -z "${TYNSELCOEFF:-}" ]] || mod_prefix="${mod_prefix}TYNSELCOEFF=${TYNSELCOEFF} "
    [[ -z "${TYNSELSTATE:-}" ]] || mod_prefix="${mod_prefix}TYNSELSTATE=${TYNSELSTATE} "

    # The library's own platform: GNU uname prints the kernel name before the
    # machine, so the two fields are tested apart rather than compared against
    # a guessed `uname -sm` layout, which never matched and left even an x86-64
    # Linux host reaching for a container.
    if [[ "$(uname -s)" == Linux && "$(uname -m)" == x86_64 ]]; then
        "$driver" -F "$waveform" \
            -m "$GATE_MOD_BYTE" -o "$mount/modulation.raw" \
            -S "$addr" -L "$lib" "$elf" \
            > "$mount/heard" 2> "$mount/log"
        return
    fi

    command -v docker >/dev/null || { echo skip: no docker; exit 0; }
    # A bind mount only carries what the daemon's VM shares, and what it shares
    # it may share read-only. Measured on one host: Docker Desktop shares the
    # home directory and the host's TMPDIR read-write, while a lima rootful
    # profile shares only the home directory, as `9p (ro)`. The caller's temp
    # directory is under TMPDIR, so under lima the container starts with an empty
    # /work and the driver's compile fails on a file the host copied seconds
    # earlier; mounting the home directory instead then fails at the link step
    # because the mount cannot be written at all. So the inputs are staged under
    # a shared root (`GATE_SCRATCH_ROOT`, ~/.cache by default) and mounted
    # read-only, every artifact goes to the container's own /tmp, and the three
    # output files are copied out with `docker cp` whatever the run's status was,
    # which is the one arrangement both daemons accept.
    local scratch_root="${GATE_SCRATCH_ROOT:-$HOME/.cache}"
    local work cid rc=0 f
    mkdir -p "$scratch_root"
    work=$(mktemp -d "$scratch_root/tynsel-lemta.XXXXXX") || {
        echo "skip: cannot make a scratch under $scratch_root"
        exit 0
    }
    cp "$lib" "$work/libattinyxb.so"
    cp -r "$root/src" "$work/src"
    cp "$elf" "$addr" "$work"/
    cp "$waveform" "$work/waveform.raw"
    cid=$(docker create --platform linux/amd64 -e GATE_MOD_BYTE="$GATE_MOD_BYTE" \
        -v "$work":/in:ro gcc:12 sh -c "
            gcc -std=c11 -Wall -Wextra -Werror -I/in/src/sim-lemta -I/in/src/sim-avr -o /tmp/sim-lemta-top /in/src/sim-lemta/sim-lemta-top.c -ldl &&
            ${mod_prefix}/tmp/sim-lemta-top -F /in/waveform.raw -m \"\$GATE_MOD_BYTE\" -o /tmp/modulation.raw -S /in/sim-lemta.addr -L /in/libattinyxb.so /in/sim-lemta.elf > /tmp/heard 2> /tmp/log
        ") || {
        echo "skip: docker could not create the model's container"
        exit 0
    }
    # Created rather than run, so the artifacts can be fished out of the container
    # after it exits even when the driver itself failed: the crossing check prints
    # that log, and a run that died early still has one worth printing. The
    # container's stdout is the bytes the firmware heard, which the copy below
    # carries better, so it is discarded.
    docker start -a "$cid" > /dev/null || rc=$?
    for f in heard log modulation.raw; do
        docker cp "$cid:/tmp/$f" "$mount/$f" 2> /dev/null || true
    done
    docker rm "$cid" > /dev/null
    rm -rf "$work"
    return "$rc"
}

gate_host_link_crossing() {
    # The crossing the lemta gates require: the firmware, not the driver, has to
    # have read the RAM host link the way it would on the part. The driver says
    # so in its summary line, and when that line says no the log is the only
    # place the stall's own complaint is visible, so it goes to the terminal.
    local log=$1 temp=$2
    grep -q 'host link read by the firmware: yes' "$log" || {
        cat "$log" >&2
        echo "bad: $temp"
        exit 1
    }
}
