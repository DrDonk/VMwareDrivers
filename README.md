VMware drivers for OpenCore
===========================

Standalone OpenCore drivers for VMware guests. Two take settings from
`guestinfo.oc4vm.*` keys in a VMware `.vmx` file, read through the VMware backdoor
RPC channel (RPCI `info-get`). You change the setting by editing the `.vmx` file;
you don't need to touch the EFI partition or rebuild OpenCore. The third gives the
OpenCanopy picker VMware's absolute mouse.

| Driver              | Does                                         | Log prefix |
|---------------------|----------------------------------------------|------------|
| `VmwareNvram.efi`   | sets NVRAM variables (`boot-args`, `csr-active-config`, any other) | `VMNV:` |
| `VmwareTimeout.efi` | sets the boot picker timeout (`Misc > Boot > Timeout`) | `VMWT:` |
| `VmwareMouse.efi`   | VMware absolute pointer for the OpenCanopy picker | `VMMS:` |

They're built as one EDK II package (`VmwareNvramPkg`) against **upstream EDK II**
(MdePkg only). They don't use, patch or vendor OpenCorePkg. When OpenCore loads
them, their log lines go into the normal OpenCore log through `OC_LOG_PROTOCOL`, so
you can filter them with `Misc > Debug > LogModules`.

Most of this README covers VmwareNvram; VmwareTimeout and VmwareMouse have their
own sections below.

## Install

1. Copy `X64/VmwareNvram.efi` to `EFI/OC/Drivers/`.
2. Add it to `UEFI > Drivers` in `config.plist` with `LoadEarly=false` (the default).
3. Add `guestinfo.oc4vm.nvram.*` keys to the `.vmx` file (see below) while the VM is
   powered off.

OpenCore processes the `NVRAM` section (`Delete`, then `Add`) **before** it loads
drivers. That means:

- values from the `.vmx` take precedence over `NVRAM > Add`
- `NVRAM > Delete` does not remove what this driver writes

If you use emulated NVRAM (`OpenVariableRuntimeDxe`), the writes go to the emulated
store like any other `SetVariable` call.

The driver does nothing when it's not running under VMware or when the backdoor is
disabled (`monitor_control.restrict_backdoor = "TRUE"`). It always returns
`EFI_SUCCESS`, because OpenCore logs a failing driver at `DEBUG_ERROR`, and the
default `HaltLevel` would then halt the boot. It probes the
backdoor even when `hypervisor.cpuid.v0 = "FALSE"` hides the hypervisor CPUID leaf.
If CPUID reports a hypervisor that isn't VMware, it skips the probe.

## Key format

All keys live under the `guestinfo.oc4vm.nvram.` namespace. Early test builds used
`guestinfo.ocnvram.`; rename those keys in existing `.vmx` files, for example with
`sed -i '' 's/^guestinfo\.ocnvram\./guestinfo.oc4vm.nvram./I' vm.vmx` on macOS.

You can't list `guestinfo` keys from the guest, and VMware treats `.vmx` key names
as case-insensitive. NVRAM names are case-sensitive, though. So each variable is an
indexed entry, and the GUID and name go in the **value** of the base key:

```
guestinfo.oc4vm.nvram.<N>        = "<GUID>:<Name>"            required
guestinfo.oc4vm.nvram.<N>.type   = "<type>"                   optional, default "string"
guestinfo.oc4vm.nvram.<N>.value  = "<encoded value>"          required unless type = "delete"
guestinfo.oc4vm.nvram.<N>.attr   = "nv" | "volatile" | <int>  optional, default "nv"
```

`<N>` starts at `0`. Gaps are allowed: the driver reads indexes in order and stops
after 16 missing in a row, with a limit of 1024 indexes. So you can delete an entry
without renumbering the rest, but keep gaps shorter than 16. A bad entry is logged
and skipped, and later entries are still processed.

