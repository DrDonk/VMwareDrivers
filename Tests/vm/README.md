In-VM tests
===========

End-to-end tests for VmwareNvram in a real VMware macOS guest. The host build
runs the same test set through `Tests/TestEnumeration`, which reads
`vmnv-test.vmx` directly. If you change one, keep the other in step.

| File               | Purpose                                                         |
|--------------------|-----------------------------------------------------------------|
| `vmnv-test.vmx`    | 47 `guestinfo.oc4vm.nvram.*` entries to append to the VM's `.vmx`   |
| `vmnv-validate.sh` | Run in the guest: checks NVRAM contents and the OpenCore log    |
| `vmnv-cleanup.sh`  | Run in the guest: removes every variable the test set can create |

The test set covers every value type, parsing edge cases (default type,
case-insensitive types, an empty string, a non-Apple GUID, a `:` inside the
name), attributes (`volatile`, a numeric value), `delete`, 16 invalid entries
that must each be logged and skipped, and a sentinel that proves processing
continued past them. Entries 40-47 repeat the idea in the one-line form
(`"<GUID>:<Name>=<type>[,<attr>]:<data>"`), with index 43 left out to check that
a gap doesn't end the list, one invalid entry, and a second sentinel. All variables are named `vmnv-*`, and all but
one use the Apple GUID.

The scripts need only the bash 3.2 and `nvram` that ship with macOS.

## Procedure

Use a DEBUG build of `VmwareNvram.efi`. For the log checks, set
`Misc > Debug > Target` to log to a file, for example `0x41`.

1. **Prepare** (in the guest): `./vmnv-validate.sh prepare`. This creates
   `vmnv-delete-me` and `vmnv-c-delete-me` so the two `delete` entries have
   something to remove.
2. **Shut down**, append `vmnv-test.vmx` to the VM's `.vmx` file, then boot.
3. **Validate** (in the guest):
   ```
   sudo diskutil mount disk0s1          # EFI partition, to read the OpenCore log
   ./vmnv-validate.sh /Volumes/EFI/opencore-<timestamp>.txt
   ```
   All 67 checks should pass. On the first boot the summary line is
   `VMNV: 47 entries - 28 written, 0 unchanged, 2 deleted, 17 failed`. On later
   boots, 26 entries show as `unchanged` and only the two volatile variables
   (`vmnv-volatile`, `vmnv-c-hex`) are rewritten.
4. **Persistence** (optional):
   1. Remove the test lines from the `.vmx`.
   2. Do a full power-off and power-on, not a restart.
   3. Run `./vmnv-validate.sh --removed [log]`.
   
   The NV variables must still exist and `vmnv-volatile` must be gone. With a
   log, the summary must show `0 entries`.
5. **Clean up**: remove the test lines from the `.vmx`, then run
   `./vmnv-cleanup.sh`. Use `--dry-run` to only list what's present.

## Notes

- VmwareTimeout: add `guestinfo.oc4vm.timeout = "3"` with `PickerMode = External`,
  then boot. The picker should count down from 3 regardless of `Misc > Boot >
  Timeout`, and the OpenCore log should show `VMWT: Picker timeout <n> -> 3`.
- The aliases (`guestinfo.oc4vm.boot-args`, `guestinfo.oc4vm.csr-active-config`,
  `guestinfo.oc4vm.cloak`) aren't in this test set, because they would change the
  VM's real boot-args, SIP and RestrictEvents settings. The host test
  `Tests/TestEnumeration` covers them, including precedence and invalid values.
  To check them by hand, add `guestinfo.oc4vm.boot-args = "-v"` and
  `guestinfo.oc4vm.csr-active-config = "0x67"`, boot, and run
  `nvram boot-args csr-active-config`. Expect `-v%00` and `g%00%00%00`; 0x67 is
  the character `g`.
- cloak by hand: add `guestinfo.oc4vm.cloak = "true"`, boot, and run
  `nvram 4D1FDA02-38C7-4A6A-9CC6-4BCCA8B30102:revpatch`. Expect your revpatch
  with `,novmm` on the end (`sbvmm,asset,novmm` with the default). Set it to
  `"false"`, boot again, and `novmm` should be gone. The OpenCore log line
  `VMNV: revpatch from guestinfo.oc4vm.cloak = ...` shows the old and new values.
- `nvram` prints printable ASCII as-is and other bytes as `%xx`.
  `vmnv-validate.sh` decodes that back to bytes and compares hex, so hex case
  doesn't matter.
- macOS may be unable to delete `vmnv-volatile`, because it's a firmware-RAM-only
  (`BS|RT`) variable. `vmnv-cleanup.sh` reports this as a note, and the next
  restart clears it.
- Deleting `A1B2C3D4-…:vmnv-guid`, the non-Apple GUID entry, may be refused with
  SIP enabled. A `.vmx` entry with `type = "delete"` removes it from firmware.
- Entry 34 (`café`, type `utf16`) relies on VMware passing the UTF-8 bytes
  through unchanged.
- Both scripts exit with status 1 on any failure.
