#!/bin/bash
set -euo pipefail
temp=$(mktemp -d)
here="$(dirname "$0")"
: "${TOP:=$here/..}"
: "${GEN:=$TOP/build/host/gen}"
: "${LISTEN:=$TOP/build/host/listen}"
${TRAP:-trap} "rm -rf $temp" EXIT

fail()
{
    echo "bad: $1, $temp"
    exit 1
}

# listen decodes one start bit, seven data bits, one even parity bit and two stop
# bits, and it has no framing options at all, so gen's defaults have to be that
# same framing or the two ends of one round trip disagree. They did not used to
# be: gen defaulted to eight data bits and no parity, and 0xC3 came back as 0x43
# with nothing written to stderr.

# The framing gen must use unless told otherwise, and the same framing asked for
# by hand, have to produce the same audio and the same text.
printf 'ABC\xC3' | "$GEN" > "$temp/default-raw" 2> "$temp/default-err"
"$LISTEN" -C 0 -W 7 -T 10 -H 10 -O 12 < "$temp/default-raw" > "$temp/default-out"
printf 'ABC\xC3' |
    "$GEN" -D 7 -P 1 -T 2 > "$temp/bell103-raw" 2> "$temp/bell103-err"
"$LISTEN" -C 0 -W 7 -T 10 -H 10 -O 12 < "$temp/bell103-raw" > "$temp/bell103-out"

cmp "$temp/default-raw" "$temp/bell103-raw" ||
    fail "gen defaults are not Bell 103 framing"

# The eighth bit has no representation in seven data bits, so the byte must be
# reported as dropped rather than emitted as, or turned into, another character.
printf 'ABC' | cmp - "$temp/default-out" ||
    fail "0xC3 decoded as something other than a reported drop"
printf 'ABC' | cmp - "$temp/bell103-out" ||
    fail "0xC3 survived a framing that cannot represent it"
test -s "$temp/default-err" ||
    fail "gen dropped a byte without saying so"
test -s "$temp/bell103-err" ||
    fail "gen dropped a byte without saying so"

echo "good: framing matches between gen and listen"

# A framing that does not match listen's still has to be a framing that fails
# loudly in the round trip, which is what makes the check above worth having:
# eight data bits and no parity is eleven bit-times per character like Bell 103,
# so listen cannot tell the two apart, and it decodes 0xC3 as the character it
# does not mean.
printf 'ABC\xC3' | "$GEN" -D 8 -P 0 > "$temp/mismatched-raw" 2> /dev/null
if "$LISTEN" -C 0 -W 7 -T 10 -H 10 -O 12 < "$temp/mismatched-raw" |
    cmp -s <(printf 'ABC') -
then
    fail "eight data bits round tripped through a seven-bit decoder"
fi

echo "good: mismatched framing does not round trip"

# Every byte seven data bits can represent has to come back unchanged, with no
# framing options on either end.
bytes=$(
    n=32
    while [ $n -le 126 ]
    do
        printf '%b' "\\$(printf '%03o' "$n")"
        n=$((n + 1))
    done
)
printf '%s' "$bytes" | "$GEN" > "$temp/all7-raw" 2> "$temp/all7-err"
"$LISTEN" -C 0 -W 7 -T 10 -H 10 -O 12 < "$temp/all7-raw" > "$temp/all7-out"
printf '%s' "$bytes" | cmp - "$temp/all7-out" ||
    fail "not every seven-bit byte round tripped"
test ! -s "$temp/all7-err" ||
    fail "gen reported drops for bytes it should represent"

echo "good: every seven-bit byte round trips"

# The widest framing gen accepts, eight data bits, has to represent every byte
# including the ones the default seven-bit framing drops. A byte it could not
# represent would report a drop on stderr, so an empty stderr is the assertion.
printf '\xC3\xFF' | "$GEN" -D 8 > "$temp/wide-raw" 2> "$temp/wide-err"
test ! -s "$temp/wide-err" ||
    fail "gen -D 8 dropped a byte it should represent"

echo "good: eight data bits represent every byte"
