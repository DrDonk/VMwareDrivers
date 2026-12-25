/** @file
  VMware guestinfo NVRAM driver - internal definitions.

  Copyright (C) 2026-2027, David Parsons. All rights reserved.<BR>
  SPDX-License-Identifier: BSD-3-Clause
**/

#ifndef VMWARE_NVRAM_INTERNAL_H
#define VMWARE_NVRAM_INTERNAL_H

#include <Uefi.h>
#include <Library/VmwareRpcLib.h>

//
// guestinfo key layout (all keys are read through the RPCI "info-get" command):
//
//   guestinfo.oc4vm.nvram.<N>        = "<GUID>:<VariableName>"   (required)
//   guestinfo.oc4vm.nvram.<N>.type   = "<type>"                  (optional, default "string")
//   guestinfo.oc4vm.nvram.<N>.value  = "<encoded value>"         (required unless type is "delete")
//   guestinfo.oc4vm.nvram.<N>.attr   = "nv" | "volatile" | <int> (optional, default "nv")
//
// One-line form, in the base key's value (sub-keys are then not read):
//
//   guestinfo.oc4vm.nvram.<N>        = "<GUID>:<Name>=<type>[,<attr>]:<data>"
//
//   e.g. "7C436110-AB2A-4BBB-A880-FE41995C9F82:boot-args=string:-v"
//        "7C436110-AB2A-4BBB-A880-FE41995C9F82:x=ascii,volatile:hello"
//        "4D1FDA02-38C7-4A6A-9CC6-4BCCA8B30102:rtc-blacklist=delete:"
//
// The GUID is fixed-width, the name runs to the first '=', the type spec to
// the next ':', and everything after that is data (so data may contain ':'
// and '='). An empty type means "string".
//
// <N> starts at 0. Gaps are allowed: enumeration stops after
// VMWNV_MAX_GAP consecutive missing indexes.
//
// Aliases (one-line shorthand for common variables, Apple boot GUID
// 7C436110-AB2A-4BBB-A880-FE41995C9F82, default attributes):
//
//   guestinfo.oc4vm.boot-args          = "<boot-args>"   same as type "string"
//   guestinfo.oc4vm.csr-active-config  = "0x<number>"    same as type "uint32", 0x required
//   guestinfo.oc4vm.cloak              = "true"|"false"  adds/removes "novmm" in
//                                        4D1FDA02-...:revpatch (RestrictEvents)
//
// A valid alias takes precedence: indexed entries for that variable are
// skipped. An invalid alias is logged and ignored.
//
#define VMWNV_KEY_PREFIX         "guestinfo.oc4vm.nvram."
#define VMWNV_BOOT_ARGS_ALIAS    "guestinfo.oc4vm.boot-args"
#define VMWNV_CSR_ALIAS          "guestinfo.oc4vm.csr-active-config"
#define VMWNV_CLOAK_ALIAS        "guestinfo.oc4vm.cloak"

///
/// RestrictEvents revpatch: value used when the variable doesn't exist yet,
/// and the flag the cloak alias toggles.
///
#define VMWNV_REVPATCH_DEFAULT   "sbvmm,asset"
#define VMWNV_CLOAK_FLAG         "novmm"

///
/// CSR_VALID_FLAGS from XNU bsd/sys/csr.h; used only to warn about values that
/// look like byte strings pasted with a 0x prefix.
///
#define VMWNV_CSR_VALID_FLAGS    0x1FFFU
#define VMWNV_MAX_ENTRIES   1024U
#define VMWNV_MAX_GAP       16U
#define VMWNV_MAX_KEY_SIZE  VMW_RPC_MAX_KEY_SIZE

///
/// Attribute sets accepted from the VMX.
///
#define VMWNV_ATTR_VOLATILE  (EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS)
#define VMWNV_ATTR_NV        (VMWNV_ATTR_VOLATILE | EFI_VARIABLE_NON_VOLATILE)
#define VMWNV_ATTR_DEFAULT   VMWNV_ATTR_NV

//
// ---------------------------------------------------------------------------
// Value decoding (pure, host-testable)
// ---------------------------------------------------------------------------
//

typedef enum {
  VmwNvTypeInvalid = 0,
  VmwNvTypeString,          ///< ASCII + NUL terminator, same as OC plist <string>.
  VmwNvTypeAscii,           ///< ASCII, no terminator, same as macOS `nvram name=value`.
  VmwNvTypePercent,         ///< ASCII with %XX escapes, no terminator, same as `nvram -p` output.
  VmwNvTypeUtf16,           ///< UCS-2 + NUL terminator (UEFI-style strings).
  VmwNvTypeHex,             ///< Hex bytes, same as OC plist <data> shown as hex.
  VmwNvTypeBase64,          ///< Base64, same as the body of an OC plist <data> element.
  VmwNvTypeInteger,         ///< 32-bit little endian, same as OC plist <integer>.
  VmwNvTypeUint8,
  VmwNvTypeUint16,
  VmwNvTypeUint32,
  VmwNvTypeUint64,
  VmwNvTypeBool,            ///< 1 byte, same as OC plist <true/>/<false/>.
  VmwNvTypeDelete           ///< Remove the variable; value ignored.
} VMW_NV_TYPE;

