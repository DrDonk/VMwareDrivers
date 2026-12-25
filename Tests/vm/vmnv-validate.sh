#!/bin/bash
#
# vmnv-validate.sh - check the VmwareNvram VMX test set from inside macOS.
#
#   ./vmnv-validate.sh prepare          create the variables the delete entries remove (run BEFORE the test boot)
#   ./vmnv-validate.sh [LOG]            validate after booting with the test .vmx lines
#   ./vmnv-validate.sh --removed [LOG]  validate after removing ALL test lines from the
#                                       .vmx and doing a full power-off/on: NV variables
#                                       must persist, vmnv-volatile must be gone
#
# LOG (optional) is an OpenCore log file (opencore-*.txt) from the same boot,
# e.g. after `sudo diskutil mount disk0s1`: /Volumes/EFI/opencore-*.txt
#
# Exit status: 0 = all checks passed, 1 = at least one failure.
#
# Copyright (C) 2026-2027, David Parsons. SPDX-License-Identifier: BSD-3-Clause
#

export LC_ALL=C

APPLE="7C436110-AB2A-4BBB-A880-FE41995C9F82"
CUSTOM="A1B2C3D4-0000-4000-8000-0000000000AA"

# id | expected bytes (lowercase hex)
EXPECTED="
$APPLE:vmnv-string|68656c6c6f00
$APPLE:vmnv-ascii|68656c6c6f
$APPLE:vmnv-percent|010261626325
$APPLE:vmnv-utf16|45004e000000
$APPLE:vmnv-hex|deadbeef
$APPLE:vmnv-data|01020304
$APPLE:vmnv-base64|48656c6c6f
$APPLE:vmnv-integer|67000000
$APPLE:vmnv-integer-neg|ffffffff
$APPLE:vmnv-uint8|41
$APPLE:vmnv-uint16|4241
$APPLE:vmnv-uint32|41424344
$APPLE:vmnv-uint64|4142434445464748
$APPLE:vmnv-bool-true|01
$APPLE:vmnv-bool-off|00
$APPLE:vmnv-default|64656661756c7400
$APPLE:vmnv-hex-upper|cafe
$APPLE:vmnv-string-empty|00
$CUSTOM:vmnv-guid|637573746f6d2d67756964
$APPLE:vmnv:colon|636f6c6f6e
$APPLE:vmnv-volatile|766f6c6174696c65
$APPLE:vmnv-attr-num|6174747237
$APPLE:vmnv-end|656e64
$APPLE:vmnv-c-string|68656c6c6f00
$APPLE:vmnv-c-hex|cafe
$APPLE:vmnv-c-ascii|613d623a63
$APPLE:vmnv-c-uint32|41424344
$APPLE:vmnv-c-end|656e64
"

# Must not exist after the test boot (deleted, or invalid entries that must be skipped).
ABSENT="
vmnv-delete-me
vmnv-bad-guid
vmnv-bad-type
vmnv-hex-odd
vmnv-hex-char
vmnv-b64-bad
vmnv-pct-bad
vmnv-u8-over
vmnv-u32-neg
vmnv-int-over
vmnv-bool-bad
vmnv-utf16-nonascii
vmnv-ascii-empty
vmnv-no-value
vmnv-attr-auth
vmnv-attr-nobs
vmnv-c-delete-me
vmnv-c-bad
"

PASS=0
FAIL=0

if [ -t 1 ]; then G=$'\033[32m'; R=$'\033[31m'; Y=$'\033[33m'; N=$'\033[0m'; else G=; R=; Y=; N=; fi

ok()   { PASS=$((PASS + 1)); printf '  %sPASS%s  %s\n' "$G" "$N" "$1"; }
bad()  { FAIL=$((FAIL + 1)); printf '  %sFAIL%s  %s\n' "$R" "$N" "$1"; }
note() { printf '  %sNOTE%s  %s\n' "$Y" "$N" "$1"; }

