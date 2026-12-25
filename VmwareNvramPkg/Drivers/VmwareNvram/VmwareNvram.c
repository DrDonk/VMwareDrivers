/** @file
  Populate NVRAM from VMware guestinfo keys in the VMX file.

  Reads guestinfo.oc4vm.nvram.<N>[.type|.value|.attr] through the VMware backdoor
  RPCI "info-get" command and writes the decoded values to NVRAM. OpenCore
  applies its own NVRAM section before loading drivers, so values from the VMX
  take precedence over config.plist NVRAM > Add and survive NVRAM > Delete.

  Example .vmx:

    guestinfo.oc4vm.nvram.0       = "7C436110-AB2A-4BBB-A880-FE41995C9F82:boot-args"
    guestinfo.oc4vm.nvram.0.type  = "ascii"
    guestinfo.oc4vm.nvram.0.value = "-v keepsyms=1"
    guestinfo.oc4vm.nvram.1       = "7C436110-AB2A-4BBB-A880-FE41995C9F82:csr-active-config"
    guestinfo.oc4vm.nvram.1.type  = "hex"
    guestinfo.oc4vm.nvram.1.value = "67000000"

  Aliases (see VmwareNvramInternal.h): guestinfo.oc4vm.boot-args,
  guestinfo.oc4vm.csr-active-config and guestinfo.oc4vm.cloak.

  Copyright (C) 2026-2027, David Parsons. All rights reserved.<BR>
  SPDX-License-Identifier: BSD-3-Clause
**/

#include "VmwareNvramInternal.h"

#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>

//
// Apple boot variable GUID (7C436110-AB2A-4BBB-A880-FE41995C9F82): boot-args,
// csr-active-config.
//
STATIC EFI_GUID  mAppleBootVariableGuid = {
  0x7C436110, 0xAB2A, 0x4BBB, { 0xA8, 0x80, 0xFE, 0x41, 0x99, 0x5C, 0x9F, 0x82 }
};

//
// OpenCore vendor GUID (4D1FDA02-38C7-4A6A-9CC6-4BCCA8B30102): revpatch, read
// by the RestrictEvents Lilu plugin.
//
STATIC EFI_GUID  mOcVendorVariableGuid = {
  0x4D1FDA02, 0x38C7, 0x4A6A, { 0x9C, 0xC6, 0x4B, 0xCC, 0xA8, 0xB3, 0x01, 0x02 }
};

typedef enum {
  VmwNvAliasDecode,         ///< value decoded with Type, written as is
  VmwNvAliasHexNumber32,    ///< "0x" number stored as 4 little-endian bytes
  VmwNvAliasCloak           ///< bool; toggles "novmm" in the existing value
} VMWNV_ALIAS_KIND;

//
// Aliases: one guestinfo key that stands for a whole indexed entry.
//
typedef struct {
  CONST CHAR8         *Key;   ///< guestinfo key
  EFI_GUID            *Guid;
  CONST CHAR16        *Name;
  VMWNV_ALIAS_KIND    Kind;
  VMW_NV_TYPE         Type;   ///< how the value is decoded (VmwNvAliasDecode)
  //
  // Filled in at run time:
  //
  BOOLEAN             Active; ///< present and valid: overrides indexed entries
  VOID                *Data;
  UINTN               DataSize;
} VMWNV_ALIAS;

STATIC VMWNV_ALIAS  mAliases[] = {
  { VMWNV_BOOT_ARGS_ALIAS, &mAppleBootVariableGuid, L"boot-args",         VmwNvAliasDecode,      VmwNvTypeString },
  { VMWNV_CSR_ALIAS,       &mAppleBootVariableGuid, L"csr-active-config", VmwNvAliasHexNumber32, VmwNvTypeUint32 },
  { VMWNV_CLOAK_ALIAS,     &mOcVendorVariableGuid,  L"revpatch",          VmwNvAliasCloak,       VmwNvTypeBool   },
};

typedef struct {
  UINT32    Entries;        ///< base keys found
  UINT32    Written;
  UINT32    Unchanged;
  UINT32    Deleted;
  UINT32    Failed;
} VMWNV_STATS;