The name may contain `:`. Only the first 36 characters are parsed as the GUID.

### One-line form

An entry can also be written as a single key:

```
guestinfo.oc4vm.nvram.<N> = "<GUID>:<Name>=<type>[,<attr>]:<data>"
```

The driver treats a base value as one-line when a `:` follows the 36-character
GUID and an `=` comes after it. It then splits the value like this:

- the name runs from after the GUID to the first `=`;
- the type runs to the next `:` or `,`; empty means `string`;
- after a `,`, the attribute runs to the next `:` (`nv`, `volatile` or a number);
- everything after that `:` is the data, exactly as the `.value` key would hold it.
  It may contain `:` and `=`.

The `.type`, `.value` and `.attr` sub-keys of a one-line entry are not read. For
`delete` the trailing `:` is optional. Both forms can be mixed in one file:

```
guestinfo.oc4vm.nvram.0 = "7C436110-AB2A-4BBB-A880-FE41995C9F82:prev-lang:kbd=ascii:en-GB:2"
guestinfo.oc4vm.nvram.1 = "7C436110-AB2A-4BBB-A880-FE41995C9F82:SystemAudioVolume=base64:Rg=="
guestinfo.oc4vm.nvram.2 = "7C436110-AB2A-4BBB-A880-FE41995C9F82:vmnv-temp=hex,volatile:CAFE"
guestinfo.oc4vm.nvram.3 = "4D1FDA02-38C7-4A6A-9CC6-4BCCA8B30102:rtc-blacklist=delete"
```

A variable name can't contain `=` in either form, because any base value with an
`=` after the GUID is read as one-line. No Apple or OpenCore variable we know of
uses `=` in its name.

## Aliases

The most common settings have a one-line shorthand:

```
guestinfo.oc4vm.boot-args         = "-v keepsyms=1"
guestinfo.oc4vm.csr-active-config = "0x67"
guestinfo.oc4vm.cloak             = "true"
```

| Alias                               | Sets                                           | Value                              |
|-------------------------------------|------------------------------------------------|------------------------------------|
| `guestinfo.oc4vm.boot-args`         | `7C436110-…:boot-args`, as type `string`       | any text (empty = single NUL)      |
| `guestinfo.oc4vm.csr-active-config` | `7C436110-…:csr-active-config`, as type `uint32` | number, `0x` plus 1–8 hex digits |
| `guestinfo.oc4vm.cloak`             | `4D1FDA02-…:revpatch`: adds or removes `novmm`  | `true` or `false`                  |

boot-args and csr-active-config use default (`nv`) attributes, and the indexed form still works. A valid
alias takes precedence: any indexed entry for the same variable is skipped, and the
log shows `Entry <N> (<name>) overridden by <alias>`. An invalid alias is logged and
ignored, so a valid indexed entry for the same variable still applies.

### csr-active-config: write the number

The SIP value is a 32-bit number, and the alias takes it the way `csrutil`,
`sipflags.sh` and XNU's `csr.h` show it: `0x67`, `0x6f`, `0x7f`, `0xfef`. The driver
stores it as 4 little-endian bytes. Every other place shows those stored bytes
rather than the number, which is why the same value looks different everywhere:

| Where                              | SIP 0x10 (`csrutil enable`) looks like |
|------------------------------------|----------------------------------------|
| this alias                         | `0x10`                                 |
| OpenCore `config.plist` `<data>`   | `EAAAAA==` (base64 of `10 00 00 00`)   |
| `nvram csr-active-config`          | `%10%00%00%00`                         |
| indexed entry, type `hex`          | `10000000`                             |

The `0x` prefix is required, and decimal is refused, so a pasted byte string can't
be misread as a number. A value that looks like bytes is ignored, with a
suggestion:

```
VMNV: guestinfo.oc4vm.csr-active-config = "6f000000" looks like little-endian bytes; write "0x6f" - ignored
VMNV: guestinfo.oc4vm.csr-active-config = "EAAAAA==" looks like little-endian bytes; write "0x10" - ignored
```

