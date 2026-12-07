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

text=$(section_size "$TARGET" .text)
data=$(section_size "$TARGET" .data)
bss=$(section_size "$TARGET" .bss)
eeprom=$(section_size "$TARGET" .eeprom)

printf ".text:   %6d\n" $text
printf ".data:   %6d\n" $data
printf ".bss:    %6d\n" $bss
printf ".eeprom: %6d\n" $eeprom
