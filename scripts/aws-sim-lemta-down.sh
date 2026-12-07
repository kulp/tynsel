#!/usr/bin/env bash
#
# Terminate the instance scripts/aws-sim-lemta-up.sh launched:
#
#   LEMTA_INSTANCE=i-... ./scripts/aws-sim-lemta-down.sh
#
# The safety rail is the tag: only an instance carrying the harness's
# lemta=1 tag is eligible, so a typo in LEMTA_INSTANCE cannot terminate an
# unrelated machine. An instance that is already gone is a success rather
# than an error, because teardown gets called after runs that may already
# have ended one.
#
# The Makefile's test-slow-aws calls this after a gate run on an instance it
# launched, unless LEMTA_TEARDOWN=0 keeps the instance for reuse; the up
# script calls it too when its own bring-up fails after a launch. An instance
# the caller named through LEMTA_INSTANCE without launching it is never
# terminated by anything in this tree.
set -euo pipefail

: "${LEMTA_INSTANCE:?set LEMTA_INSTANCE to the instance id to terminate}"

state=$(aws ec2 describe-instances --instance-ids "$LEMTA_INSTANCE" \
  --query 'Reservations[0].Instances[0].State.Name' --output text 2>/dev/null || true)
if [ -z "$state" ] || [ "$state" = "None" ]; then
  echo "instance $LEMTA_INSTANCE is not present; nothing to terminate"
  exit 0
fi
tag=$(aws ec2 describe-instances --instance-ids "$LEMTA_INSTANCE" \
  --query 'Reservations[0].Instances[0].Tags[?Key==`lemta`]|[0].Value' --output text 2>/dev/null || true)
if [ "$tag" != "1" ]; then
  echo "bad: $LEMTA_INSTANCE (state $state) is not tagged lemta=1; refusing to terminate an instance this tree did not launch" >&2
  exit 1
fi
aws ec2 terminate-instances --instance-ids "$LEMTA_INSTANCE" \
  --query 'TerminatingInstances[].CurrentState.Name' --output text
echo "terminated $LEMTA_INSTANCE (was $state)" >&2