/**
  Map a type name (case-insensitive) to VMW_NV_TYPE. NULL means default ("string").
**/
VMW_NV_TYPE
VmwNvParseType (
  IN CONST CHAR8  *TypeName  OPTIONAL
  );

/**
  Decode an encoded value into raw variable bytes.

  @param[in]   Type      Value type (not VmwNvTypeDelete / VmwNvTypeInvalid).
  @param[in]   Encoded   NUL-terminated encoded value.
  @param[out]  Data      Pool-allocated decoded bytes (never NULL on success). Caller frees.
  @param[out]  DataSize  Decoded size in bytes (may be 0 for empty ascii/hex/base64).

  @retval EFI_SUCCESS            Decoded.
  @retval EFI_INVALID_PARAMETER  Malformed value for the given type.
  @retval EFI_OUT_OF_RESOURCES   Allocation failed.
**/
EFI_STATUS
VmwNvDecodeValue (
  IN  VMW_NV_TYPE  Type,
  IN  CONST CHAR8  *Encoded,
  OUT VOID         **Data,
  OUT UINTN        *DataSize
  );

/**
  Parse "<GUID>:<Name>" into a GUID and a pool-allocated CHAR16 name.
**/
EFI_STATUS
VmwNvParseVariableId (
  IN  CONST CHAR8  *Id,
  OUT EFI_GUID     *Guid,
  OUT CHAR16       **Name
  );

/**
  Parse the optional .attr value. NULL means default.
**/
EFI_STATUS
VmwNvParseAttributes (
  IN  CONST CHAR8  *AttrString  OPTIONAL,
  OUT UINT32       *Attributes
  );

/**
  Strictly parse a 32-bit number written as "0x" plus 1-8 hex digits
  (surrounding whitespace allowed). Decimal and unprefixed hex are refused so
  little-endian byte strings like "6f000000" can't be misread as numbers.
**/
BOOLEAN
VmwNvParseHexNumber32 (
  IN  CONST CHAR8  *String,
  OUT UINT32       *Value
  );

/**
  If String looks like 4 little-endian bytes (hex such as "6f000000" or
  "6F 00 00 00", or base64 such as "EAAAAA=="), return the number they encode.
  Used only to suggest the right value in an error message.
**/
BOOLEAN
VmwNvGuessLeBytes32 (
  IN  CONST CHAR8  *String,
  OUT UINT32       *Value
  );

/**
  TRUE if a base key value uses the one-line form (a '=' after "<GUID>:").
**/
BOOLEAN
VmwNvIsCompactEntry (
  IN CONST CHAR8  *Entry
  );

/**
  Split a one-line entry "<GUID>:<Name>=<type>[,<attr>]:<data>".

  @param[out]  Id          "<GUID>:<Name>", pool-allocated.
  @param[out]  TypeName    Type, trimmed; NULL if empty (means "string").
  @param[out]  AttrString  Attributes, trimmed; NULL if there's no ','.
  @param[out]  Value       Data after the ':', unmodified; NULL if there's no ':'.

  All outputs are pool-allocated (or NULL); the caller frees them.

  @retval EFI_SUCCESS            Split.
  @retval EFI_INVALID_PARAMETER  Not a one-line entry.
  @retval EFI_OUT_OF_RESOURCES   Allocation failed.
**/
EFI_STATUS
VmwNvSplitCompactEntry (
  IN  CONST CHAR8  *Entry,
  OUT CHAR8        **Id,
  OUT CHAR8        **TypeName,
  OUT CHAR8        **AttrString,
  OUT CHAR8        **Value
  );

/**
  Build the new revpatch value for the cloak alias.

  Current is split at ','; every item equal to "novmm" (ignoring surrounding
  spaces) is dropped and the others are kept exactly as they are. With Cloak
  set, "novmm" is then appended. A missing or empty Current starts from
  VMWNV_REVPATCH_DEFAULT. Trailing NUL bytes in Current are kept, so a value
  written as a NUL-terminated string stays one.

  @param[in]   Current      Existing variable bytes, or NULL if absent.
  @param[in]   CurrentSize  Size of Current in bytes.
  @param[in]   Cloak        TRUE to add "novmm", FALSE to remove it.
  @param[out]  Result       Pool-allocated new value, always followed by an
                            extra NUL not counted in ResultSize. Caller frees.
  @param[out]  ResultSize   Size of the new value in bytes; 0 if nothing is left.

  @retval EFI_SUCCESS           Built.
  @retval EFI_OUT_OF_RESOURCES  Allocation failed.
**/
EFI_STATUS
VmwNvCloakRevpatch (
  IN  CONST CHAR8  *Current  OPTIONAL,
  IN  UINTN        CurrentSize,
  IN  BOOLEAN      Cloak,
  OUT CHAR8        **Result,
  OUT UINTN        *ResultSize
  );

#endif // VMWARE_NVRAM_INTERNAL_H