/**
  Read an optional/required guestinfo sub-key "guestinfo.oc4vm.nvram.<Index><Suffix>".
**/
STATIC
EFI_STATUS
VmwNvGetEntryKey (
  IN OUT VMW_RPC_CHANNEL  *Channel,
  IN     UINT32           Index,
  IN     CONST CHAR8      *Suffix,
  OUT    CHAR8            **Value
  )
{
  CHAR8  Key[VMWNV_MAX_KEY_SIZE];

  AsciiSPrint (Key, sizeof (Key), "%a%u%a", VMWNV_KEY_PREFIX, Index, Suffix);
  return VmwGuestInfoGet (Channel, Key, Value);
}

/**
  Fetch an existing variable. Returns EFI_NOT_FOUND if absent.
**/
STATIC
EFI_STATUS
VmwNvGetExisting (
  IN  CHAR16    *Name,
  IN  EFI_GUID  *Guid,
  OUT VOID      **Data,
  OUT UINTN     *DataSize,
  OUT UINT32    *Attributes
  )
{
  EFI_STATUS  Status;
  UINTN       Size;
  VOID        *Buffer;

  *Data = NULL;
  Size  = 0;

  Status = gRT->GetVariable (Name, Guid, NULL, &Size, NULL);
  if (Status != EFI_BUFFER_TOO_SMALL) {
    return (Status == EFI_SUCCESS) ? EFI_SUCCESS : EFI_NOT_FOUND;
  }

  Buffer = AllocatePool (Size);
  if (Buffer == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Status = gRT->GetVariable (Name, Guid, Attributes, &Size, Buffer);
  if (EFI_ERROR (Status)) {
    FreePool (Buffer);
    return Status;
  }

  *Data     = Buffer;
  *DataSize = Size;
  return EFI_SUCCESS;
}

STATIC
VOID
VmwNvApply (
  IN     CHAR16       *Name,
  IN     EFI_GUID     *Guid,
  IN     BOOLEAN      Delete,
  IN     UINT32       Attributes,
  IN     VOID         *Data,
  IN     UINTN        DataSize,
  IN OUT VMWNV_STATS  *Stats
  )
{
  EFI_STATUS  Status;
  VOID        *OldData;
  UINTN       OldSize;
  UINT32      OldAttributes;
  BOOLEAN     Exists;

  OldData       = NULL;
  OldSize       = 0;
  OldAttributes = 0;
  Status        = VmwNvGetExisting (Name, Guid, &OldData, &OldSize, &OldAttributes);
  Exists        = !EFI_ERROR (Status);

  if (Delete) {
    if (Exists) {
      Status = gRT->SetVariable (Name, Guid, 0, 0, NULL);
      DEBUG ((DEBUG_INFO, "VMNV: Delete %g:%s - %r\n", Guid, Name, Status));
      if (EFI_ERROR (Status)) {
        ++Stats->Failed;
      } else {
        ++Stats->Deleted;
      }
    } else {
      DEBUG ((DEBUG_INFO, "VMNV: Delete %g:%s - not present\n", Guid, Name));
    }

    if (OldData != NULL) {
      FreePool (OldData);
    }

    return;
  }

  //
  // Skip identical rewrites so NV variables are not rewritten on every boot.
  //
  if (  Exists
     && (OldAttributes == Attributes)
     && (OldSize == DataSize)
     && ((DataSize == 0) || (CompareMem (OldData, Data, DataSize) == 0)))
  {
    DEBUG ((DEBUG_INFO, "VMNV: %g:%s unchanged\n", Guid, Name));
    ++Stats->Unchanged;
    FreePool (OldData);
    return;
  }

  if (OldData != NULL) {
    FreePool (OldData);
  }

  //
  // SetVariable refuses to change attributes of an existing variable, so the
  // old copy must go first. This is also what makes "volatile" override an
  // NV copy left behind in the VM's .nvram file.
  //
  if (Exists) {
    Status = gRT->SetVariable (Name, Guid, 0, 0, NULL);
    if (EFI_ERROR (Status)) {
      DEBUG ((DEBUG_WARN, "VMNV: Failed to delete old %g:%s - %r\n", Guid, Name, Status));
    }
  }

  Status = gRT->SetVariable (Name, Guid, Attributes, DataSize, Data);
  DEBUG ((
    EFI_ERROR (Status) ? DEBUG_WARN : DEBUG_INFO,
    "VMNV: Set %g:%s (%u bytes, attr %x) - %r\n",
    Guid,
    Name,
    (UINT32)DataSize,
    Attributes,
    Status
    ));

  if (EFI_ERROR (Status)) {
    ++Stats->Failed;
  } else {
    ++Stats->Written;
  }
}

/**
  Log a 32-bit alias as number, bytes and base64, so it can be compared with
  csrutil, `nvram` output and config.plist <data> without converting by hand.
**/
STATIC
VOID
VmwNvLogNumber32 (
  IN CONST VMWNV_ALIAS  *Alias
  )
{
  CONST UINT8  *Bytes;
  CHAR8        Base64[12];
  UINTN        Base64Size;

  Bytes      = Alias->Data;
  Base64Size = sizeof (Base64);
  if (RETURN_ERROR (Base64Encode (Bytes, 4, Base64, &Base64Size))) {
    Base64[0] = '\0';
  }

  DEBUG ((
    DEBUG_INFO,
    "VMNV: %s from %a = 0x%08x (bytes %02x%02x%02x%02x, base64 %a)\n",
    Alias->Name,
    Alias->Key,
    ReadUnaligned32 ((CONST UINT32 *)Bytes),
    Bytes[0],
    Bytes[1],
    Bytes[2],
    Bytes[3],
    Base64
    ));
}

/**
  Apply guestinfo.oc4vm.cloak: add or remove "novmm" in the current revpatch
  value (from config.plist NVRAM > Add or an earlier boot), keeping its other
  flags and its attributes. Starts from VMWNV_REVPATCH_DEFAULT if revpatch is
  missing or empty.
**/
STATIC
VOID
VmwNvApplyCloak (
  IN     CONST VMWNV_ALIAS  *Alias,
  IN OUT VMWNV_STATS        *Stats
  )
{
  EFI_STATUS  Status;
  BOOLEAN     Cloak;
  VOID        *OldData;
  UINTN       OldSize;
  UINT32      Attributes;
  CHAR8       *Old;
  CHAR8       *New;
  UINTN       NewSize;

  Cloak      = *(CONST UINT8 *)Alias->Data != 0;
  OldData    = NULL;
  OldSize    = 0;
  Attributes = VMWNV_ATTR_DEFAULT;
  Status     = VmwNvGetExisting ((CHAR16 *)Alias->Name, Alias->Guid, &OldData, &OldSize, &Attributes);
  if (EFI_ERROR (Status)) {
    OldData    = NULL;
    OldSize    = 0;
    Attributes = VMWNV_ATTR_DEFAULT;
  }

  Status = VmwNvCloakRevpatch (OldData, OldSize, Cloak, &New, &NewSize);
  if (EFI_ERROR (Status)) {
    ++Stats->Failed;
    if (OldData != NULL) {
      FreePool (OldData);
    }

    return;
  }

  //
  // NUL-terminated copy of the old value for the log line.
  //
  Old = AllocateZeroPool (OldSize + 1);
  if (Old != NULL) {
    if (OldData != NULL) {
      CopyMem (Old, OldData, OldSize);
    }

    DEBUG ((
      DEBUG_INFO,
      "VMNV: %s from %a = %a: \"%a\"%a -> \"%a\"\n",
      Alias->Name,
      Alias->Key,
      Cloak ? "true" : "false",
      Old,
      (OldData == NULL) ? " (not set)" : "",
      New
      ));
    FreePool (Old);
  }

  if (OldData != NULL) {
    FreePool (OldData);
  }

  //
  // Removing "novmm" from a value that held nothing else leaves nothing:
  // delete the variable instead of writing an empty one.
  //
  VmwNvApply ((CHAR16 *)Alias->Name, Alias->Guid, NewSize == 0, Attributes, New, NewSize, Stats);
  FreePool (New);
}

/**
  Read one alias key and decode it. A missing key leaves the alias inactive;
  an invalid value is logged, counted as failed, and also leaves it inactive
  so any indexed entry for the variable still applies.
**/
STATIC
VOID
VmwNvLoadAlias (
  IN OUT VMW_RPC_CHANNEL  *Channel,
  IN OUT VMWNV_ALIAS      *Alias,
  IN OUT VMWNV_STATS      *Stats
  )
{
  EFI_STATUS  Status;
  CHAR8       *Value;

  Alias->Active   = FALSE;
  Alias->Data     = NULL;
  Alias->DataSize = 0;

  Value  = NULL;
  Status = VmwGuestInfoGet (Channel, Alias->Key, &Value);
  if (Status == EFI_NOT_FOUND) {
    return;
  }

  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_WARN, "VMNV: Reading %a failed - %r\n", Alias->Key, Status));
    return;
  }

  if (Alias->Kind == VmwNvAliasHexNumber32) {
    UINT32  Number;
    UINT32  Guess;

    if (VmwNvParseHexNumber32 (Value, &Number)) {
      Alias->Data     = AllocateCopyPool (sizeof (Number), &Number);   // little endian
      Alias->DataSize = sizeof (Number);
      Status          = (Alias->Data != NULL) ? EFI_SUCCESS : EFI_OUT_OF_RESOURCES;
      if ((Number & ~(UINT32)VMWNV_CSR_VALID_FLAGS) != 0) {
        //
        // Applied as written, but this is usually a byte string pasted with
        // a 0x prefix (e.g. 0x6f000000 for 0x6f).
        //
        DEBUG ((
          DEBUG_WARN,
          "VMNV: %a = 0x%x sets bits outside 0x%x; if those were little-endian bytes the value is 0x%x\n",
          Alias->Key,
          Number,
          VMWNV_CSR_VALID_FLAGS,
          SwapBytes32 (Number)
          ));
      }
    } else {
      Status = EFI_INVALID_PARAMETER;
      if (VmwNvGuessLeBytes32 (Value, &Guess)) {
        DEBUG ((DEBUG_WARN, "VMNV: %a = \"%a\" looks like little-endian bytes; write \"0x%x\" - ignored\n", Alias->Key, Value, Guess));
      } else {
        DEBUG ((DEBUG_WARN, "VMNV: %a = \"%a\" must be a 0x number, e.g. \"0x67\" - ignored\n", Alias->Key, Value));
      }
    }
  } else {
    Status = VmwNvDecodeValue (Alias->Type, Value, &Alias->Data, &Alias->DataSize);
    if (EFI_ERROR (Status)) {
      if (Alias->Kind == VmwNvAliasCloak) {
        DEBUG ((DEBUG_WARN, "VMNV: %a = \"%a\" must be \"true\" or \"false\" - ignored\n", Alias->Key, Value));
      } else {
        DEBUG ((DEBUG_WARN, "VMNV: %a value \"%a\" is invalid - ignored\n", Alias->Key, Value));
      }
    }
  }

  if (EFI_ERROR (Status)) {
    ++Stats->Failed;
  } else {
    Alias->Active = TRUE;
  }

  FreePool (Value);
}

