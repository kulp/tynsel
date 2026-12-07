#!/usr/bin/env bash
#
# Launch one x86-64 instance for scripts/aws-sim-lemta.sh to run the model
# gate on, warm it with docker and the model library, and print the one line
# the gate needs:
#
#   eval $(./scripts/aws-sim-lemta-up.sh)   # prints export LEMTA_INSTANCE=i-...
#
# Everything else goes to standard error, so the eval works. An instance you
# already have is reused by exporting LEMTA_INSTANCE and skipping this
# script; the Makefile's test-slow-aws target wires the two together through
# CREATE_LEMTA_INSTANCE=1. The shape mirrors the lemta harness's own
# aws/provision.sh -- the same security-group name, key pair, AMI resolver,
# IMDSv2 pinning and tag -- minus the toolchain image and the pack download
# the lemta suite itself needs and this gate does not: the gate needs docker,
# a gcc:12 image it pulls on first use, and the model library at
# /var/tmp/lemta/unpacked/simulator/linux64/libattinyxb.so, which this script
# stages from a local copy and checksums after the transfer.
#
# Credentials and region come from the ambient AWS environment, the way
# scripts/aws-sim-lemta.sh takes them. Overrides: LEMTA_SUBNET, LEMTA_VPC,
# LEMTA_INSTANCE_TYPE (default m6i.large, the type the measured runs of
# 2026-12-06 used), LEMTA_INSTANCE_TYPES (a fallback list, tried in order,
# the harness's own shape), LEMTA_LAUNCH_MODE (ondemand or spot; spot asks
# for spot instances that terminate on interruption),
# LEMTA_SPOT_MAX_PRICE (an optional ceiling; omitting it caps at the on-demand
# price, so only capacity ever interrupts a spot instance), LEMTA_SG_NAME,
# LEMTA_KEY_NAME, LEMTA_KEY_FILE, LEMTA_LIB, LEMTA_AMI_ID, LEMTA_WORK,
# LEMTA_TIMEOUT.
#
# Teardown: an instance this script launched is terminated automatically if
# the bring-up fails afterwards, unless LEMTA_TEARDOWN=0 keeps it; a
# successful launch hands the instance to the caller, and
# scripts/aws-sim-lemta-down.sh -- or the Makefile's test-slow-aws target,
# by default -- ends it when the run is done.
set -euo pipefail

: "${LEMTA_INSTANCE_TYPE:=m6i.large}"
: "${LEMTA_INSTANCE_TYPES:=}"
: "${LEMTA_LAUNCH_MODE:=ondemand}"
: "${LEMTA_SPOT_MAX_PRICE:=}"
: "${LEMTA_TEARDOWN:=1}"
: "${LEMTA_SG_NAME:=lemta-ssh}"
: "${LEMTA_KEY_NAME:=lemta-aws}"
: "${LEMTA_KEY_FILE:=$HOME/.ssh/$LEMTA_KEY_NAME}"
: "${LEMTA_SSH_USER:=ec2-user}"
: "${LEMTA_LIB:=$HOME/.cache/libattinyxb.so}"
: "${LEMTA_SUBNET:=}"
: "${LEMTA_VPC:=}"
: "${LEMTA_AMI_ID:=}"
: "${LEMTA_WORK:=/var/tmp/lemta}"
: "${LEMTA_TIMEOUT:=240}"

case "$LEMTA_LAUNCH_MODE" in
  ondemand|spot) ;;
  *) echo "bad: LEMTA_LAUNCH_MODE is '$LEMTA_LAUNCH_MODE'; it is ondemand or spot" >&2; exit 1 ;;
esac

here_dir=$(cd "$(dirname "$0")" && pwd)
err=$(mktemp)
launched=

