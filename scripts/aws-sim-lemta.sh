#!/usr/bin/env bash
set -euo pipefail

# Run the lemta model gate on x86-64 without an emulator.
#
# The pack's simulator library is GNU/Linux x86-64 code, so on this workstation
# the gate can only run it under emulation, at roughly a third of a second of
# emulated CPU per waveform sample (see scripts/bench-sim-lemta.sh). An EC2
# instance from the lemta harness's own pool runs the same gate natively: this
# script ships the few files the gate needs, compiles its host side there,
# runs it, and copies the results back under .tynsel-aws. Nothing is provisioned
# here; LEMTA_INSTANCE names an instance that is already running, and the tool
# chain image and the unpacked simulator library on it are the lemta harness's
# own, reused as they sit.
#
# The gate runs inside the lemta toolchain image rather than bare on the
# instance, measured rather than assumed: that instance (Amazon Linux 2023)
# has no gcc on its PATH at all, because the lemta suite builds inside that
# image too. On a native x86-64 host the container costs no translation, which
# is what makes the local container's two problems -- QEMU, and a repository
# shared over a read-only 9p mount -- irrelevant here: inside the image `uname
# -sm` is `x86_64 Linux`, so scripts/test-sim-lemta.sh takes its native branch
# and the driver dlopens the library directly, and the bind mount is writable,
# which is where the gate's temp directory goes.
#
# Knobs and defaults match aws/common.sh in the lemta checkout (the key pair,
# the security group, the public-address transport, the image name, the instance
# paths), so a setup that works there works here.

# The instance is named by the caller, and a host that has never launched one
# has nothing to run the gate on, so the wrapper says skip rather than fail,
# the way the model's gates and the probe do.
if [ -z "${LEMTA_INSTANCE:-}" ]; then
  echo "skip: LEMTA_INSTANCE is not set to a running EC2 instance id" >&2
  exit 0
fi
: "${LEMTA_KEY_NAME:=lemta-aws}"
: "${LEMTA_KEY_FILE:=$HOME/.ssh/$LEMTA_KEY_NAME}"
: "${LEMTA_KNOWN_HOSTS:=${LEMTA_KEY_FILE}_known_hosts}"
: "${LEMTA_SSH_USER:=ec2-user}"
: "${LEMTA_SSH:=ssh -i $LEMTA_KEY_FILE -o BatchMode=yes -o StrictHostKeyChecking=accept-new -o UserKnownHostsFile=$LEMTA_KNOWN_HOSTS}"
# Which image runs the gate is measured, not stylistic. Built and run inside
# the lemta harness's own toolchain image, the driver reports "the core refused
# initialization", or gets two events and parks at zero CPU. Built and run
# inside gcc:12, the same library and the same ELF reach "locked 1" and a
# crossing RAM read. A gcc image has no avr-gcc, so the ELF and its address
# file come from the pushed tree, built by the local AVR toolchain.
: "${TYNSEL_IMAGE:=gcc:12}"
# The instance keeps the lemta harness's pinned packs and its unpacked simulator
# library, which is where this gate's library comes from.
: "${TYNSEL_PACK_ROOT:=/var/tmp/lemta}"
: "${TYNSEL_UNPACKED:=$TYNSEL_PACK_ROOT/unpacked}"
# This repository's own work tree on the instance, so a push here never disturbs
# the lemta suite's. Results land outside the working tree: object files built
# for Linux next to the sources would make this host's make believe it had
# nothing to do.
: "${TYNSEL_WORK:=/var/tmp/tynsel/work}"
: "${TYNSEL_OUT:=$PWD/.tynsel-aws}"
# The gate looks for the library under "$LEMTA_PREFIX/test/unpacked". The
# instance keeps the unpacked tree flat, so inside the container it is mounted
# and a two-level path of the gate's own shape is symlinked onto it, which
# keeps the gate's path convention instead of teaching it a second one.
: "${TYNSEL_PREFIX:=/lemta}"
# The gate's own knobs, shipped as a file rather than as quoting on a command
# line that is already quoted twice, because GATE_TEXT is a sentence. A value
# holding a single quote would need hand-editing here; none of them do.
# GATE_TRIM_BITS has a measured floor: 4 keeps 108 samples of the carrier lead-in,
# which the equivalence guard accepts, while 1 keeps 27 and the guard rejects the
# trim because the trimmed waveform decodes to nothing at all. The model spends
# about five seconds per waveform sample on the instance, so the text's length
# is the run's wall time.
: "${TYNSEL_ENV:=gate.env}"
# A hung model run on a shared, billed instance should stop by itself, which
# is what this bound is for; unset runs to the gate's own end.
: "${TYNSEL_TIMEOUT:=}"

