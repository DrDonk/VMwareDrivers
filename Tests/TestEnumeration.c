/** @file
  Host test for VmwareNvram.c entry enumeration and variable writing.

  Runs the real UefiMain against a fake guestinfo store (stubbed RPC) and a
  fake gRT variable store, using the same 40-entry set as the VMX test lines.

  Copyright (C) 2026-2027, David Parsons. All rights reserved.<BR>
  SPDX-License-Identifier: BSD-3-Clause
**/

#include <Uefi.h>

#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/MemoryAllocationLib.h>

#include "VmwareNvramInternal.h"

#include <stdio.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

EFI_STATUS
EFIAPI
UefiMain (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  );

STATIC UINTN  mFailures = 0;
STATIC UINTN  mTests    = 0;

#define CHECK(Cond, ...)  do { ++mTests; if (!(Cond)) { ++mFailures; printf ("FAIL %s:%d: ", __FILE__, __LINE__); printf (__VA_ARGS__); printf ("\n"); } } while (0)

//
// ---------------------------------------------------------------------------
// Fake guestinfo (RPC) store
// ---------------------------------------------------------------------------
//

typedef struct {
  CONST CHAR8    *Key;     ///< without "guestinfo."
  CONST CHAR8    *Value;
} KV;

#define A  "7C436110-AB2A-4BBB-A880-FE41995C9F82"
#define O  "4D1FDA02-38C7-4A6A-9CC6-4BCCA8B30102"
#define C  "A1B2C3D4-0000-4000-8000-0000000000AA"

//
// The full test set is loaded from Tests/vm/vmnv-test.vmx - the same file
// used in the real VM - so the host test and the VM test cannot drift.
//
STATIC CONST CHAR8  *mVmxPath = "vm/vmnv-test.vmx";
STATIC KV           *mVmxTestSet = NULL;

/**
  Parse `guestinfo.<key> = "<value>"` lines. Supports # comments, VMware's
  |XX hex escapes in values, and stores keys without the "guestinfo." prefix.
**/
STATIC
KV *
LoadVmx (
  CONST CHAR8  *Path
  )
{
  FILE   *File;
  char   Line[1024];
  KV     *Set;
  UINTN  Count;
  char   *Walker;
  char   *Key;
  char   *KeyEnd;
  char   *Value;
  char   *Out;

  File = fopen (Path, "r");
  if (File == NULL) {
    printf ("FAIL cannot open %s\n", Path);
    return NULL;
  }

  Set   = calloc (512, sizeof (KV));
  Count = 0;
  while (fgets (Line, sizeof (Line), File) != NULL && Count < 511) {
    Walker = Line;
    while (*Walker == ' ' || *Walker == '\t') {
      ++Walker;
    }

    if (strncasecmp (Walker, "guestinfo.", 10) != 0) {
      continue;   // comments, blank lines, unrelated .vmx keys
    }

    Key    = Walker + 10;
    KeyEnd = Key;
    while (*KeyEnd != '\0' && *KeyEnd != ' ' && *KeyEnd != '\t' && *KeyEnd != '=') {
      ++KeyEnd;
    }

    Walker = strchr (KeyEnd, '=');
    Value  = (Walker != NULL) ? strchr (Walker, '"') : NULL;
    if (Value == NULL) {
      continue;
    }

    *KeyEnd = '\0';
    ++Value;
    for (Walker = Value, Out = Value; *Walker != '\0' && *Walker != '"'; ++Walker) {
      if ((Walker[0] == '|') && isxdigit ((unsigned char)Walker[1]) && isxdigit ((unsigned char)Walker[2])) {
        char  Hex[3] = { Walker[1], Walker[2], '\0' };
        *Out++  = (char)strtoul (Hex, NULL, 16);
        Walker += 2;
      } else {
        *Out++ = *Walker;
      }
    }

    *Out = '\0';
    Set[Count].Key   = strdup (Key);
    Set[Count].Value = strdup (Value);
    ++Count;
  }

  fclose (File);
  return Set;
}

STATIC CONST KV  *mKv            = NULL;
STATIC CONST CHAR8  *mFailKey    = NULL;   ///< key that returns EFI_DEVICE_ERROR
STATIC UINTN     mRpcCalls       = 0;

BOOLEAN
VmwBackdoorIsPresent (
  VOID
  )
{
  return TRUE;
}

EFI_STATUS
VmwRpcOpen (
  OUT VMW_RPC_CHANNEL  *Channel
  )
{
  ZeroMem (Channel, sizeof (*Channel));
  Channel->Open = TRUE;
  return EFI_SUCCESS;
}

VOID
VmwRpcClose (
  IN OUT VMW_RPC_CHANNEL  *Channel
  )
{
  Channel->Open = FALSE;
}

