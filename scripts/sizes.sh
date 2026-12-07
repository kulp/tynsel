#!/usr/bin/env bash
set -euo pipefail
here=$(dirname $0)
top=$(git rev-parse --show-toplevel)

: "${TOP:=$top}"
: "${TARGET:=$TOP/build/hw/avr-top}"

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
    section=$(section_size "$TARGET" ".${!section}")

    printf ".%-7s %6d\n" "${!section}:" "$section"
done