if [ -z "${LEMTA_TARGET+set}" ]; then
  LEMTA_TARGET=$LEMTA_SSH_USER@$(aws ec2 describe-instances \
    --instance-ids "$LEMTA_INSTANCE" \
    --query 'Reservations[0].Instances[0].PublicIpAddress' --output text)
  [ -n "$LEMTA_TARGET" ] || {
    echo "bad: instance $LEMTA_INSTANCE has no public address to ssh to" >&2
    exit 1
  }
fi

# The command prefix and the host part are unquoted on purpose: the first names
# a command, the second is the host part of the ssh command line, which the
# lemta harness leaves empty when its transport needs no host at all.
# shellcheck disable=SC2086
remote() { $LEMTA_SSH $LEMTA_TARGET "$*"; }

# The knobs that say what a run is: the trim that shortens the waveform, the
# text it carries, the scratch root the container copy dance stages under, and
# the demodulator's trace flags. Everything the gate reads from the environment
# rides through here, so a short exploratory run and the full gate share one
# path, and what ran is on disk next to the results it produced.
write_gate_env() {
  local var
  : > "$TYNSEL_ENV"
  for var in GATE_TRIM_BITS GATE_TEXT GATE_SCRATCH_ROOT TYNSELMOD TYNSELSTATE TYNSELCOEFF TYNSEL_HANDSHAKE; do
    if [ -n "${!var:-}" ]; then
      printf '%s=%s\n' "$var" "'${!var}'" >> "$TYNSEL_ENV"
    fi
  done
}

# The upload follows the lemta harness's rule -- git's own view of the tree,
# with build products left behind -- plus exactly the products this gate needs
# and cannot build there: the firmware image and the address it publishes for
# the host link, both built here by avr-gcc and platform independent, and the
# generated coefficient and sine headers, whose generators want Octave or a
# host compile. scratch/ is left out: it holds a copy of the simulator library,
# 1.2 MiB of nothing the instance does not already have.
push() {
  local root
  root=$(git rev-parse --show-toplevel)

  for needed in build/sim/sim-lemta.elf build/sim/sim-lemta.addr; do
    [ -f "$needed" ] || {
      echo "bad: $needed is missing; build it with 'make build/sim/sim-lemta.elf' first" >&2
      exit 1
    }
  done

  {
    git ls-files -z --cached --exclude-standard -- . ":(exclude)scratch"
    git ls-files -z --others --exclude-standard -- . ":(exclude)scratch"
    printf 'build/sim/sim-lemta.elf\0build/sim/sim-lemta.addr\0%s\0' "$TYNSEL_ENV"
    for generated in coeffs_*.h sinetable_*.h; do
      [ -f "$generated" ] && printf '%s\0' "$generated"
    done
  } | tar -C "$root" --null -T - -cf - |
    remote "sudo install -d -m 755 $TYNSEL_WORK.new &&
           sudo tar --warning=no-unknown-keyword -C $TYNSEL_WORK.new --no-same-owner -xmf -"
  remote "sudo rm -rf $TYNSEL_WORK && sudo mv $TYNSEL_WORK.new $TYNSEL_WORK"
}