A value with bits above `0x1fff` (`CSR_VALID_FLAGS`) is applied as written, but
logged with a warning, because `0x6f000000` is usually `6f000000` pasted with a
prefix. The log shows each applied value in every form, so it can be compared
directly with `config.plist` and `nvram` output:

```
VMNV: csr-active-config from guestinfo.oc4vm.csr-active-config = 0x0000006f (bytes 6f000000, base64 bwAAAA==)
```

To copy a value straight from `config.plist`, use an indexed entry with type
`base64` instead (`EAAAAA==`).

To delete either variable, or give it non-default attributes, use an indexed entry
without the alias.

### cloak: VMM hiding in RestrictEvents

`guestinfo.oc4vm.cloak` switches the `novmm` flag in RestrictEvents' `revpatch`
variable (`4D1FDA02-38C7-4A6A-9CC6-4BCCA8B30102:revpatch`, the OpenCore vendor
GUID). Rather than writing a fixed string, the driver edits the value that's
already there, from `config.plist` NVRAM > Add or an earlier boot:

- `true` adds `novmm` at the end, if it isn't already there;
- `false` removes `novmm`;
- every other flag is kept exactly as written, in its place;
- if `revpatch` doesn't exist or is empty, it starts from `sbvmm,asset`.

So with the default `revpatch` of `sbvmm,asset`:

| `guestinfo.oc4vm.cloak` | revpatch            |
|-------------------------|---------------------|
| `"false"`               | `sbvmm,asset`       |
| `"true"`                | `sbvmm,asset,novmm` |
| (not set)               | unchanged           |

The value is read like type `bool`, so `yes`/`no`, `on`/`off` and `1`/`0` work
too, in any case. Anything else is logged and ignored. The variable keeps its
existing attributes (default `nv` if new) and its byte format: a value written
by OpenCore from a `<string>` has no trailing NUL, and none is added. If
`novmm` was the only flag, `false` deletes `revpatch`. As with the other aliases,
a valid cloak alias overrides any indexed entry for `4D1FDA02-…:revpatch`. The log
shows the change:

```
VMNV: revpatch from guestinfo.oc4vm.cloak = true: "sbvmm,asset" -> "sbvmm,asset,novmm"
```

`novmm` is matched as a whole flag (surrounding spaces ignored), so a flag such
as `novmmx` is left alone. To set `revpatch` to something specific, use an
indexed entry without the alias.

## Value types

UEFI variables have no type. They're just bytes plus attributes. The type below only
says how the text in `.value` turns into those bytes. Each type matches a format you
already use elsewhere, so you can copy values across directly:

| type               | bytes written                               | matches                                   |
|--------------------|---------------------------------------------|-------------------------------------------|
| `string` (default) | ASCII + trailing `00`                       | OC `config.plist` `<string>`              |
| `ascii`            | ASCII, no terminator                        | macOS `nvram name=value`                  |
| `percent`          | ASCII with `%XX` escapes, no terminator     | `nvram -p` / `nvram name` output          |
| `utf16`            | UCS-2 LE + trailing `0000` (ASCII input only)| UEFI-spec string variables               |
| `hex` / `data`     | hex digits; spaces, `0x`, `<>` ignored      | OC `<data>` viewed as hex, ioreg output   |
| `base64`           | base64-decoded                              | body of an OC `<data>` element            |
| `integer`          | 32-bit LE, signed allowed (`-1` = `FFFFFFFF`)| OC `config.plist` `<integer>`            |
| `uint8`/`uint16`/`uint32`/`uint64` | LE of that width, unsigned, decimal or `0x` hex |                    |
| `bool`/`boolean`   | 1 byte, `true/yes/on/1` or `false/no/off/0` | OC `<true/>` / `<false/>`                 |
| `delete`           | removes the variable; `.value` ignored      | OC `NVRAM > Delete`                       |