/**
  Process guestinfo.oc4vm.nvram.<Index>.

  @retval EFI_NOT_FOUND  No entry at this index - end of list.
  @retval other          Entry processed (successfully or not).
**/
STATIC
EFI_STATUS
VmwNvProcessEntry (
  IN OUT VMW_RPC_CHANNEL  *Channel,
  IN     UINT32           Index,

  IN OUT VMWNV_STATS      *Stats
  )
{
  EFI_STATUS   Status;
  CHAR8        *Id;
  CHAR8        *CompactId;
  CONST CHAR8  *IdText;
  BOOLEAN      Compact;
  CHAR8        *TypeName;
  CHAR8        *Value;
  CHAR8        *AttrString;
  EFI_GUID     Guid;
  CHAR16       *Name;
  VMW_NV_TYPE  Type;
  UINT32       Attributes;
  VOID         *Data;
  UINTN        DataSize;

  Id         = NULL;
  CompactId  = NULL;
  TypeName   = NULL;
  Value      = NULL;
  AttrString = NULL;
  Name       = NULL;
  Data       = NULL;
  DataSize   = 0;

  Status = VmwNvGetEntryKey (Channel, Index, "", &Id);
  if (EFI_ERROR (Status)) {
    return Status == EFI_NOT_FOUND ? EFI_NOT_FOUND : Status;
  }

  ++Stats->Entries;

  //
  // One-line form: "<GUID>:<Name>=<type>[,<attr>]:<data>" in the base key.
  // Type, attributes and data then come from it, and sub-keys aren't read.
  //
  IdText  = Id;
  Compact = VmwNvIsCompactEntry (Id);
  if (Compact) {
    Status = VmwNvSplitCompactEntry (Id, &CompactId, &TypeName, &AttrString, &Value);
    if (EFI_ERROR (Status)) {
      goto Fail;
    }

    IdText = CompactId;
  }

  Status = VmwNvParseVariableId (IdText, &Guid, &Name);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_WARN, "VMNV: Entry %u has invalid id \"%a\", expected GUID:Name\n", Index, Id));
    goto Fail;
  }

  //
  // An active alias takes precedence over indexed entries for its variable.
  //
  {
    UINTN  AliasIndex;

    for (AliasIndex = 0; AliasIndex < ARRAY_SIZE (mAliases); ++AliasIndex) {
      if (  mAliases[AliasIndex].Active
         && CompareGuid (&Guid, mAliases[AliasIndex].Guid)
         && (StrCmp (Name, mAliases[AliasIndex].Name) == 0))
      {
        DEBUG ((DEBUG_INFO, "VMNV: Entry %u (%s) overridden by %a\n", Index, Name, mAliases[AliasIndex].Key));
        Status = EFI_SUCCESS;
        goto Done;
      }
    }
  }

  //
  // .type and .attr are optional. A transport error is treated like "absent"
  // only for EFI_NOT_FOUND; anything else fails the entry.
  //
  if (!Compact) {
    Status = VmwNvGetEntryKey (Channel, Index, ".type", &TypeName);
    if (EFI_ERROR (Status) && (Status != EFI_NOT_FOUND)) {
      goto Fail;
    }
  }

  Type = VmwNvParseType (TypeName);
  if (Type == VmwNvTypeInvalid) {
    DEBUG ((DEBUG_WARN, "VMNV: Entry %u (%s) has unknown type \"%a\"\n", Index, Name, TypeName));
    Status = EFI_INVALID_PARAMETER;
    goto Fail;
  }

  if (!Compact) {
    Status = VmwNvGetEntryKey (Channel, Index, ".attr", &AttrString);
    if (EFI_ERROR (Status) && (Status != EFI_NOT_FOUND)) {
      goto Fail;
    }
  }

  Status = VmwNvParseAttributes (AttrString, &Attributes);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_WARN, "VMNV: Entry %u (%s) has invalid attr \"%a\"\n", Index, Name, AttrString));
    goto Fail;
  }

  if (Type != VmwNvTypeDelete) {
    if (!Compact) {
      Status = VmwNvGetEntryKey (Channel, Index, ".value", &Value);
      if (EFI_ERROR (Status)) {
        DEBUG ((DEBUG_WARN, "VMNV: Entry %u (%s) has no value - %r\n", Index, Name, Status));
        goto Fail;
      }
    } else if (Value == NULL) {
      DEBUG ((DEBUG_WARN, "VMNV: Entry %u (%s) has no ':' before the data\n", Index, Name));
      Status = EFI_INVALID_PARAMETER;
      goto Fail;
    }

    Status = VmwNvDecodeValue (Type, Value, &Data, &DataSize);
    if (EFI_ERROR (Status)) {
      DEBUG ((DEBUG_WARN, "VMNV: Entry %u (%s) value does not match type \"%a\"\n", Index, Name, TypeName));
      goto Fail;
    }

    if (DataSize == 0) {
      //
      // A zero-size SetVariable is a delete in UEFI. Refuse rather than surprise.
      //
      DEBUG ((DEBUG_WARN, "VMNV: Entry %u (%s) decodes to 0 bytes, use type \"delete\"\n", Index, Name));
      Status = EFI_INVALID_PARAMETER;
      goto Fail;
    }
  }

  VmwNvApply (Name, &Guid, Type == VmwNvTypeDelete, Attributes, Data, DataSize, Stats);
  Status = EFI_SUCCESS;
  goto Done;