EFI_STATUS
VmwGuestInfoGet (
  IN OUT VMW_RPC_CHANNEL  *Channel,
  IN     CONST CHAR8      *Key,
  OUT    CHAR8            **Value
  )
{
  CONST KV  *Walker;

  ++mRpcCalls;
  *Value = NULL;
  if (strncmp (Key, "guestinfo.", 10) != 0) {
    return EFI_INVALID_PARAMETER;
  }

  Key += 10;
  if ((mFailKey != NULL) && (strcmp (Key, mFailKey) == 0)) {
    return EFI_DEVICE_ERROR;
  }

  for (Walker = mKv; Walker->Key != NULL; ++Walker) {
    if (strcasecmp (Walker->Key, Key) == 0) {   // VMX keys are case-insensitive
      *Value = AllocateCopyPool (strlen (Walker->Value) + 1, Walker->Value);
      return EFI_SUCCESS;
    }
  }

  return EFI_NOT_FOUND;
}

//
// ---------------------------------------------------------------------------
// Fake variable store (gRT)
// ---------------------------------------------------------------------------
//

#define MAX_VARS  64

typedef struct {
  BOOLEAN     Used;
  EFI_GUID    Guid;
  CHAR16      Name[64];
  UINT32      Attributes;
  UINT8       Data[64];
  UINTN       Size;
} FAKE_VAR;

STATIC FAKE_VAR  mVars[MAX_VARS];
STATIC UINTN     mSetCalls = 0;

STATIC
FAKE_VAR *
FindVar (
  CONST CHAR16    *Name,
  CONST EFI_GUID  *Guid
  )
{
  UINTN  Index;

  for (Index = 0; Index < MAX_VARS; ++Index) {
    if (mVars[Index].Used && CompareGuid (&mVars[Index].Guid, Guid) && (StrCmp (mVars[Index].Name, Name) == 0)) {
      return &mVars[Index];
    }
  }

  return NULL;
}