A value that decodes to 0 bytes is refused, because a zero-size `SetVariable` call is
a delete in UEFI. Use `delete` to remove a variable.

## Attributes

- `nv` (default): `NV|BS|RT` (0x7), stored in the VM's `.nvram` file.
- `volatile`: `BS|RT` (0x6), gone at the next reset. The `.vmx` is then the only
  source of truth.
- A number (`0x7`, `6`, `3`, ...): only the NV/BS/RT bits are allowed, and BS is
  required.

If a variable already exists with the same attributes and the same bytes, it is left
alone, so NV variables aren't rewritten on every boot. Otherwise the old copy is
deleted first, because `SetVariable` can't change attributes in place. This lets
`volatile` replace an NV copy left in the `.nvram` file.

## Example

```
guestinfo.oc4vm.boot-args         = "-v keepsyms=1 debug=0x100"
guestinfo.oc4vm.csr-active-config = "0x67"

guestinfo.oc4vm.nvram.0       = "7C436110-AB2A-4BBB-A880-FE41995C9F82:prev-lang:kbd"
guestinfo.oc4vm.nvram.0.type  = "ascii"
guestinfo.oc4vm.nvram.0.value = "en-GB:2"

guestinfo.oc4vm.nvram.1       = "7C436110-AB2A-4BBB-A880-FE41995C9F82:SystemAudioVolume"
guestinfo.oc4vm.nvram.1.type  = "base64"
guestinfo.oc4vm.nvram.1.value = "Rg=="

guestinfo.oc4vm.nvram.2       = "4D1FDA02-38C7-4A6A-9CC6-4BCCA8B30102:rtc-blacklist"
guestinfo.oc4vm.nvram.2.type  = "delete"

guestinfo.oc4vm.nvram.5 = "7C436110-AB2A-4BBB-A880-FE41995C9F82:vmnv-flag=uint8:1"
```

Indexes 3 and 4 are unused; that's fine.

Notes:

- Edit the `.vmx` while the VM is powered off, or VMware may overwrite your change.
  `.vmx` values can't contain a bare `"`, and VMware writes escapes in the form `|XX`.
  Use `hex` or `base64` for anything containing quotes or non-printable bytes.
- `guestinfo` values can also be set at runtime from the host, for example
  `vmrun writeVariable <vmx> guestVar oc4vm.boot-args "-v"`. Those values aren't
  saved to the `.vmx`, but a guest reboot picks them up.
- Replies over 64 KiB are refused.
- Log lines are prefixed `VMNV:`.

## VmwareTimeout

```
guestinfo.oc4vm.timeout = "5"      seconds; "0" = wait forever
```

Overrides `Misc > Boot > Timeout` for the picker. The value is a plain decimal number
of seconds. If the key is missing or invalid (`"5s"`, `"-1"`, `"0x5"`), the driver
logs it and the `config.plist` value is used.

**Requirements:** `Misc > Boot > PickerMode` must be `External`, normally with
OpenCanopy, as in OC4VM. With `Builtin` or `Apple`, OpenCore offers no point where a
driver can change the timeout, and this driver has no effect. Add `VmwareTimeout.efi`
to `UEFI > Drivers` anywhere; the order relative to OpenCanopy doesn't matter.

**How it works:** OpenCore reads `config.plist` before it loads any driver, so the
file can't be changed in time. But just before showing the picker, OpenCore calls
`PopulateContext` on the external interface protocol (`OC_INTERFACE_PROTOCOL`, which
OpenCanopy provides) with the live picker settings. The driver puts a thin wrapper
around OpenCanopy's instance. The wrapper sets the timeout, then calls OpenCanopy's
own `PopulateContext` unchanged. If OpenCanopy loads after the driver, a protocol
notification adds the wrapper when OpenCanopy's interface appears.