Fail:
  ++Stats->Failed;
  //
  // Only a missing base key ends the list. A missing sub-key (e.g. .value)
  // is a bad entry, so it must not leak EFI_NOT_FOUND to the caller.
  //
  if (Status == EFI_NOT_FOUND) {
    Status = EFI_INVALID_PARAMETER;
  }

Done:
  if (Id != NULL) {
    FreePool (Id);
  }

  if (CompactId != NULL) {
    FreePool (CompactId);
  }

  if (TypeName != NULL) {
    FreePool (TypeName);
  }

  if (Value != NULL) {
    FreePool (Value);
  }

  if (AttrString != NULL) {
    FreePool (AttrString);
  }

  if (Name != NULL) {
    FreePool (Name);
  }

  if (Data != NULL) {
    FreePool (Data);
  }

  return Status;
}

EFI_STATUS
EFIAPI
UefiMain (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS       Status;
  VMW_RPC_CHANNEL  Channel;
  VMWNV_STATS      Stats;
  UINT32           Index;
  UINTN            AliasIndex;
  UINT32           Missing;

  //
  // Always return EFI_SUCCESS: OpenCore logs a failing driver entry point at
  // DEBUG_ERROR, and the default Misc > Security > HaltLevel (0x80000000)
  // then halts the boot. Problems are reported via our own DEBUG_WARN lines.
  //
  if (!VmwBackdoorIsPresent ()) {
    return EFI_SUCCESS;
  }

  Status = VmwRpcOpen (&Channel);
  if (EFI_ERROR (Status)) {
    return EFI_SUCCESS;
  }

  ZeroMem (&Stats, sizeof (Stats));

  //
  // Read and validate the aliases first, so indexed entries they override can
  // be skipped.
  //
  for (AliasIndex = 0; AliasIndex < ARRAY_SIZE (mAliases); ++AliasIndex) {
    VmwNvLoadAlias (&Channel, &mAliases[AliasIndex], &Stats);
  }

  //
  // Gaps are allowed: stop only after VMWNV_MAX_GAP missing indexes in a row.
  //
  Missing = 0;
  for (Index = 0; Index < VMWNV_MAX_ENTRIES; ++Index) {
    Status = VmwNvProcessEntry (&Channel, Index, &Stats);
    if (Status == EFI_NOT_FOUND) {
      if (++Missing >= VMWNV_MAX_GAP) {
        break;
      }

      continue;
    }

    Missing = 0;

    if ((Status == EFI_DEVICE_ERROR) || (Status == EFI_PROTOCOL_ERROR)) {
      DEBUG ((DEBUG_WARN, "VMNV: RPC channel failed at entry %u, stopping\n", Index));
      break;
    }
  }

  VmwRpcClose (&Channel);

  for (AliasIndex = 0; AliasIndex < ARRAY_SIZE (mAliases); ++AliasIndex) {
    VMWNV_ALIAS  *Alias;

    Alias = &mAliases[AliasIndex];
    if (Alias->Active) {
      if (Alias->Kind == VmwNvAliasCloak) {
        VmwNvApplyCloak (Alias, &Stats);
      } else {
        if (Alias->Kind == VmwNvAliasHexNumber32) {
          VmwNvLogNumber32 (Alias);
        } else {
          DEBUG ((DEBUG_INFO, "VMNV: %s from %a\n", Alias->Name, Alias->Key));
        }

        VmwNvApply ((CHAR16 *)Alias->Name, Alias->Guid, FALSE, VMWNV_ATTR_DEFAULT, Alias->Data, Alias->DataSize, &Stats);
      }

      FreePool (Alias->Data);
    }

    Alias->Active   = FALSE;
    Alias->Data     = NULL;
    Alias->DataSize = 0;
  }

  DEBUG ((
    DEBUG_INFO,
    "VMNV: %u entries - %u written, %u unchanged, %u deleted, %u failed\n",
    Stats.Entries,
    Stats.Written,
    Stats.Unchanged,
    Stats.Deleted,
    Stats.Failed
    ));

  return EFI_SUCCESS;
}