# One exit path for every failure after a launch: the temp file goes, and an
# instance this script launched does not keep billing on a bring-up that
# died, unless LEMTA_TEARDOWN=0 says the caller wants to see it.
finish() {
  local rc=$?
  trap - EXIT
  rm -f "$err"
  if [ -n "$launched" ] && [ "$rc" -ne 0 ] && [ "$LEMTA_TEARDOWN" != "0" ]; then
    echo "bring-up failed after launch; terminating $launched (LEMTA_TEARDOWN=0 keeps it)" >&2
    LEMTA_INSTANCE="$launched" "$here_dir/aws-sim-lemta-down.sh" >&2 || true
  fi
}
trap finish EXIT

# The AMI: the harness's SSM parameter names the newest x86-64 Amazon Linux
# 2023 image, and some aws-cli builds have no AMI resolver of their own.
if [ -z "$LEMTA_AMI_ID" ]; then
  LEMTA_AMI_ID=$(aws ssm get-parameter \
    --name /aws/service/ami-amazon-linux-latest/al2023-ami-kernel-default-x86_64 \
    --query 'Parameter.Value' --output text)
fi

# The security group first: a group this account already carries says which
# VPC the arrangement lives in, and reusing it beats building a parallel one
# in whichever VPC the subnet walk happens to reach first.
sg_id=
sg_line=$(aws ec2 describe-security-groups \
  --filters "Name=group-name,Values=$LEMTA_SG_NAME" \
  --query 'SecurityGroups[0].[GroupId,VpcId]' --output text 2>/dev/null || true)
if [ -n "$sg_line" ] && [ "$sg_line" != "None" ]; then
  sg_id=$(printf '%s' "$sg_line" | awk '{print $1}')
  LEMTA_VPC=$(printf '%s' "$sg_line" | awk '{print $2}')
fi

# The subnet: one in the group's VPC when there is one, preferring a subnet
# that assigns public addresses on launch. Per-instance association works
# whether or not the subnet does, so any subnet in an internet-routed VPC is
# an acceptable fallback, and the launch asks for the association explicitly.
if [ -z "$LEMTA_SUBNET" ]; then
  vpcs=${LEMTA_VPC:-$(aws ec2 describe-internet-gateways \
    --query 'InternetGateways[].Attachments[].VpcId' --output text)}
  for pref in true false; do
    for v in $vpcs; do
      s=$(aws ec2 describe-subnets --filters "Name=vpc-id,Values=$v" \
        "Name=map-public-ip-on-launch,Values=$pref" \
        --query 'Subnets[0].SubnetId' --output text 2>/dev/null || true)
      if [ -n "$s" ] && [ "$s" != "None" ]; then
        LEMTA_SUBNET=$s
        LEMTA_VPC=$v
        break
      fi
    done
    [ -n "$LEMTA_SUBNET" ] && break
  done
fi
if [ -z "$LEMTA_SUBNET" ]; then
  echo "no subnet found in any VPC with an internet gateway; set LEMTA_SUBNET" >&2
  exit 1
fi
if [ -z "$LEMTA_VPC" ]; then
  LEMTA_VPC=$(aws ec2 describe-subnets --subnet-ids "$LEMTA_SUBNET" \
    --query 'Subnets[0].VpcId' --output text)
fi

# A group to repair or create, then the rules re-authorized on every launch,
# the way the harness does it: ssh in from this workstation's address only,
# and out to the two web ports plus the two DNS ports the instance needs for
# dnf and for the image pull, while the default open egress of a created
# group is revoked so the box is not an open outbound proxy.
if [ -z "$sg_id" ]; then
  sg_id=$(aws ec2 create-security-group --group-name "$LEMTA_SG_NAME" \
    --description 'lemta ssh' --vpc-id "$LEMTA_VPC" --query 'GroupId' --output text)
  aws ec2 revoke-security-group-egress --group-id "$sg_id" \
    --ip-permissions '[{"IpProtocol": "-1", "IpRanges": [{"CidrIp": "0.0.0.0/0"}]}]' \
    >/dev/null 2>&1 || true