**Version safety:** the wrapper reports OpenCanopy's own interface revision, so
OpenCore accepts it exactly as before. The timeout is only written for revisions
whose picker-context layout the driver knows (currently 9, OpenCore 1.0.x). With
any other revision the driver logs
`VMWT: OpenCore interface revision N is not supported by this build` and changes
nothing; the GUI keeps working. Supporting a new OpenCore version means checking
that `OC_PICKER_CONTEXT` still starts with `ScanPolicy`, `DmgLoading`,
`TimeoutSeconds`, then adding the revision to `mKnownRevisions`.

**Without OpenCanopy** (text picker with `PickerMode = External`): add the driver
argument `--standalone`. The driver then installs its own interface, and OpenCore
keeps its text picker. Don't combine `--standalone` with OpenCanopy: OpenCanopy
refuses to load if an interface already exists. (If OpenCanopy has already loaded,
`--standalone` is ignored and the driver wraps it instead.)

A typical log:

```
VMWT: guestinfo.oc4vm.timeout = 2
VMWT: Wrapped OpenCore interface (revision 9)
…
VMWT: Picker timeout 5 -> 2 from guestinfo.oc4vm.timeout
```

## VmwareMouse

Gives the OpenCanopy picker VMware's absolute mouse: the host pointer moves straight
onto the picker without clicking into the VM first, at the same position, with no
drift and no Ctrl+Alt to get it back. Clicking an entry boots it.

**Install:** copy `VmwareMouse.efi` to `EFI/OC/Drivers/` and add it to
`UEFI > Drivers` (`LoadEarly=false`, any order). It has no settings and reads no
`guestinfo` keys.

**How it works:** it uses the same backdoor commands as VMware Tools and the Linux
kernel's `vmmouse` driver (`ABSPOINTER_COMMAND`, `ABSPOINTER_STATUS`,
`ABSPOINTER_DATA`) and publishes them as `EFI_ABSOLUTE_POINTER_PROTOCOL`.
OpenCanopy reads absolute pointers itself (it polls every 10 ms), so nothing in
OpenCore needs changing. The driver also connects its device to the firmware's
console splitter, for picker setups that use the console's combined pointer.

- **At load** it checks that the vmmouse device answers with its version id, then
  switches it off again.
