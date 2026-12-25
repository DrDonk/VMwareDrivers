#!/bin/bash
#
# vmnv-cleanup.sh - delete every NVRAM variable the VmwareNvram VMX test set
# can create, so the VM's .nvram file is back to normal.
#
#   ./vmnv-cleanup.sh            delete (asks for sudo)
#   ./vmnv-cleanup.sh --dry-run  only list what exists
#
# Remove the guestinfo.oc4vm.nvram.* test lines from the .vmx first, or the driver
# will simply write them again on the next boot.
#
# Copyright (C) 2026-2027, David Parsons. SPDX-License-Identifier: BSD-3-Clause
#

export LC_ALL=C

APPLE="7C436110-AB2A-4BBB-A880-FE41995C9F82"
CUSTOM="A1B2C3D4-0000-4000-8000-0000000000AA"

NAMES="
string ascii percent utf16 hex data base64 integer integer-neg
uint8 uint16 uint32 uint64 bool-true bool-off default hex-upper string-empty
volatile attr-num end delete-me
bad-guid bad-type hex-odd hex-char b64-bad pct-bad u8-over u32-neg int-over
bool-bad utf16-nonascii ascii-empty no-value attr-auth attr-nobs
c-string c-hex c-ascii c-uint32 c-delete-me c-bad c-end
"

IDS=()
for n in $NAMES; do IDS+=("$APPLE:vmnv-$n"); done
IDS+=("$APPLE:vmnv:colon" "$CUSTOM:vmnv-guid")

DRY=0
case "${1:-}" in
  --dry-run|-n) DRY=1 ;;
  -h|--help)    sed -n '3,11p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
  "") ;;
  *) echo "unknown option: $1" >&2; exit 2 ;;
esac

command -v nvram >/dev/null 2>&1 || { echo "nvram not found - run this in macOS" >&2; exit 2; }

if [ "$DRY" = 0 ] && [ "$(id -u)" != 0 ]; then
  exec sudo "$0" "$@"
fi

found=0
deleted=0
failed=0
volatile=0

for id in "${IDS[@]}"; do
  nvram "$id" >/dev/null 2>&1 || continue
  found=$((found + 1))

  if [ "$DRY" = 1 ]; then
    echo "exists   $id"
    continue
  fi

  if nvram -d "$id" 2>/dev/null && ! nvram "$id" >/dev/null 2>&1; then
    echo "deleted  $id"
    deleted=$((deleted + 1))
  elif [ "$id" = "$APPLE:vmnv-volatile" ] || [ "$id" = "$APPLE:vmnv-c-hex" ]; then
    # Volatile (BS|RT) variable: lives in firmware RAM only and is not in the
    # .nvram file. macOS may be unable to delete it; a restart clears it.
    echo "volatile $id (could not delete from macOS; gone after next restart)"
    volatile=1
  else
    echo "FAILED   $id"
    failed=$((failed + 1))
  fi
done

echo
if [ "$DRY" = 1 ]; then
  echo "$found test variable(s) present."
else
  echo "$deleted deleted, $failed failed ($found found)."
  [ "$volatile" = 1 ] && echo "Volatile test variables will disappear at the next restart (remove the .vmx test lines first)."
  [ "$failed" -gt 0 ] && echo "Failures on non-Apple GUIDs can be SIP related; try from Recovery or clear them with a .vmx 'delete' entry."
fi

[ "$failed" -eq 0 ]