fi
me=$(curl -s https://checkip.amazonaws.com)
if [ -z "$me" ]; then
  echo "cannot determine this workstation's address for the ssh rule" >&2
  exit 1
fi
for spec in "ingress tcp 22 $me/32" "egress udp 53 0.0.0.0/0" "egress tcp 53 0.0.0.0/0" \
            "egress tcp 80 0.0.0.0/0" "egress tcp 443 0.0.0.0/0"; do
  set -- $spec
  out=$(aws ec2 "authorize-security-group-$1" --group-id "$sg_id" \
    --protocol "$2" --port "$3" --cidr "$4" 2>&1 >/dev/null) || {
    case "$out" in
      *Duplicate*) : ;;
      *) echo "$out" >&2; exit 1 ;;
    esac
  }
done

# The key pair: the account already holds one under this name in normal use,
# and a name it does not hold is imported from the public half, the way the
# harness does it, because a pair the account has cannot be re-imported.
if ! aws ec2 describe-key-pairs --key-names "$LEMTA_KEY_NAME" >/dev/null 2>&1; then
  if [ ! -f "$LEMTA_KEY_FILE.pub" ]; then
    echo "no key pair $LEMTA_KEY_NAME in the account and no $LEMTA_KEY_FILE.pub to import" >&2
    exit 1
  fi
  aws ec2 import-key-pair --key-name "$LEMTA_KEY_NAME" \
    --public-key-material "fileb://$LEMTA_KEY_FILE.pub" >/dev/null
fi

# One x86-64 instance: the library is Linux x86-64 code, and an ARM host
# would put emulation back, which is the whole thing this tier avoids. The
# types are tried in order -- a rejected or unfillable launch allocates
# nothing, which is the harness's own shape, and the list earns its keep in
# spot mode, where one type in one availability zone is often empty. The spot
# options go through the launch itself rather than a spot-instance request:
# terminate on interruption, and the on-demand price as the default ceiling,
# so only capacity ever reclaims one.
types=${LEMTA_INSTANCE_TYPES:-$LEMTA_INSTANCE_TYPE}
case "$LEMTA_LAUNCH_MODE" in
  spot)
    spot_ceiling=
    if [ -n "$LEMTA_SPOT_MAX_PRICE" ]; then
      spot_ceiling="MaxPrice=$LEMTA_SPOT_MAX_PRICE,"
    fi
    spot_opts="MarketType=spot,SpotOptions={${spot_ceiling}InstanceInterruptionBehavior=terminate}"
    # shellcheck disable=SC2086 -- the option string carries no spaces, and
    # the empty on-demand case must contribute no words at all, so it expands
    # unquoted on purpose.
    market_arg="--instance-market-options $spot_opts"
    ;;
  *)
    market_arg=
    ;;
esac
id=
chosen=
for t in $types; do
  if id=$(aws ec2 run-instances \
    --image-id "$LEMTA_AMI_ID" \
    --instance-type "$t" \
    --key-name "$LEMTA_KEY_NAME" \
    --subnet-id "$LEMTA_SUBNET" --associate-public-ip-address \
    --security-group-ids "$sg_id" \
    --count 1 \
    --block-device-mappings "DeviceName=/dev/sda1,Ebs={VolumeSize=40,VolumeType=gp3,Encrypted=true}" \
    --metadata-options "HttpEndpoint=enabled,HttpTokens=required" \
    --tag-specifications "ResourceType=instance,Tags=[{Key=lemta,Value=1},{Key=Name,Value=tynsel-gate-$(date +%Y%m%d)}]" \
    --query 'Instances[0].InstanceId' --output text $market_arg 2>"$err"); then
    chosen=$t
    echo "launched $id ($t, $LEMTA_LAUNCH_MODE) in $LEMTA_SUBNET" >&2
    break
  fi
  echo "  $t refused: $(head -1 "$err")" >&2
  id=
