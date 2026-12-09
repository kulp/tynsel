#!/usr/bin/env bash
set -euo pipefail
here=$(dirname $0)
top=$(git rev-parse --show-cdup)

: "${TOP:=${top:-.}}"
: "${TARGET:=$TOP/build/hw/avr-top}"

: "${MAX_SIZE_text:=4096}"
: "${MAX_SIZE_data:=128}"
: "${MAX_SIZE_bss:=128}"
: "${MAX_SIZE_eeprom:=64}"

function summate ()
{
    let sum=0
    while read addend; do let sum=$sum+$addend; done
    echo $sum
}

function section_size ()
{
    avr-readelf --wide --section-details $1 | fgrep --after=1 "$2" | tail -n1 |
        (read kind addr off size rest ; echo $(( 0x$size )))
}

make --directory="$TOP" --jobs --always-make "$TARGET" &> /dev/null

declare -n section
for section in text data bss eeprom; do
    # Namerefs being assigned zero count as false for `set -e`:
    section=$(section_size "$TARGET" ".${!section}") || true

    printf ".%-7s %6d\n" "${!section}:" "$section"
done

for section in text data bss eeprom; do
    maxname="MAX_SIZE_${!section}"
    max="${!maxname}"
    if (( section > max )); then
        echo >&2 "$0: section ${!section} is larger than the maximum $max"
        exit 1
    fi
done