- **On first use** (OpenCanopy's first poll) it switches the device into absolute
  mode. Clicks made before the picker appeared are never replayed.
- **At ExitBootServices**, i.e. as macOS (or any OS) starts, it switches the
  device off, so VMware hands the pointer back to the OS's own USB or PS/2 mouse.
- Motion between two polls is merged, but every press and release is handed out on
  its own poll, so a quick click is never lost. Left button = `TouchActive`, right
  button = `AltActive`; the middle button and wheel are ignored.
- If the device reports an error (e.g. its queue overflowed), the driver restarts
  it, as the Linux driver does.
- **PS/2 duplicates:** in absolute mode VMware still sends a PS/2 packet for each
  event, to raise the mouse interrupt, and the packet carries the buttons and
  motion. The firmware's PS/2 mouse driver turns that into a second pointer, so
  OpenCanopy would see every click twice, which its DEBUG build stops on
  (`ASSERT [OpenCanopy] InputSimAbsPtr.c(152): Context->LockedBy == PointerLockedSimple`),
  and the cursor would drift on its own. As the Linux psmouse driver does in
  vmmouse mode, VmwareMouse ignores the PS/2 mouse as soon as vmmouse has data.
  VMware's firmware puts that pointer on the PS/2 controller's node,
  `Acpi(PNP0303,0x1)`, so any pointer under a `PNP03xx` or `PNP0Fxx` node counts.
  The driver hooks it when it appears, while OpenCore connects drivers. Until
  vmmouse has data the PS/2 mouse works as before, so nothing is lost if VMware
  never routes the pointer to vmmouse. A button OpenCanopy last saw held is
  released first, and the PS/2 mouse gets its own handler back at
  ExitBootServices. Other mice (USB) are left alone.

**Requirements:** the VM needs VMware's PS/2 vmmouse device, which is on by
default (`vmmouse.present`). If the log says
`VMMS: no vmmouse device ... is vmmouse.present FALSE?`, add
`vmmouse.present = "TRUE"` to the `.vmx`. On anything that isn't VMware, the
driver logs `VMMS: no VMware backdoor - nothing to do` and does nothing.

**Screen edge:** the device reports 0 to 0xFFFF, but the driver declares its
range as 0 to 0x10000. OpenCanopy maps the declared maximum onto the screen width
itself, which is one pixel past the edge, and its DEBUG build stops there on
`ASSERT ... PointerPos.Pos.X < DrawContext->Screen.Width`. With 0x10000, the far
edge lands on the last pixel.

**Keyboard:** there's no VMware keyboard protocol to implement. Neither
open-vm-tools nor the Linux kernel has one: the guest keyboard is plain emulated
PS/2 or USB HID, which the firmware already drives.

A typical log; the `pointer` lines list every pointer the firmware has, as each
appears:

```
VMMS: absolute pointer installed (connect - Success)
VMMS: pointer (no device path)
…
VMMS: pointer PciRoot(0x0)/Pci(0x7,0x0)/Acpi(PNP0303,0x1) - PS/2 mouse, ignored while vmmouse is active
```

Nothing is logged once the picker runs: OpenCanopy reads the pointer from a
timer, and a message from there would cut into a line OpenCore is writing.

## Building

```
./build.sh                      # X64 + IA32, DEBUG + RELEASE, then host tests
./build.sh -a X64 -b RELEASE    # subset
./build.sh -t CLANGDWARF        # another toolchain
./build.sh --clean
```

On the first run, `build.sh` clones the pinned upstream EDK II tag
(`edk2-stable202511`) into `.edk2/`. It fetches only the three submodules MdePkg and
BaseTools need, builds BaseTools, and then builds this package out of tree with:

```
WORKSPACE=<repo>  PACKAGES_PATH=<repo>:<repo>/.edk2  build -p VmwareNvramPkg/VmwareNvramPkg.dsc
```

Output goes to `dist/VmwareDrivers-<git describe>-<TARGET>.zip`, containing
`X64/` and `IA32/` copies of `VmwareNvram.efi` and `VmwareTimeout.efi`, this README
and the licence.

To test VmwareTimeout in QEMU/OVMF, where there's no VMware backdoor, build it with
a fixed value: `build … -D VMWT_TEST_TIMEOUT=2`. The driver then logs
`VMWT: TEST BUILD - using fixed timeout 2` and skips the VMX. Don't ship that build.

| Variable    | Meaning                                                        |
|-------------|----------------------------------------------------------------|
| `EDK2_DIR`  | Use an existing EDK II checkout instead of `.edk2/`              |
| `EDK2_TAG`  | Tag or branch to clone (default `edk2-stable202511`)           |
| `CLANG_BIN` | LLVM bin directory, with trailing `/`, for `CLANG*` toolchains |

Prerequisites:

- **Linux / WSL:** `build-essential nasm uuid-dev python3 zip`. Default toolchain
  `GCC`. For `CLANGDWARF`, also install `clang lld llvm`.
- **macOS (Intel or Apple Silicon):** `brew install nasm llvm lld`. The default
  toolchain is `CLANGDWARF`, using Homebrew LLVM, because Apple's clang and linker
  can't produce UEFI images. `build.sh` finds Homebrew LLVM automatically.

### Layout

```
VmwareNvramPkg/
  VmwareNvramPkg.dec / .dsc
  Drivers/VmwareNvram/         NVRAM driver: entry enumeration, aliases, value decoders
  Drivers/VmwareTimeout/       picker timeout driver: wraps OpenCore's interface protocol
  Drivers/VmwareMouse/         vmmouse absolute pointer -> EFI_ABSOLUTE_POINTER_PROTOCOL
  Library/VmwareRpcLib/        backdoor (NASM) and RPCI guestinfo client, shared
  Library/OcLogDebugLib/       DebugLib -> OpenCore OC_LOG_PROTOCOL (ConOut fallback)
  Include/Protocol/OcLog.h     minimal consumer view of OC_LOG_PROTOCOL
  Include/Protocol/OcInterface.h  minimal view of OC_INTERFACE_PROTOCOL + picker-context prefix
Tests/                         host tests, linked against real EDK II BaseLib/PrintLib
  vm/                          VMX test set + validate/cleanup scripts for a macOS guest
build.sh
```

The DSC uses OpenCore's logging policy: RELEASE prints `DEBUG_ERROR` and
`DEBUG_WARN`, and DEBUG adds `DEBUG_INFO` and asserts. Upstream's default
`PcdDebugPropertyMask` is 0, which would compile out every message.

## Tests

`Tests/` builds four test programs natively on the host, with ASan and UBSan,
against the real EDK II `BaseLib` and `BasePrintLib` sources:

- `TestVmwareNvram` covers the value, id and attribute parsers, and the
  revpatch editing behind the cloak alias.
- `TestEnumeration` runs the real driver entry point against a fake guestinfo
  store and a fake `gRT` variable store. It loads the full 47-entry VMX test set
  from `Tests/vm/vmnv-test.vmx` and checks the final NVRAM contents, that an unchanged second boot writes
  nothing, the volatile, attribute-change and delete paths, one-line entries
  (sub-keys ignored, `:` and `=` in the data, malformed specs), that gaps of up
  to 15 indexes are skipped and 16 end the list, that a transport error stops
  processing, and all three aliases (precedence, invalid values, and for cloak:
  missing revpatch, kept flags and attributes, repeat boots).

- `TestTimeout` runs the real VmwareTimeout code against a fake handle database
  (install, reinstall, protocol notifications, load options), a fake OpenCanopy
  that refuses to load if an interface exists, as the real one does, and a fake
  OpenCore that checks the revision and calls `PopulateContext`. It covers both
  load orders, an unknown revision, missing or invalid values, `--standalone`, and
  that no other picker field is touched.

- `TestMouse` runs the real VmwareMouse code against a fake vmmouse device
  modelled on QEMU's emulation (queue, version word, disable clearing the queue,
  overflow) and fake boot services. It covers the probe (not VMware, no device,
  wrong id), switching to absolute mode only on first use, merged motion, clicks,
  drags and double clicks split across polls, right button, relative packets,
  clamping, the 255-packet cap, restart after errors, Reset, TPL handling,
  WaitForInput, the ExitBootServices hand-back, and boot-service failures. Fake
  firmware mice (VMware's PS/2 path `Acpi(PNP0303,0x1)`, USB, and a
  console-splitter-style aggregate) check that only the PS/2 mouse is silenced,
  whether it exists at load or appears later, only once vmmouse has data
  (including a PS/2 packet read before its vmmouse packet), that PS/2 motion never
  leaks, that a click arriving on both paths reaches the consumer once, that the
  PS/2 mouse comes back when vmmouse fails and at ExitBootServices, and that
  nothing is logged from timer context.

Only the RPC layer, boot services, and the memory, allocation and debug functions
are shimmed.

```
make -C Tests EDK2_DIR=../.edk2 run        # SANITIZE=0 to disable sanitizers
```

`build.sh` runs this after the firmware build, and CI runs it on every push.

### In-VM tests

`Tests/vm/` has the same test set as a `.vmx` fragment, plus `vmnv-validate.sh`
and `vmnv-cleanup.sh` to run in a macOS guest. See `Tests/vm/README.md` for the
procedure.
