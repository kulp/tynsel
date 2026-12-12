#!/usr/bin/env bash
set -euo pipefail
here=$(dirname "$0")
top=$(git rev-parse --show-cdup)

: "${TOP:=${top:-.}}"
: "${TARGET:=$TOP/build/hw/avr-top}"

: "${MAX_SIZE_flash:=4096}"
: "${MAX_SIZE_text:=4096}"
: "${MAX_SIZE_data:=128}"
: "${MAX_SIZE_rodata:=128}"
: "${MAX_SIZE_bss:=128}"
: "${MAX_SIZE_eeprom:=64}"

function summate()
{
    let sum=0
    while read addend; do let sum=sum+addend; done
    echo $sum
}

function section_size()
{
    avr-readelf --wide --section-details "$1" | fgrep --after=1 "$2" | tail -n1 |
        (
            read kind addr off size rest
            echo $((0x$size))
        )
}

# Build only what is stale. The forced rebuild belongs to callers that swap
# the optimizer between runs, such as scripts/make_sizes.sh, which asks for
# it by setting ALWAYS_MAKE: a forced rebuild also reruns the pattern rules
# for the checked-in generated headers, timestamping them anew and dirtying
# the objects that include them.
make --directory="$TOP" --jobs ${ALWAYS_MAKE:+--always-make} "$TARGET" &> /dev/null

declare -n section
for section in text data rodata bss eeprom; do
    # Namerefs being assigned zero count as false for `set -e`:
    section=$(section_size "$TARGET" ".${!section}") || true

    printf ".%-7s %6d\n" "${!section}:" "$section"
done

# The zero-initialized section has no image and the EEPROM section lives in the
# part's own EEPROM, so neither is counted here.
flash_total=0
for section_name in text rodata data; do
    sz=$(section_size "$TARGET" ".$section_name") || true
    flash_total=$((flash_total + ${sz:-0}))
done

printf '%-8s %6d\n' "flash:" "$flash_total"

for section in text data rodata bss eeprom; do
    maxname="MAX_SIZE_${!section}"
    max="${!maxname}"
    if ((section > max)); then
        echo >&2 "$0: section ${!section} is larger than the maximum $max"
        exit 1
    fi
done

max="${MAX_SIZE_flash}"
if ((flash_total > max)); then
    echo >&2 "$0: the flash image is larger than the maximum $max"
    exit 1
fi