# Read a variable and print its bytes as lowercase hex. Returns 1 if absent.
# `nvram` prints "<name>\t<value>" with printable ASCII as-is and every other
# byte (and '%') as %xx, so decode that back into raw bytes.
read_hex() {
  local out value hex c i
  out=$(nvram "$1" 2>/dev/null) || return 1
  value=${out#*$'\t'}
  hex=
  i=0
  while [ $i -lt ${#value} ]; do
    c=${value:$i:1}
    if [ "$c" = "%" ] && [[ ${value:$((i + 1)):2} =~ ^[0-9A-Fa-f]{2}$ ]]; then
      hex+=$(printf '%s' "${value:$((i + 1)):2}" | tr 'A-F' 'a-f')
      i=$((i + 3))
    else
      hex+=$(printf '%02x' "'$c")
      i=$((i + 1))
    fi
  done
  printf '%s' "$hex"
}

check_value() {
  local id=$1 want=$2 got
  if ! got=$(read_hex "$id"); then
    bad "$id missing (expected $want)"
  elif [ "$got" = "$want" ]; then
    ok "$id = $want"
  else
    bad "$id = $got (expected $want)"
  fi
}

check_absent() {
  local id=$1 got
  if got=$(read_hex "$id"); then
    bad "$id exists (= $got) but should not"
  else
    ok "$id absent"
  fi
}

check_log() {
  local log=$1 line entries written unchanged deleted failed n
  echo
  echo "OpenCore log: $log"
  if [ ! -r "$log" ]; then
    bad "cannot read $log (sudo? EFI mounted?)"
    return
  fi

  line=$(grep -a "VMNV: [0-9]* entries - " "$log" | tail -1)
  if [ -z "$line" ]; then
    bad "no VMNV summary line (driver not loaded, or not a DEBUG build / log level too low?)"
    return
  fi
  note "${line#*VMNV: }"

  # "N entries - W written, U unchanged, D deleted, F failed"
  entries=$(sed -E 's/.*VMNV: ([0-9]+) entries.*/\1/' <<<"$line")
  written=$(sed -E 's/.* ([0-9]+) written.*/\1/' <<<"$line")
  unchanged=$(sed -E 's/.* ([0-9]+) unchanged.*/\1/' <<<"$line")
  deleted=$(sed -E 's/.* ([0-9]+) deleted.*/\1/' <<<"$line")
  failed=$(sed -E 's/.* ([0-9]+) failed.*/\1/' <<<"$line")

  [ "$entries" = 47 ] && ok "47 entries enumerated (gap at 43 skipped)" || bad "$entries entries enumerated (expected 47)"
  [ "$failed" = 17 ] && ok "17 failed (entries 23-38 and 46)" || bad "$failed failed (expected 17)"
  [ $((written + unchanged)) = 28 ] && ok "written + unchanged = 28 ($written + $unchanged)" \
    || bad "written + unchanged = $((written + unchanged)) (expected 28)"
  [ "$deleted" -le 2 ] && ok "$deleted deleted (2 on first boot after 'prepare', else 0)" \
    || bad "$deleted deleted (expected 0-2)"

  for n in $(seq 23 38) 46; do
    if grep -aq "VMNV: Entry $n " "$log"; then
      ok "warning logged for entry $n"
    else
      bad "no warning for entry $n"
    fi
  done

  if grep -aq "VMNV: RPC\|VMNV: Failed to open RPCI" "$log"; then
    bad "RPC errors in log:"
    grep -a "VMNV: RPC\|VMNV: Failed to open RPCI" "$log" | sed 's/^/        /'
  fi
}

# ---------------------------------------------------------------------------

MODE=test
LOG=
case "${1:-}" in
  prepare)
    echo "Creating vmnv-delete-me and vmnv-c-delete-me (needs sudo)"
    sudo nvram "vmnv-delete-me=x" "vmnv-c-delete-me=x" && echo "Done. Now shut down, add the test lines to the .vmx and boot."
    exit $?
    ;;
  --removed) MODE=removed; LOG=${2:-} ;;
  -h|--help) sed -n '3,16p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
  *) LOG=${1:-} ;;
esac

command -v nvram >/dev/null 2>&1 || { echo "nvram not found - run this in macOS" >&2; exit 2; }

if [ "$MODE" = test ]; then
  echo "Variables written from the .vmx:"
  while IFS='|' read -r id want; do
    [ -n "$id" ] && check_value "$id" "$want"
  done <<<"$EXPECTED"

  echo
  echo "Variables that must not exist:"
  for name in $ABSENT; do
    check_absent "$APPLE:$name"
  done

  [ -n "$LOG" ] && check_log "$LOG"
else
  echo "After removing the test lines and a full power cycle:"
  while IFS='|' read -r id want; do
    [ -z "$id" ] && continue
    case "$id" in
      *:vmnv-volatile|*:vmnv-c-hex) check_absent "$id" ;;   # volatile: gone after reset
      *)               check_value "$id" "$want" ;;  # NV: persists in the .nvram file
    esac
  done <<<"$EXPECTED"

  if [ -n "$LOG" ]; then
    echo
    if grep -aq "VMNV: 0 entries" "$LOG"; then ok "driver found 0 entries"; else bad "expected 'VMNV: 0 entries' in $LOG"; fi
  fi
fi

echo
printf 'Result: %d passed, %d failed\n' "$PASS" "$FAIL"
[ "$FAIL" -eq 0 ]