# The image is pulled when the instance does not have it, which is what a
# public name like gcc:12 needs; the lemta harness's own toolchain image is
# built from a Dockerfile rather than published, so passing that name here
# says so and stops rather than pretending. The pull is cached for the
# instance's lifetime, so only the first run pays it.
ensure_image() {
  local have
  have=$(remote "sudo docker images -q $TYNSEL_IMAGE" | tr -dc '[:print:]')
  if [ -n "$have" ]; then
    return
  fi
  echo "pulling $TYNSEL_IMAGE on the instance" >&2
  remote "sudo docker pull $TYNSEL_IMAGE" || {
    echo "skip: $TYNSEL_IMAGE is neither on the instance nor pullable; build it there first" >&2
    return 1
  }
}

# Only the gate's host side is compiled there (gen, listen, and the driver that
# dlopens the library); the firmware image travelled unchanged. TRAP=: and
# TMPDIR are set by this script rather than taken from the caller: they are what
# keeps the gate's temp directory, which holds the log this whole exercise exists
# to read, and puts it on the writable mount instead of the host's temp directory
# that the cleanup would have taken with it. The gate's exit status is the
# result, so it is the last thing the container reports.
run_gate() {
  # The assignments land on `timeout`, which passes its environment down, so a
  # bounded run still gets the writable temp directory the log needs.
  local gate_timeout=
  [ -z "$TYNSEL_TIMEOUT" ] || gate_timeout="timeout $TYNSEL_TIMEOUT "

  remote "sudo docker run --rm --workdir /src \
      --volume $TYNSEL_WORK:/src \
      --volume $TYNSEL_UNPACKED:/unpacked:ro \
      $TYNSEL_IMAGE bash -euo pipefail -c '
          if command -v avr-gcc > /dev/null; then
              make -s build/sim/sim-lemta.elf build/sim/sim-lemta.addr;
          fi &&
          make -s build/sim/sim-lemta-top build/host/gen build/host/listen &&
          mkdir -p $TYNSEL_PREFIX/test &&
          ln -sfn /unpacked $TYNSEL_PREFIX/test/unpacked &&
          rm -rf /src/.tmp && mkdir -p /src/.tmp &&
          status=0;
          set -a; . /src/$TYNSEL_ENV; set +a;
          TRAP=: TMPDIR=/src/.tmp LEMTA_PREFIX=$TYNSEL_PREFIX $gate_timeout./scripts/test-sim-lemta.sh || status=\$?;
          for d in /src/.tmp/tmp.*; do
              [ -d \"\$d\" ] && mv \"\$d\" /src/.tmp/results
          done;
          exit \$status'"
}

# The gate's temp directory was moved to /src/.tmp/results on the writable
# mount by the run above, which is where this copies it out: log, heard,
# modulation.raw and the trim guard's own files, under a tmp.XXXXXX directory.
# The gate prints its own verdict, so nothing here interprets it.
pull_results() {
  install -d -m 755 "$TYNSEL_OUT"
  remote "sudo tar -C $TYNSEL_WORK/.tmp/results -cf - ." | tar -C "$TYNSEL_OUT" -xmf -
}

install -d -m 755 "$TYNSEL_OUT"
write_gate_env
push
ensure_image

rc=0
run_gate | tee "$TYNSEL_OUT/run.log" || rc=$?
pull_results || echo "note: the run left no results under $TYNSEL_WORK/.tmp" >&2

# A gate that skipped ran no model at all: the library, the image or the prefix
# is not where the harness's instance keeps them, and that is the plumbing this
# script exists to get right, so a skip is reported as a failure rather than
# passing for a green run.
if [ "$rc" -eq 0 ] && grep -q '^skip:' "$TYNSEL_OUT/run.log"; then
  grep '^skip:' "$TYNSEL_OUT/run.log" >&2
  rc=1
fi
exit "$rc"
