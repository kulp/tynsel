#!/usr/bin/env bash
# shellcheck disable=SC2016
here=$(dirname "$0")
AVR_OPTFLAGS='-Os    $(LTO_FLAGS)' ALWAYS_MAKE=1 "$here"/sizes.sh | git notes --ref=sizes-small add -f -F -
AVR_OPTFLAGS='-Ofast $(LTO_FLAGS)' ALWAYS_MAKE=1 "$here"/sizes.sh | git notes --ref=sizes-fast add -f -F -