STATIC
EFI_STATUS
EFIAPI
FakeGetVariable (
  IN     CHAR16    *Name,
  IN     EFI_GUID  *Guid,
  OUT    UINT32    *Attributes OPTIONAL,
  IN OUT UINTN     *DataSize,
  OUT    VOID      *Data OPTIONAL
  )
{
  FAKE_VAR  *Var;

  Var = FindVar (Name, Guid);
  if (Var == NULL) {
    return EFI_NOT_FOUND;
  }

  if (*DataSize < Var->Size) {
    *DataSize = Var->Size;
    return EFI_BUFFER_TOO_SMALL;
  }

  if (Attributes != NULL) {
    *Attributes = Var->Attributes;
  }

  memcpy (Data, Var->Data, Var->Size);
  *DataSize = Var->Size;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
FakeSetVariable (
  IN CHAR16    *Name,
  IN EFI_GUID  *Guid,
  IN UINT32    Attributes,
  IN UINTN     DataSize,
  IN VOID      *Data
  )
{
  FAKE_VAR  *Var;
  UINTN     Index;

  ++mSetCalls;
  Var = FindVar (Name, Guid);

  if ((DataSize == 0) || (Attributes == 0)) {
    if (Var == NULL) {
      return EFI_NOT_FOUND;
    }

    Var->Used = FALSE;
    return EFI_SUCCESS;
  }

  //
  // Like real firmware: refuse to change attributes of an existing variable.
  //
  if ((Var != NULL) && (Var->Attributes != Attributes)) {
    return EFI_INVALID_PARAMETER;
  }

  if (Var == NULL) {
    for (Index = 0; Index < MAX_VARS && mVars[Index].Used; ++Index) {
    }

    if (Index == MAX_VARS) {
      return EFI_OUT_OF_RESOURCES;
    }

    Var = &mVars[Index];
    ZeroMem (Var, sizeof (*Var));
    Var->Used = TRUE;
    CopyMem (&Var->Guid, Guid, sizeof (*Guid));
    StrCpyS (Var->Name, ARRAY_SIZE (Var->Name), Name);
  }

  Var->Attributes = Attributes;
  Var->Size       = DataSize;
  memcpy (Var->Data, Data, DataSize);
  return EFI_SUCCESS;
}

STATIC EFI_RUNTIME_SERVICES  mFakeRt;
EFI_RUNTIME_SERVICES         *gRT = &mFakeRt;
EFI_BOOT_SERVICES            *gBS = NULL;

//
// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------
//

STATIC
VOID
ResetStore (
  VOID
  )
{
  ZeroMem (mVars, sizeof (mVars));
  mSetCalls = 0;
  mRpcCalls = 0;
}

STATIC
VOID
PutVar (
  CONST CHAR8  *Id,
  UINT32       Attributes,
  CONST VOID   *Data,
  UINTN        Size
  )
{
  EFI_GUID  Guid;
  CHAR16    *Name;

  VmwNvParseVariableId (Id, &Guid, &Name);
  FakeSetVariable (Name, &Guid, Attributes, Size, (VOID *)Data);
  FreePool (Name);
}

STATIC
FAKE_VAR *
GetVar (
  CONST CHAR8  *Id
  )
{
  EFI_GUID  Guid;
  CHAR16    *Name;
  FAKE_VAR  *Var;

  if (EFI_ERROR (VmwNvParseVariableId (Id, &Guid, &Name))) {
    return NULL;
  }

  Var = FindVar (Name, &Guid);
  FreePool (Name);
  return Var;
}

STATIC
VOID
ExpectVar (
  CONST CHAR8  *Id,
  UINT32       Attributes,
  CONST VOID   *Data,
  UINTN        Size
  )
{
  FAKE_VAR  *Var;

  Var = GetVar (Id);
  CHECK (Var != NULL, "%s missing", Id);
  if (Var != NULL) {
    CHECK (Var->Attributes == Attributes, "%s attr %x, expected %x", Id, Var->Attributes, Attributes);
    CHECK (Var->Size == Size && memcmp (Var->Data, Data, Size) == 0, "%s data mismatch (size %u, expected %u)", Id, (unsigned)Var->Size, (unsigned)Size);
  }
}

STATIC
UINTN
CountVars (
  VOID
  )
{
  UINTN  Index;
  UINTN  Count;

  for (Index = 0, Count = 0; Index < MAX_VARS; ++Index) {
    Count += mVars[Index].Used ? 1 : 0;
  }

  return Count;
}

//
// ---------------------------------------------------------------------------
// Tests
// ---------------------------------------------------------------------------
//

STATIC
VOID
TestFullSet (
  VOID
  )
{
  STATIC CONST UINT8  Utf16[] = { 'E', 0, 'N', 0, 0, 0 };
  UINTN               Index;
  STATIC CONST CHAR8  *Absent[] = {
    A ":vmnv-delete-me",   A ":vmnv-bad-type",   A ":vmnv-hex-odd",   A ":vmnv-hex-char",
    A ":vmnv-b64-bad",     A ":vmnv-pct-bad",    A ":vmnv-u8-over",   A ":vmnv-u32-neg",
    A ":vmnv-int-over",    A ":vmnv-bool-bad",   A ":vmnv-utf16-nonascii",
    A ":vmnv-ascii-empty", A ":vmnv-no-value",   A ":vmnv-attr-auth", A ":vmnv-attr-nobs",
    A ":vmnv-c-delete-me", A ":vmnv-c-bad",
  };

  ResetStore ();
  mKv = mVmxTestSet;
  CHECK (mKv != NULL, "loading %s", mVmxPath);
  if (mKv == NULL) {
    return;
  }

  {
    UINTN  Keys;
    for (Keys = 0; mKv[Keys].Key != NULL; ++Keys) {
    }

    CHECK (Keys == 124, "%s has %u guestinfo keys, expected 124", mVmxPath, (unsigned)Keys);
  }

  PutVar (A ":vmnv-delete-me", VMWNV_ATTR_NV, "x", 1);
  PutVar (A ":vmnv-c-delete-me", VMWNV_ATTR_NV, "x", 1);

  CHECK (UefiMain (NULL, NULL) == EFI_SUCCESS, "UefiMain status");

  ExpectVar (A ":vmnv-string", 7, "hello\0", 6);
  ExpectVar (A ":vmnv-ascii", 7, "hello", 5);
  ExpectVar (A ":vmnv-percent", 7, "\x01\x02" "abc%", 6);
  ExpectVar (A ":vmnv-utf16", 7, Utf16, sizeof (Utf16));
  ExpectVar (A ":vmnv-hex", 7, "\xDE\xAD\xBE\xEF", 4);
  ExpectVar (A ":vmnv-data", 7, "\x01\x02\x03\x04", 4);
  ExpectVar (A ":vmnv-base64", 7, "Hello", 5);
  ExpectVar (A ":vmnv-integer", 7, "\x67\0\0\0", 4);
  ExpectVar (A ":vmnv-integer-neg", 7, "\xFF\xFF\xFF\xFF", 4);
  ExpectVar (A ":vmnv-uint8", 7, "A", 1);
  ExpectVar (A ":vmnv-uint16", 7, "BA", 2);
  ExpectVar (A ":vmnv-uint32", 7, "ABCD", 4);
  ExpectVar (A ":vmnv-uint64", 7, "ABCDEFGH", 8);
  ExpectVar (A ":vmnv-bool-true", 7, "\x01", 1);
  ExpectVar (A ":vmnv-bool-off", 7, "\x00", 1);
  ExpectVar (A ":vmnv-default", 7, "default\0", 8);
  ExpectVar (A ":vmnv-hex-upper", 7, "\xCA\xFE", 2);
  ExpectVar (A ":vmnv-string-empty", 7, "\0", 1);
  ExpectVar (C ":vmnv-guid", 7, "custom-guid", 11);
  ExpectVar (A ":vmnv:colon", 7, "colon", 5);
  ExpectVar (A ":vmnv-volatile", 6, "volatile", 8);
  ExpectVar (A ":vmnv-attr-num", 7, "attr7", 5);
  ExpectVar (A ":vmnv-end", 7, "end", 3);   // proves enumeration ran past every bad entry

  // one-line entries, past the gap at 43
  ExpectVar (A ":vmnv-c-string", 7, "hello\0", 6);
  ExpectVar (A ":vmnv-c-hex", 6, "\xCA\xFE", 2);
  ExpectVar (A ":vmnv-c-ascii", 7, "a=b:c", 5);
  ExpectVar (A ":vmnv-c-uint32", 7, "ABCD", 4);
  ExpectVar (A ":vmnv-c-end", 7, "end", 3);

  for (Index = 0; Index < ARRAY_SIZE (Absent); ++Index) {
    CHECK (GetVar (Absent[Index]) == NULL, "%s should not exist", Absent[Index]);
  }

  CHECK (CountVars () == 28, "%u variables, expected 28", (unsigned)CountVars ());

  //
  // Second boot with identical NVRAM: nothing may be rewritten.
  //
  mSetCalls = 0;
  CHECK (UefiMain (NULL, NULL) == EFI_SUCCESS, "UefiMain status (2nd)");
  CHECK (mSetCalls == 0, "%u SetVariable calls on unchanged boot, expected 0", (unsigned)mSetCalls);

  //
  // Second boot after a reset: volatile variable gone, must be recreated (one write).
  //
  GetVar (A ":vmnv-volatile")->Used = FALSE;
  mSetCalls                         = 0;
  UefiMain (NULL, NULL);
  ExpectVar (A ":vmnv-volatile", 6, "volatile", 8);
  CHECK (mSetCalls == 1, "%u SetVariable calls after reset, expected 1", (unsigned)mSetCalls);
}

STATIC
VOID
TestAttributeChangeReplaces (
  VOID
  )
{
  STATIC CONST KV  Set[] = {
    { "oc4vm.nvram.0",       A ":vmnv-volatile" },
    { "oc4vm.nvram.0.type",  "ascii"            },
    { "oc4vm.nvram.0.value", "volatile"         },
    { "oc4vm.nvram.0.attr",  "volatile"         },
    { NULL,              NULL               }
  };

  //
  // An NV copy left in the .nvram file must be replaced by the volatile one.
  //
  ResetStore ();
  mKv = Set;
  PutVar (A ":vmnv-volatile", VMWNV_ATTR_NV, "old", 3);
  UefiMain (NULL, NULL);
  ExpectVar (A ":vmnv-volatile", 6, "volatile", 8);
}

STATIC
VOID
TestGaps (
  VOID
  )
{
  //
  // Gaps of up to VMWNV_MAX_GAP - 1 missing indexes are skipped; a run of
  // VMWNV_MAX_GAP missing indexes ends the list.
  //
  STATIC CONST KV  SmallGap[] = {
    { "oc4vm.nvram.0",  A ":vmnv-a" }, { "oc4vm.nvram.0.value",  "a" },
    // 1 missing
    { "oc4vm.nvram.2",  A ":vmnv-c" }, { "oc4vm.nvram.2.value",  "c" },
    // 15 missing (3..17)
    { "oc4vm.nvram.18", A ":vmnv-d=ascii:d" },
    // 16 missing (19..34): list ends
    { "oc4vm.nvram.35", A ":vmnv-e=ascii:e" },
    { NULL,             NULL        }
  };

  ResetStore ();
  mKv = SmallGap;
  UefiMain (NULL, NULL);
  CHECK (GetVar (A ":vmnv-a") != NULL, "entry 0 written");
  CHECK (GetVar (A ":vmnv-c") != NULL, "entry 2 written after a 1-index gap");
  CHECK (GetVar (A ":vmnv-d") != NULL, "entry 18 written after a 15-index gap");
  CHECK (GetVar (A ":vmnv-e") == NULL, "entry 35 not written: 16 missing indexes end the list");
}

STATIC
VOID
TestCompactEntries (
  VOID
  )
{
  STATIC CONST UINT8  Utf16[] = { 'E', 0, 'N', 0, 0, 0 };

  STATIC CONST KV  Set[] = {
    { "oc4vm.nvram.0", A ":vmnv-s=string:-v keepsyms=1"        },
    { "oc4vm.nvram.1", A ":prev-lang:kbd=ascii:en-GB:2"        },   // ':' in name and data
    { "oc4vm.nvram.2", A ":vmnv-h=hex,volatile:DE AD"          },
    { "oc4vm.nvram.3", A ":vmnv-u=utf16:EN"                     },
    { "oc4vm.nvram.4", A ":vmnv-n=uint32,0x7:0x44434241"       },
    { "oc4vm.nvram.5", A ":vmnv-d=:default"                    },   // empty type = string
    { "oc4vm.nvram.6", A ":vmnv-eq=ascii:a=b"                  },   // '=' in data
    { "oc4vm.nvram.7", A ":vmnv-del=delete:"                   },
    { "oc4vm.nvram.8", A ":vmnv-del2=delete"                   },   // ':' optional for delete
    // sub-keys are ignored for a one-line entry
    { "oc4vm.nvram.9", A ":vmnv-ign=ascii:one-line"            }, { "oc4vm.nvram.9.value", "sub-key" }, { "oc4vm.nvram.9.type", "hex" },
    // invalid one-line entries: each logged and skipped, later entries still processed
    { "oc4vm.nvram.10", A ":vmnv-bad1=ascii"                   },   // no ':' before data
    { "oc4vm.nvram.11", A ":vmnv-bad2=float:1"                 },   // unknown type
    { "oc4vm.nvram.12", A ":vmnv-bad3=ascii,0x27:x"            },   // invalid attr
    { "oc4vm.nvram.13", A ":vmnv-bad4=hex:ABC"                 },   // odd hex
    { "oc4vm.nvram.14", A ":=ascii:x"                          },   // no name
    { "oc4vm.nvram.15", A ":vmnv-bad5=ascii:"                  },   // 0 bytes
    { "oc4vm.nvram.16", A ":vmnv-end=ascii:end"                },
    { NULL,             NULL                                   }
  };

  ResetStore ();
  mKv = Set;
  PutVar (A ":vmnv-del", VMWNV_ATTR_NV, "x", 1);
  PutVar (A ":vmnv-del2", VMWNV_ATTR_NV, "x", 1);
  UefiMain (NULL, NULL);

  ExpectVar (A ":vmnv-s", VMWNV_ATTR_NV, "-v keepsyms=1\0", 14);
  ExpectVar (A ":prev-lang:kbd", VMWNV_ATTR_NV, "en-GB:2", 7);
  ExpectVar (A ":vmnv-h", VMWNV_ATTR_VOLATILE, "\xDE\xAD", 2);
  ExpectVar (A ":vmnv-u", VMWNV_ATTR_NV, Utf16, sizeof (Utf16));
  ExpectVar (A ":vmnv-n", 7, "ABCD", 4);
  ExpectVar (A ":vmnv-d", VMWNV_ATTR_NV, "default\0", 8);
  ExpectVar (A ":vmnv-eq", VMWNV_ATTR_NV, "a=b", 3);
  CHECK (GetVar (A ":vmnv-del") == NULL && GetVar (A ":vmnv-del2") == NULL, "one-line delete (with and without ':')");
  ExpectVar (A ":vmnv-ign", VMWNV_ATTR_NV, "one-line", 8);
  CHECK (GetVar (A ":vmnv-bad1") == NULL && GetVar (A ":vmnv-bad2") == NULL && GetVar (A ":vmnv-bad3") == NULL, "invalid one-line entries skipped (1-3)");
  CHECK (GetVar (A ":vmnv-bad4") == NULL && GetVar (A ":vmnv-bad5") == NULL, "invalid one-line entries skipped (4-5)");
  ExpectVar (A ":vmnv-end", VMWNV_ATTR_NV, "end", 3);
  CHECK (CountVars () == 9, "%u variables, expected 9", (unsigned)CountVars ());

  // second boot: nothing rewritten
  mSetCalls = 0;
  UefiMain (NULL, NULL);
  CHECK (mSetCalls == 0, "%u SetVariable calls on 2nd boot, expected 0", (unsigned)mSetCalls);

  // an alias overrides a one-line entry too
  STATIC CONST KV  AliasVsCompact[] = {
    { "oc4vm.nvram.0",           A ":csr-active-config=hex:00000000" },
    { "oc4vm.csr-active-config", "0x67"                              },
    { NULL,                      NULL                                }
  };

  ResetStore ();
  mKv = AliasVsCompact;
  UefiMain (NULL, NULL);
  ExpectVar (A ":csr-active-config", VMWNV_ATTR_NV, "\x67\0\0\0", 4);
  CHECK (mSetCalls == 1, "alias over one-line entry: %u SetVariable calls, expected 1", (unsigned)mSetCalls);
}

STATIC
VOID
TestTransportErrorStops (
  VOID
  )
{
  STATIC CONST KV  Set[] = {
    { "oc4vm.nvram.0",       A ":vmnv-a" }, { "oc4vm.nvram.0.value", "a" },
    { "oc4vm.nvram.1",       A ":vmnv-b" }, { "oc4vm.nvram.1.value", "b" },
    { "oc4vm.nvram.2",       A ":vmnv-c" }, { "oc4vm.nvram.2.value", "c" },
    { NULL,              NULL        }
  };

  ResetStore ();
  mKv      = Set;
  mFailKey = "oc4vm.nvram.1.value";
  UefiMain (NULL, NULL);
  mFailKey = NULL;
  CHECK (GetVar (A ":vmnv-a") != NULL, "entry 0 should be written");
  CHECK (GetVar (A ":vmnv-b") == NULL, "entry 1 had a transport error");
  CHECK (GetVar (A ":vmnv-c") == NULL, "processing must stop after a transport error");
}

STATIC
VOID
TestEmpty (
  VOID
  )
{
  STATIC CONST KV  Set[] = {
    { NULL, NULL }
  };

  ResetStore ();
  mKv = Set;
  CHECK (UefiMain (NULL, NULL) == EFI_SUCCESS, "UefiMain status with no entries");
  // one RPC per alias (boot-args, csr-active-config, cloak), then VMWNV_MAX_GAP missing indexes
  CHECK (mSetCalls == 0 && mRpcCalls == 3 + VMWNV_MAX_GAP, "no entries: %u sets, %u rpcs", (unsigned)mSetCalls, (unsigned)mRpcCalls);
}

STATIC
VOID
TestBootArgsAlias (
  VOID
  )
{
  //
  // Alias only: same as an indexed entry with type "string" (NUL-terminated).
  //
  STATIC CONST KV  AliasOnly[] = {
    { "oc4vm.boot-args", "-v keepsyms=1" },
    { NULL,              NULL            }
  };

  ResetStore ();
  mKv = AliasOnly;
  UefiMain (NULL, NULL);
  ExpectVar (A ":boot-args", VMWNV_ATTR_NV, "-v keepsyms=1\0", 14);
  CHECK (CountVars () == 1, "alias only: %u variables", (unsigned)CountVars ());

  // second boot: unchanged, nothing rewritten
  mSetCalls = 0;
  UefiMain (NULL, NULL);
  CHECK (mSetCalls == 0, "alias unchanged boot: %u SetVariable calls", (unsigned)mSetCalls);

  //
  // Alias + indexed boot-args entry: alias wins, the indexed entry is skipped
  // (never written), and entries after it are still processed.
  //
  STATIC CONST KV  Both[] = {
    { "oc4vm.nvram.0",       A ":vmnv-a"    }, { "oc4vm.nvram.0.value", "a" },
    { "oc4vm.nvram.1",       A ":boot-args" }, { "oc4vm.nvram.1.type", "ascii" }, { "oc4vm.nvram.1.value", "-indexed" },
    { "oc4vm.nvram.2",       A ":vmnv-c"    }, { "oc4vm.nvram.2.value", "c" },
    { "OC4VM.Boot-Args",     "-alias"       },   // VMX keys are case-insensitive
    { NULL,                  NULL           }
  };

  ResetStore ();
  mKv = Both;
  UefiMain (NULL, NULL);
  ExpectVar (A ":boot-args", VMWNV_ATTR_NV, "-alias\0", 7);
  CHECK (GetVar (A ":vmnv-a") != NULL && GetVar (A ":vmnv-c") != NULL, "entries around the overridden one are processed");
  CHECK (mSetCalls == 3, "%u SetVariable calls, expected 3 (indexed boot-args never written)", (unsigned)mSetCalls);

  //
  // Alias wins over an indexed delete too.
  //
  STATIC CONST KV  AliasVsDelete[] = {
    { "oc4vm.nvram.0",      A ":boot-args" }, { "oc4vm.nvram.0.type", "delete" },
    { "oc4vm.boot-args",    "-v"           },
    { NULL,                 NULL           }
  };

  ResetStore ();
  mKv = AliasVsDelete;
  PutVar (A ":boot-args", VMWNV_ATTR_NV, "old\0", 4);
  UefiMain (NULL, NULL);
  ExpectVar (A ":boot-args", VMWNV_ATTR_NV, "-v\0", 3);

  //
  // Empty alias: a string type, so one NUL byte (empty boot-args).
  //
  STATIC CONST KV  Empty[] = {
    { "oc4vm.boot-args", "" },
    { NULL,              NULL }
  };

  ResetStore ();
  mKv = Empty;
  UefiMain (NULL, NULL);
  ExpectVar (A ":boot-args", VMWNV_ATTR_NV, "\0", 1);

  //
  // No alias: an indexed boot-args entry works as before.
  //
  STATIC CONST KV  IndexedOnly[] = {
    { "oc4vm.nvram.0",       A ":boot-args" }, { "oc4vm.nvram.0.type", "ascii" }, { "oc4vm.nvram.0.value", "-indexed" },
    { NULL,                  NULL           }
  };

  ResetStore ();
  mKv = IndexedOnly;
  UefiMain (NULL, NULL);
  ExpectVar (A ":boot-args", VMWNV_ATTR_NV, "-indexed", 8);
}

STATIC
VOID
TestCsrAlias (
  VOID
  )
{
  //
  // The alias is a 32-bit number written with 0x, stored little endian.
  //
  STATIC CONST KV  AliasOnly[] = {
    { "oc4vm.csr-active-config", "0x6f" },
    { NULL,                      NULL   }
  };

  ResetStore ();
  mKv = AliasOnly;
  UefiMain (NULL, NULL);
  ExpectVar (A ":csr-active-config", VMWNV_ATTR_NV, "\x6F\0\0\0", 4);
  CHECK (CountVars () == 1, "csr alias only: %u variables", (unsigned)CountVars ());
  mSetCalls = 0;
  UefiMain (NULL, NULL);
  CHECK (mSetCalls == 0, "csr alias unchanged boot: %u SetVariable calls", (unsigned)mSetCalls);

  STATIC CONST struct {
    CONST CHAR8    *Value;
    UINT8          Bytes[4];
  } Valid[] = {
    { " 0X87F ",    { 0x7F, 0x08, 0x00, 0x00 } },
    { "0x0000006F", { 0x6F, 0x00, 0x00, 0x00 } },
    { "0x0",        { 0x00, 0x00, 0x00, 0x00 } },
    { "0x6f000000", { 0x00, 0x00, 0x00, 0x6F } },   // applied as written (driver warns)
  };
  UINTN  Index;

  for (Index = 0; Index < ARRAY_SIZE (Valid); ++Index) {
    KV  Set[] = {
      { "oc4vm.csr-active-config", Valid[Index].Value },
      { NULL,                      NULL               }
    };

    ResetStore ();
    mKv = Set;
    UefiMain (NULL, NULL);
    ExpectVar (A ":csr-active-config", VMWNV_ATTR_NV, Valid[Index].Bytes, 4);
  }

  // alias wins over an indexed entry; entries around it still processed
  STATIC CONST KV  Both[] = {
    { "oc4vm.nvram.0", A ":vmnv-a"            }, { "oc4vm.nvram.0.value", "a" },
    { "oc4vm.nvram.1", A ":csr-active-config" }, { "oc4vm.nvram.1.type", "hex" }, { "oc4vm.nvram.1.value", "00000000" },
    { "oc4vm.nvram.2", A ":vmnv-c"            }, { "oc4vm.nvram.2.value", "c" },
    { "oc4vm.csr-active-config", "0x7f"       },
    { NULL,            NULL                   }
  };

  ResetStore ();
  mKv = Both;
  UefiMain (NULL, NULL);
  ExpectVar (A ":csr-active-config", VMWNV_ATTR_NV, "\x7F\0\0\0", 4);
  CHECK (GetVar (A ":vmnv-a") != NULL && GetVar (A ":vmnv-c") != NULL, "csr: entries around the overridden one are processed");
  CHECK (mSetCalls == 3, "csr: %u SetVariable calls, expected 3 (indexed csr never written)", (unsigned)mSetCalls);

  // invalid alias (not a 0x number) is ignored: the indexed entry applies
  STATIC CONST CHAR8  *Invalid[] = { "6f000000", "EAAAAA==", "103", "0x", "0x100000000", "zz", "" };

  for (Index = 0; Index < ARRAY_SIZE (Invalid); ++Index) {
    KV  Set[] = {
      { "oc4vm.nvram.0",           A ":csr-active-config" },
      { "oc4vm.nvram.0.type",      "hex"                  },
      { "oc4vm.nvram.0.value",     "67000000"             },
      { "oc4vm.csr-active-config", Invalid[Index]         },
      { NULL,                      NULL                   }
    };

    ResetStore ();
    mKv = Set;
    UefiMain (NULL, NULL);
    ExpectVar (A ":csr-active-config", VMWNV_ATTR_NV, "\x67\0\0\0", 4);
  }

  // invalid alias and no indexed entry: nothing written
  STATIC CONST KV  InvalidOnly[] = {
    { "oc4vm.csr-active-config", "6f000000" },
    { NULL,                      NULL       }
  };

  ResetStore ();
  mKv = InvalidOnly;
  UefiMain (NULL, NULL);
  CHECK (CountVars () == 0 && mSetCalls == 0, "invalid csr alias alone writes nothing");

  // both aliases together
  STATIC CONST KV  TwoAliases[] = {
    { "oc4vm.boot-args",         "-v"    },
    { "oc4vm.csr-active-config", "0xfef" },
    { NULL,                      NULL    }
  };

  ResetStore ();
  mKv = TwoAliases;
  UefiMain (NULL, NULL);
  ExpectVar (A ":boot-args", VMWNV_ATTR_NV, "-v\0", 3);
  ExpectVar (A ":csr-active-config", VMWNV_ATTR_NV, "\xEF\x0F\0\0", 4);
}

STATIC
VOID
TestCloakAlias (
  VOID
  )
{
  STATIC CONST KV  On[]  = { { "oc4vm.cloak", "true" },  { NULL, NULL } };
  STATIC CONST KV  Off[] = { { "oc4vm.cloak", "false" }, { NULL, NULL } };

  //
  // revpatch from config.plist (OC writes <string> without a NUL)
  //
  ResetStore ();
  PutVar (O ":revpatch", VMWNV_ATTR_NV, "sbvmm,asset", 11);
  mKv = On;
  UefiMain (NULL, NULL);
  ExpectVar (O ":revpatch", VMWNV_ATTR_NV, "sbvmm,asset,novmm", 17);
  CHECK (CountVars () == 1, "cloak true: %u variables", (unsigned)CountVars ());

  // same again (revpatch kept from the last boot): nothing rewritten
  mSetCalls = 0;
  UefiMain (NULL, NULL);
  CHECK (mSetCalls == 0, "cloak true again: %u SetVariable calls", (unsigned)mSetCalls);

  // switch off: novmm removed
  mKv = Off;
  UefiMain (NULL, NULL);
  ExpectVar (O ":revpatch", VMWNV_ATTR_NV, "sbvmm,asset", 11);
  mSetCalls = 0;
  UefiMain (NULL, NULL);
  CHECK (mSetCalls == 0, "cloak false again: %u SetVariable calls", (unsigned)mSetCalls);

  //
  // revpatch not set at all: start from sbvmm,asset
  //
  ResetStore ();
  mKv = On;
  UefiMain (NULL, NULL);
  ExpectVar (O ":revpatch", VMWNV_ATTR_NV, "sbvmm,asset,novmm", 17);
  ResetStore ();
  mKv = Off;
  UefiMain (NULL, NULL);
  ExpectVar (O ":revpatch", VMWNV_ATTR_NV, "sbvmm,asset", 11);

  //
  // other flags and the attributes of the existing variable are kept
  //
  ResetStore ();
  PutVar (O ":revpatch", VMWNV_ATTR_VOLATILE, "sbvmm,auto", 10);
  mKv = On;
  UefiMain (NULL, NULL);
  ExpectVar (O ":revpatch", VMWNV_ATTR_VOLATILE, "sbvmm,auto,novmm", 16);

  // value spelling as for type bool, case-insensitive key
  STATIC CONST KV  Yes[] = { { "OC4VM.Cloak", " Yes " }, { NULL, NULL } };
  ResetStore ();
  mKv = Yes;
  UefiMain (NULL, NULL);
  ExpectVar (O ":revpatch", VMWNV_ATTR_NV, "sbvmm,asset,novmm", 17);

  //
  // invalid value: ignored, counted as failed; an indexed revpatch entry applies
  //
  STATIC CONST KV  Bad[] = {
    { "oc4vm.cloak",   "maybe"                          },
    { "oc4vm.nvram.0", O ":revpatch=ascii:sbvmm"        },
    { NULL,            NULL                             }
  };
  ResetStore ();
  PutVar (O ":revpatch", VMWNV_ATTR_NV, "sbvmm,asset", 11);
  mKv = Bad;
  UefiMain (NULL, NULL);
  ExpectVar (O ":revpatch", VMWNV_ATTR_NV, "sbvmm", 5);

  //
  // valid alias wins over an indexed revpatch entry (never written); other
  // entries still processed
  //
  STATIC CONST KV  Both[] = {
    { "oc4vm.nvram.0", O ":revpatch=ascii:other"        },
    { "oc4vm.nvram.1", A ":vmnv-b=ascii:b"              },
    { "oc4vm.cloak",   "true"                           },
    { NULL,            NULL                             }
  };
  ResetStore ();
  PutVar (O ":revpatch", VMWNV_ATTR_NV, "sbvmm,asset", 11);
  mKv = Both;
  mSetCalls = 0;
  UefiMain (NULL, NULL);
  ExpectVar (O ":revpatch", VMWNV_ATTR_NV, "sbvmm,asset,novmm", 17);
  CHECK (GetVar (A ":vmnv-b") != NULL, "entry after the overridden revpatch processed");
  CHECK (mSetCalls == 3, "%u SetVariable calls, expected 3 (vmnv-b, delete + set revpatch)", (unsigned)mSetCalls);

  //
  // a revpatch entry with another GUID is not overridden
  //
  STATIC CONST KV  OtherGuid[] = {
    { "oc4vm.nvram.0", A ":revpatch=ascii:apple-guid"   },
    { "oc4vm.cloak",   "false"                          },
    { NULL,            NULL                             }
  };
  ResetStore ();
  mKv = OtherGuid;
  UefiMain (NULL, NULL);
  ExpectVar (A ":revpatch", VMWNV_ATTR_NV, "apple-guid", 10);
  ExpectVar (O ":revpatch", VMWNV_ATTR_NV, "sbvmm,asset", 11);

  //
  // "novmm" was the only flag and cloak is false: revpatch deleted
  //
  ResetStore ();
  PutVar (O ":revpatch", VMWNV_ATTR_NV, "novmm", 5);
  mKv = Off;
  UefiMain (NULL, NULL);
  CHECK (GetVar (O ":revpatch") == NULL, "revpatch holding only novmm deleted by cloak false");

  //
  // all three aliases together
  //
  STATIC CONST KV  Three[] = {
    { "oc4vm.boot-args",         "-v"   },
    { "oc4vm.csr-active-config", "0x10" },
    { "oc4vm.cloak",             "true" },
    { NULL,                      NULL   }
  };
  ResetStore ();
  mKv = Three;
  UefiMain (NULL, NULL);
  ExpectVar (A ":boot-args", VMWNV_ATTR_NV, "-v\0", 3);
  ExpectVar (A ":csr-active-config", VMWNV_ATTR_NV, "\x10\0\0\0", 4);
  ExpectVar (O ":revpatch", VMWNV_ATTR_NV, "sbvmm,asset,novmm", 17);
  CHECK (CountVars () == 3, "three aliases: %u variables", (unsigned)CountVars ());
}

int
main (
  int   argc,
  char  *argv[]
  )
{
  if (argc > 1) {
    mVmxPath = argv[1];
  }

  mVmxTestSet = LoadVmx (mVmxPath);

  mFakeRt.GetVariable = FakeGetVariable;
  mFakeRt.SetVariable = FakeSetVariable;

  TestFullSet ();
  TestAttributeChangeReplaces ();
  TestGaps ();
  TestCompactEntries ();
  TestTransportErrorStops ();
  TestEmpty ();
  TestBootArgsAlias ();
  TestCsrAlias ();
  TestCloakAlias ();

  printf ("%u enumeration tests, %u failures\n", (unsigned)mTests, (unsigned)mFailures);
  return mFailures == 0 ? 0 : 1;
}