done
if [ -z "$id" ]; then
  echo "no type in [$types] launches into $LEMTA_SUBNET in $LEMTA_LAUNCH_MODE mode" >&2
  exit 1
fi
launched=$id
timeout 300 aws ec2 wait instance-running --instance-ids "$id"

# The public address is what the transport connects to, and on an instance
# that was just started it can take a few seconds to appear.
pub=None
for i in $(seq 1 24); do
  pub=$(aws ec2 describe-instances --instance-ids "$id" \
    --query 'Reservations[0].Instances[0].PublicIpAddress' --output text)
  if [ -n "$pub" ] && [ "$pub" != "None" ]; then
    break
  fi
  sleep 5
done
if [ -z "$pub" ] || [ "$pub" = "None" ]; then
  echo "$id has no public address: the subnet or the type will not assign one" >&2
  exit 1
fi
echo "address $pub" >&2

# sshd and the launch key take a minute to arrive, so ssh is retried instead
# of a waiter being consulted, the way the harness retries it.
target=$LEMTA_SSH_USER@$pub
ssh_cmd=(ssh -i "$LEMTA_KEY_FILE" -o BatchMode=yes
         -o StrictHostKeyChecking=accept-new
         -o "UserKnownHostsFile=$LEMTA_KEY_FILE"_known_hosts
         -o ConnectTimeout=10)
scp_cmd=(scp -i "$LEMTA_KEY_FILE" -o BatchMode=yes
         -o StrictHostKeyChecking=accept-new
         -o "UserKnownHostsFile=$LEMTA_KEY_FILE"_known_hosts)
tries=0
until "${ssh_cmd[@]}" "$target" true 2>>"$err"; do
  tries=$((tries + 1))
  if [ "$tries" -ge "$((LEMTA_TIMEOUT / 5))" ]; then
    echo "no ssh session to $target: $(tail -2 "$err")" >&2
    echo "a $LEMTA_KEY_NAME pair the account already has may not match $LEMTA_KEY_FILE: try another LEMTA_KEY_NAME" >&2
    exit 1
  fi
  sleep 5
done
echo "ssh OK" >&2

# Amazon Linux 2023 carries no docker until it is installed, and the gate
# runs inside a container on the instance exactly as it does anywhere else.
"${ssh_cmd[@]}" "$target" \
  'sudo dnf -y install docker >/tmp/dnf.log 2>&1 && sudo systemctl --now enable docker >/dev/null 2>&1' \
  || { echo "docker install failed: ${ssh_cmd[*]} $target 'tail -3 /tmp/dnf.log'" >&2; exit 1; }
echo "docker installed" >&2

if [ ! -f "$LEMTA_LIB" ]; then
  echo "no model library at $LEMTA_LIB; set LEMTA_LIB to the pack's test/unpacked/simulator/linux64/libattinyxb.so" >&2
  exit 1
fi
"${ssh_cmd[@]}" "$target" \
  "sudo install -d -m 755 $LEMTA_WORK/unpacked/simulator/linux64 && sudo chown -R $LEMTA_SSH_USER:$LEMTA_SSH_USER $LEMTA_WORK"
"${scp_cmd[@]}" "$LEMTA_LIB" "$target:$LEMTA_WORK/unpacked/simulator/linux64/"
if command -v sha256sum >/dev/null 2>&1; then
  want=$(sha256sum "$LEMTA_LIB" | awk '{print $1}')
else
  want=$(shasum -a 256 "$LEMTA_LIB" | awk '{print $1}')
fi
have=$("${ssh_cmd[@]}" "$target" \
  "sha256sum $LEMTA_WORK/unpacked/simulator/linux64/libattinyxb.so" | awk '{print $1}')
if [ "$want" != "$have" ]; then
  echo "library checksum mismatch after the transfer: $want vs $have" >&2
  exit 1
fi
echo "library staged and checksummed at $LEMTA_WORK/unpacked/simulator/linux64/libattinyxb.so" >&2

echo "export LEMTA_INSTANCE=$id"