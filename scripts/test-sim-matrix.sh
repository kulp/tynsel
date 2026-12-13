#!/usr/bin/env bash
# Exercises combinations of `GEN` and `LISTEN` against some other command.

set -euo pipefail

set -o allexport

for GEN in build/host/{gen,gen-sim}; do
    for LISTEN in build/host/{listen,listen-sim}; do
        echo >&2 "$0: Running [[ $* ]] with GEN=$GEN LISTEN=$LISTEN ..."
        "$@"
    done
done
