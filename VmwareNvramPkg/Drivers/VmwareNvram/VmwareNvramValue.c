/** @file
  VMware guestinfo NVRAM driver - value, id and attribute decoding.

  This file has no firmware dependencies beyond BaseLib, BaseMemoryLib and
  MemoryAllocationLib so it can be unit tested in userspace.

  Copyright (C) 2026-2027, David Parsons. All rights reserved.<BR>
  SPDX-License-Identifier: BSD-3-Clause
**/

#include "VmwareNvramInternal.h"

#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/MemoryAllocationLib.h>

typedef struct {
  CONST CHAR8    *Name;
  VMW_NV_TYPE    Type;
} VMW_NV_TYPE_NAME;

STATIC CONST VMW_NV_TYPE_NAME  mTypeNames[] = {
  { "string",  VmwNvTypeString  },
  { "ascii",   VmwNvTypeAscii   },
  { "percent", VmwNvTypePercent },
  { "utf16",   VmwNvTypeUtf16   },
  { "hex",     VmwNvTypeHex     },
  { "data",    VmwNvTypeHex     },
  { "base64",  VmwNvTypeBase64  },
  { "integer", VmwNvTypeInteger },
  { "uint8",   VmwNvTypeUint8   },
  { "uint16",  VmwNvTypeUint16  },
  { "uint32",  VmwNvTypeUint32  },
  { "uint64",  VmwNvTypeUint64  },
  { "bool",    VmwNvTypeBool    },
  { "boolean", VmwNvTypeBool    },
  { "delete",  VmwNvTypeDelete  }
};

STATIC
CHAR8
VmwToLower (
  IN CHAR8  Char
  )
{
  return (Char >= 'A' && Char <= 'Z') ? (CHAR8)(Char - 'A' + 'a') : Char;
}

STATIC
BOOLEAN
VmwStriEq (
  IN CONST CHAR8  *A,
  IN CONST CHAR8  *B
  )
{
  while (*A != '\0' && *B != '\0') {
    if (VmwToLower (*A) != VmwToLower (*B)) {
      return FALSE;
    }

    ++A;
    ++B;
  }

  return *A == *B;
}

STATIC
BOOLEAN
VmwIsSpace (
  IN CHAR8  Char
  )
{
  return Char == ' ' || Char == '\t' || Char == '\r' || Char == '\n';
}

STATIC
INTN
VmwHexDigit (
  IN CHAR8  Char
  )
{
  if ((Char >= '0') && (Char <= '9')) {
    return Char - '0';
  }

  Char = VmwToLower (Char);
  if ((Char >= 'a') && (Char <= 'f')) {
    return Char - 'a' + 10;
  }

  return -1;
}

/**
  Copy String into a trimmed, pool-allocated buffer.
**/
STATIC
CHAR8 *
VmwTrimCopy (
  IN CONST CHAR8  *String
  )
{
  UINTN  Length;
  CHAR8  *Copy;

  while (VmwIsSpace (*String)) {
    ++String;
  }

  Length = AsciiStrLen (String);
  while (Length > 0 && VmwIsSpace (String[Length - 1])) {
    --Length;
  }

  Copy = AllocatePool (Length + 1);
  if (Copy != NULL) {
    CopyMem (Copy, String, Length);
    Copy[Length] = '\0';
  }

  return Copy;
}

/**
  Parse a decimal or 0x-prefixed hex number, optionally negative, that must
  consume the whole (trimmed) string.
**/
STATIC
EFI_STATUS
VmwParseNumber (
  IN  CONST CHAR8  *String,
  OUT UINT64       *Magnitude,
  OUT BOOLEAN      *Negative
  )
{
  CHAR8          *Trimmed;
  CONST CHAR8    *Walker;
  CHAR8          *End;
  RETURN_STATUS  Status;

  Trimmed = VmwTrimCopy (String);
  if (Trimmed == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Walker    = Trimmed;
  *Negative = FALSE;
  if (*Walker == '-') {
    *Negative = TRUE;
    ++Walker;
  }

  //
  // The BaseLib converters silently skip leading whitespace, so require a
  // decimal digit up front to refuse "", "-", "- 5", "abc", etc.
  //
  if ((*Walker < '0') || (*Walker > '9')) {
    FreePool (Trimmed);
    return EFI_INVALID_PARAMETER;
  }

  End = NULL;
  if ((Walker[0] == '0') && ((Walker[1] == 'x') || (Walker[1] == 'X'))) {
    if (VmwHexDigit (Walker[2]) < 0) {
      FreePool (Trimmed);
      return EFI_INVALID_PARAMETER;
    }

    Status = AsciiStrHexToUint64S (Walker, &End, Magnitude);
  } else {
    Status = AsciiStrDecimalToUint64S (Walker, &End, Magnitude);
  }

  if (RETURN_ERROR (Status) || (End == NULL) || (*End != '\0')) {
    FreePool (Trimmed);
    return EFI_INVALID_PARAMETER;
  }

  FreePool (Trimmed);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
VmwDecodeHex (
  IN  CONST CHAR8  *Encoded,
  OUT UINT8        **Data,
  OUT UINTN        *DataSize
  )
{
  CONST CHAR8  *Walker;
  UINTN        Digits;
  UINT8        *Buffer;
  UINTN        Index;
  INTN         Nibble;
  BOOLEAN      High;

  //
  // Accept "0x" prefix, whitespace anywhere and <> brackets (plist/ioreg style).
  //
  while (VmwIsSpace (*Encoded)) {
    ++Encoded;
  }

  if ((Encoded[0] == '0') && ((Encoded[1] == 'x') || (Encoded[1] == 'X'))) {
    Encoded += 2;
  }

  Digits = 0;
  for (Walker = Encoded; *Walker != '\0'; ++Walker) {
    if (VmwHexDigit (*Walker) >= 0) {
      ++Digits;
    } else if (!VmwIsSpace (*Walker) && (*Walker != '<') && (*Walker != '>')) {
      return EFI_INVALID_PARAMETER;
    }
  }

  if ((Digits % 2) != 0) {
    return EFI_INVALID_PARAMETER;
  }

  //
  // Allocate at least one byte so an empty value still yields a valid pointer.
  //
  Buffer = AllocateZeroPool (MAX (Digits / 2, 1));
  if (Buffer == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Index = 0;
  High  = TRUE;
  for (Walker = Encoded; *Walker != '\0'; ++Walker) {
    Nibble = VmwHexDigit (*Walker);
    if (Nibble < 0) {
      continue;
    }

    if (High) {
      Buffer[Index] = (UINT8)(Nibble << 4);
    } else {
      Buffer[Index++] |= (UINT8)Nibble;
    }

    High = !High;
  }

  *Data     = Buffer;
  *DataSize = Digits / 2;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
VmwDecodeBase64 (
  IN  CONST CHAR8  *Encoded,
  OUT UINT8        **Data,
  OUT UINTN        *DataSize
  )
{
  RETURN_STATUS  Status;
  UINTN          SourceSize;
  UINTN          Size;
  UINT8          *Buffer;

  SourceSize = AsciiStrLen (Encoded);
  Size       = 0;
  Status     = Base64Decode (Encoded, SourceSize, NULL, &Size);
  if ((Status != RETURN_BUFFER_TOO_SMALL) && (Status != RETURN_SUCCESS)) {
    return EFI_INVALID_PARAMETER;
  }

  Buffer = AllocateZeroPool (MAX (Size, 1));
  if (Buffer == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  if (Size > 0) {
    Status = Base64Decode (Encoded, SourceSize, Buffer, &Size);
    if (RETURN_ERROR (Status)) {
      FreePool (Buffer);
      return EFI_INVALID_PARAMETER;
    }
  }

  *Data     = Buffer;
  *DataSize = Size;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
VmwDecodePercent (
  IN  CONST CHAR8  *Encoded,
  OUT UINT8        **Data,
  OUT UINTN        *DataSize
  )
{
  UINTN  Length;
  UINT8  *Buffer;
  UINTN  Index;
  INTN   High;
  INTN   Low;

  Length = AsciiStrLen (Encoded);
  Buffer = AllocateZeroPool (MAX (Length, 1));
  if (Buffer == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Index = 0;
  while (*Encoded != '\0') {
    if (*Encoded == '%') {
      High = VmwHexDigit (Encoded[1]);
      Low  = (High >= 0) ? VmwHexDigit (Encoded[2]) : -1;
      if (Low < 0) {
        FreePool (Buffer);
        return EFI_INVALID_PARAMETER;
      }

      Buffer[Index++] = (UINT8)((High << 4) | Low);
      Encoded        += 3;
    } else {
      Buffer[Index++] = (UINT8)*Encoded++;
    }
  }

  *Data     = Buffer;
  *DataSize = Index;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
VmwDecodeAscii (
  IN  CONST CHAR8  *Encoded,
  IN  BOOLEAN      Terminate,
  OUT UINT8        **Data,
  OUT UINTN        *DataSize
  )
{
  UINTN  Length;
  UINT8  *Buffer;

  Length = AsciiStrLen (Encoded);
  Buffer = AllocateZeroPool (MAX (Length + (Terminate ? 1 : 0), 1));
  if (Buffer == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  CopyMem (Buffer, Encoded, Length);
  *Data     = Buffer;
  *DataSize = Length + (Terminate ? 1 : 0);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
VmwDecodeUtf16 (
  IN  CONST CHAR8  *Encoded,
  OUT UINT8        **Data,
  OUT UINTN        *DataSize
  )
{
  UINTN   Length;
  UINTN   Index;
  CHAR16  *Buffer;

  Length = AsciiStrLen (Encoded);
  Buffer = AllocateZeroPool ((Length + 1) * sizeof (CHAR16));
  if (Buffer == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  for (Index = 0; Index < Length; ++Index) {
    if ((UINT8)Encoded[Index] >= 0x80) {
      FreePool (Buffer);
      return EFI_INVALID_PARAMETER;
    }

    Buffer[Index] = (CHAR16)Encoded[Index];
  }

  *Data     = (UINT8 *)Buffer;
  *DataSize = (Length + 1) * sizeof (CHAR16);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
VmwDecodeBool (
  IN  CONST CHAR8  *Encoded,
  OUT UINT8        **Data,
  OUT UINTN        *DataSize
  )
{
  CHAR8  *Trimmed;
  UINT8  Value;

  Trimmed = VmwTrimCopy (Encoded);
  if (Trimmed == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  if (  VmwStriEq (Trimmed, "true") || VmwStriEq (Trimmed, "yes")
     || VmwStriEq (Trimmed, "on") || VmwStriEq (Trimmed, "1"))
  {
    Value = 1;
  } else if (  VmwStriEq (Trimmed, "false") || VmwStriEq (Trimmed, "no")
            || VmwStriEq (Trimmed, "off") || VmwStriEq (Trimmed, "0"))
  {
    Value = 0;
  } else {
    FreePool (Trimmed);
    return EFI_INVALID_PARAMETER;
  }

  FreePool (Trimmed);

  *Data = AllocateCopyPool (sizeof (Value), &Value);
  if (*Data == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  *DataSize = sizeof (Value);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
VmwDecodeInteger (
  IN  VMW_NV_TYPE  Type,
  IN  CONST CHAR8  *Encoded,
  OUT UINT8        **Data,
  OUT UINTN        *DataSize
  )
{
  EFI_STATUS  Status;
  UINT64      Magnitude;
  BOOLEAN     Negative;
  UINT64      Value;
  UINTN       Width;
  UINT64      Max;

  Status = VmwParseNumber (Encoded, &Magnitude, &Negative);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  switch (Type) {
    case VmwNvTypeUint8:  Width = 1;
      break;
    case VmwNvTypeUint16: Width = 2;
      break;
    case VmwNvTypeUint64: Width = 8;
      break;
    default:              Width = 4;
      break;
  }

  Max = (Width == 8) ? MAX_UINT64 : (LShiftU64 (1, Width * 8) - 1);

  if (Negative) {
    //
    // Only "integer" (OC plist <integer>) is signed: two's complement in 32 bits.
    //
    if ((Type != VmwNvTypeInteger) || (Magnitude > BIT31)) {
      return EFI_INVALID_PARAMETER;
    }

    Value = (UINT64)(UINT32)(0U - (UINT32)Magnitude);
  } else {
    if (Magnitude > Max) {
      return EFI_INVALID_PARAMETER;
    }

    Value = Magnitude;
  }

  //
  // Little endian: take the low Width bytes of a little endian UINT64.
  // All supported OpenCore targets (IA32, X64) are little endian.
  //
  *Data = AllocateCopyPool (Width, &Value);
  if (*Data == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  *DataSize = Width;
  return EFI_SUCCESS;
}

VMW_NV_TYPE
VmwNvParseType (
  IN CONST CHAR8  *TypeName  OPTIONAL
  )
{
  CHAR8        *Trimmed;
  UINTN        Index;
  VMW_NV_TYPE  Type;

  if (TypeName == NULL) {
    return VmwNvTypeString;
  }

  Trimmed = VmwTrimCopy (TypeName);
  if (Trimmed == NULL) {
    return VmwNvTypeInvalid;
  }

  Type = VmwNvTypeInvalid;
  if (Trimmed[0] == '\0') {
    Type = VmwNvTypeString;
  } else {
    for (Index = 0; Index < ARRAY_SIZE (mTypeNames); ++Index) {
      if (VmwStriEq (Trimmed, mTypeNames[Index].Name)) {
        Type = mTypeNames[Index].Type;
        break;
      }
    }
  }

  FreePool (Trimmed);
  return Type;
}

EFI_STATUS
VmwNvDecodeValue (
  IN  VMW_NV_TYPE  Type,
  IN  CONST CHAR8  *Encoded,
  OUT VOID         **Data,
  OUT UINTN        *DataSize
  )
{
  UINT8  **Bytes;

  Bytes     = (UINT8 **)Data;
  *Data     = NULL;
  *DataSize = 0;

  switch (Type) {
    case VmwNvTypeString:
      return VmwDecodeAscii (Encoded, TRUE, Bytes, DataSize);
    case VmwNvTypeAscii:
      return VmwDecodeAscii (Encoded, FALSE, Bytes, DataSize);
    case VmwNvTypePercent:
      return VmwDecodePercent (Encoded, Bytes, DataSize);
    case VmwNvTypeUtf16:
      return VmwDecodeUtf16 (Encoded, Bytes, DataSize);
    case VmwNvTypeHex:
      return VmwDecodeHex (Encoded, Bytes, DataSize);
    case VmwNvTypeBase64:
      return VmwDecodeBase64 (Encoded, Bytes, DataSize);
    case VmwNvTypeInteger:
    case VmwNvTypeUint8:
    case VmwNvTypeUint16:
    case VmwNvTypeUint32:
    case VmwNvTypeUint64:
      return VmwDecodeInteger (Type, Encoded, Bytes, DataSize);
    case VmwNvTypeBool:
      return VmwDecodeBool (Encoded, Bytes, DataSize);
    default:
      return EFI_INVALID_PARAMETER;
  }
}

EFI_STATUS
VmwNvParseVariableId (
  IN  CONST CHAR8  *Id,
  OUT EFI_GUID     *Guid,
  OUT CHAR16       **Name
  )
{
  CHAR8          GuidString[GUID_STRING_LENGTH + 1];
  CONST CHAR8    *AsciiName;
  UINTN          NameLength;
  UINTN          Index;
  CHAR16         *UnicodeName;
  RETURN_STATUS  Status;

  *Name = NULL;

  while (VmwIsSpace (*Id)) {
    ++Id;
  }

  //
  // Fixed-width GUID followed by ':' - the name itself may contain ':'.
  //
  if ((AsciiStrnLenS (Id, GUID_STRING_LENGTH + 1) <= GUID_STRING_LENGTH) || (Id[GUID_STRING_LENGTH] != ':')) {
    return EFI_INVALID_PARAMETER;
  }

  CopyMem (GuidString, Id, GUID_STRING_LENGTH);
  GuidString[GUID_STRING_LENGTH] = '\0';
  Status                         = AsciiStrToGuid (GuidString, Guid);
  if (RETURN_ERROR (Status)) {
    return EFI_INVALID_PARAMETER;
  }

  AsciiName  = &Id[GUID_STRING_LENGTH + 1];
  NameLength = AsciiStrLen (AsciiName);
  while (NameLength > 0 && VmwIsSpace (AsciiName[NameLength - 1])) {
    --NameLength;
  }

  if (NameLength == 0) {
    return EFI_INVALID_PARAMETER;
  }

  UnicodeName = AllocatePool ((NameLength + 1) * sizeof (CHAR16));
  if (UnicodeName == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  for (Index = 0; Index < NameLength; ++Index) {
    //
    // Printable ASCII only; macOS and OpenCore variable names are ASCII.
    //
    if (((UINT8)AsciiName[Index] < 0x20) || ((UINT8)AsciiName[Index] >= 0x7F)) {
      FreePool (UnicodeName);
      return EFI_INVALID_PARAMETER;
    }

    UnicodeName[Index] = (CHAR16)AsciiName[Index];
  }

  UnicodeName[NameLength] = L'\0';
  *Name                   = UnicodeName;
  return EFI_SUCCESS;
}

EFI_STATUS
VmwNvParseAttributes (
  IN  CONST CHAR8  *AttrString  OPTIONAL,
  OUT UINT32       *Attributes
  )
{
  CHAR8       *Trimmed;
  EFI_STATUS  Status;
  UINT64      Value;
  BOOLEAN     Negative;

  *Attributes = VMWNV_ATTR_DEFAULT;
  if (AttrString == NULL) {
    return EFI_SUCCESS;
  }

  Trimmed = VmwTrimCopy (AttrString);
  if (Trimmed == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Status = EFI_SUCCESS;
  if ((Trimmed[0] == '\0') || VmwStriEq (Trimmed, "nv")) {
    *Attributes = VMWNV_ATTR_NV;
  } else if (VmwStriEq (Trimmed, "volatile")) {
    *Attributes = VMWNV_ATTR_VOLATILE;
  } else {
    Status = VmwParseNumber (Trimmed, &Value, &Negative);
    //
    // Only NV/BS/RT are meaningful here. BS is mandatory, RT requires BS,
    // and authenticated / hardware-error variables are refused.
    //
    if (  !EFI_ERROR (Status)
       && !Negative
       && ((Value & ~(UINT64)VMWNV_ATTR_NV) == 0)
       && ((Value & EFI_VARIABLE_BOOTSERVICE_ACCESS) != 0))
    {
      *Attributes = (UINT32)Value;
    } else {
      Status = EFI_INVALID_PARAMETER;
    }
  }

  FreePool (Trimmed);
  return Status;
}

BOOLEAN
VmwNvParseHexNumber32 (
  IN  CONST CHAR8  *String,
  OUT UINT32       *Value
  )
{
  UINTN   Digits;
  UINT32  Result;
  INTN    Nibble;

  while (VmwIsSpace (*String)) {
    ++String;
  }

  if ((String[0] != '0') || ((String[1] != 'x') && (String[1] != 'X'))) {
    return FALSE;
  }

  String += 2;
  Result  = 0;
  for (Digits = 0; (Nibble = VmwHexDigit (*String)) >= 0; ++Digits, ++String) {
    if (Digits == 8) {
      return FALSE;   // more than 32 bits
    }

    Result = (Result << 4) | (UINT32)Nibble;
  }

  while (VmwIsSpace (*String)) {
    ++String;
  }

  if ((Digits == 0) || (*String != '\0')) {
    return FALSE;
  }

  *Value = Result;
  return TRUE;
}

BOOLEAN
VmwNvGuessLeBytes32 (
  IN  CONST CHAR8  *String,
  OUT UINT32       *Value
  )
{
  STATIC CONST VMW_NV_TYPE  Types[] = { VmwNvTypeHex, VmwNvTypeBase64 };
  UINTN                     Index;
  UINT8                     *Data;
  UINTN                     DataSize;

  for (Index = 0; Index < ARRAY_SIZE (Types); ++Index) {
    if (EFI_ERROR (VmwNvDecodeValue (Types[Index], String, (VOID **)&Data, &DataSize))) {
      continue;
    }

    if (DataSize == sizeof (UINT32)) {
      *Value = (UINT32)Data[0] | ((UINT32)Data[1] << 8) | ((UINT32)Data[2] << 16) | ((UINT32)Data[3] << 24);
      FreePool (Data);
      return TRUE;
    }

    FreePool (Data);
  }

  return FALSE;
}

STATIC
CONST CHAR8 *
VmwSkipSpaces (
  IN CONST CHAR8  *String
  )
{
  while (VmwIsSpace (*String)) {
    ++String;
  }

  return String;
}

/**
  Pool copy of [Start, End), trimmed of surrounding whitespace.
**/
STATIC
CHAR8 *
VmwCopyTrimmed (
  IN CONST CHAR8  *Start,
  IN CONST CHAR8  *End
  )
{
  CHAR8  *Copy;

  while (Start < End && VmwIsSpace (*Start)) {
    ++Start;
  }

  while (End > Start && VmwIsSpace (End[-1])) {
    --End;
  }

  Copy = AllocatePool ((UINTN)(End - Start) + 1);
  if (Copy != NULL) {
    CopyMem (Copy, Start, (UINTN)(End - Start));
    Copy[End - Start] = '\0';
  }

  return Copy;
}

BOOLEAN
VmwNvIsCompactEntry (
  IN CONST CHAR8  *Entry
  )
{
  UINTN  Index;

  Entry = VmwSkipSpaces (Entry);
  if ((AsciiStrnLenS (Entry, GUID_STRING_LENGTH + 1) <= GUID_STRING_LENGTH) || (Entry[GUID_STRING_LENGTH] != ':')) {
    return FALSE;
  }

  for (Index = GUID_STRING_LENGTH + 1; Entry[Index] != '\0'; ++Index) {
    if (Entry[Index] == '=') {
      return TRUE;
    }
  }

  return FALSE;
}

EFI_STATUS
VmwNvSplitCompactEntry (
  IN  CONST CHAR8  *Entry,
  OUT CHAR8        **Id,
  OUT CHAR8        **TypeName,
  OUT CHAR8        **AttrString,
  OUT CHAR8        **Value
  )
{
  CONST CHAR8  *Equals;
  CONST CHAR8  *Spec;
  CONST CHAR8  *SpecEnd;
  CONST CHAR8  *Comma;

  *Id         = NULL;
  *TypeName   = NULL;
  *AttrString = NULL;
  *Value      = NULL;

  if (!VmwNvIsCompactEntry (Entry)) {
    return EFI_INVALID_PARAMETER;
  }

  Entry = VmwSkipSpaces (Entry);

  //
  // Name: up to the first '=' after "<GUID>:".
  //
  for (Equals = Entry + GUID_STRING_LENGTH + 1; *Equals != '=' ; ++Equals) {
  }

  //
  // Type spec: up to the next ':' (or the end); data is everything after it.
  //
  Spec = Equals + 1;
  for (SpecEnd = Spec; *SpecEnd != '\0' && *SpecEnd != ':'; ++SpecEnd) {
  }

  for (Comma = Spec; Comma < SpecEnd && *Comma != ','; ++Comma) {
  }

  *Id       = VmwCopyTrimmed (Entry, Equals);
  *TypeName = VmwCopyTrimmed (Spec, Comma);
  if (Comma < SpecEnd) {
    *AttrString = VmwCopyTrimmed (Comma + 1, SpecEnd);
  }

  if (*SpecEnd == ':') {
    *Value = AllocateCopyPool (AsciiStrSize (SpecEnd + 1), SpecEnd + 1);
  }

  if (  (*Id == NULL) || (*TypeName == NULL)
     || ((Comma < SpecEnd) && (*AttrString == NULL))
     || ((*SpecEnd == ':') && (*Value == NULL)))
  {
    if (*Id != NULL) {
      FreePool (*Id);
    }

    if (*TypeName != NULL) {
      FreePool (*TypeName);
    }

    if (*AttrString != NULL) {
      FreePool (*AttrString);
    }

    if (*Value != NULL) {
      FreePool (*Value);
    }

    *Id = *TypeName = *AttrString = *Value = NULL;
    return EFI_OUT_OF_RESOURCES;
  }

  //
  // An empty type means the default ("string").
  //
  if ((*TypeName)[0] == '\0') {
    FreePool (*TypeName);
    *TypeName = NULL;
  }

  return EFI_SUCCESS;
}

/**
  TRUE if Item[0..Length) is "novmm", ignoring surrounding spaces and tabs.
**/
STATIC
BOOLEAN
VmwIsCloakFlag (
  IN CONST CHAR8  *Item,
  IN UINTN        Length
  )
{
  UINTN  FlagLength;

  while ((Length > 0) && ((*Item == ' ') || (*Item == '\t'))) {
    ++Item;
    --Length;
  }

  while ((Length > 0) && ((Item[Length - 1] == ' ') || (Item[Length - 1] == '\t'))) {
    --Length;
  }

  FlagLength = sizeof (VMWNV_CLOAK_FLAG) - 1;
  return (Length == FlagLength) && (CompareMem (Item, VMWNV_CLOAK_FLAG, FlagLength) == 0);
}

EFI_STATUS
VmwNvCloakRevpatch (
  IN  CONST CHAR8  *Current  OPTIONAL,
  IN  UINTN        CurrentSize,
  IN  BOOLEAN      Cloak,
  OUT CHAR8        **Result,
  OUT UINTN        *ResultSize
  )
{
  UINTN  Length;
  UINTN  Nuls;
  UINTN  Start;
  UINTN  End;
  UINTN    Out;
  BOOLEAN  Kept;
  CHAR8    *Buffer;

  if (Current == NULL) {
    CurrentSize = 0;
  }

  //
  // Text part and trailing NULs.
  //
  Length = CurrentSize;
  while ((Length > 0) && (Current[Length - 1] == '\0')) {
    --Length;
  }

  Nuls = CurrentSize - Length;

  if (Length == 0) {
    Current = VMWNV_REVPATCH_DEFAULT;
    Length  = sizeof (VMWNV_REVPATCH_DEFAULT) - 1;
  }

  //
  // Output is never longer than the input plus ",novmm", the NULs and our
  // extra terminator.
  //
  Buffer = AllocatePool (Length + sizeof (VMWNV_CLOAK_FLAG) + Nuls + 1);
  if (Buffer == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Out  = 0;
  Kept = FALSE;
  for (Start = 0; Start <= Length; Start = End + 1) {
    for (End = Start; (End < Length) && (Current[End] != ','); ++End) {
    }

    if (VmwIsCloakFlag (&Current[Start], End - Start)) {
      continue;
    }

    if (Kept) {
      Buffer[Out++] = ',';
    }

    CopyMem (&Buffer[Out], &Current[Start], End - Start);
    Out += End - Start;
    Kept = TRUE;
  }

  if (Cloak) {
    if (Kept) {
      Buffer[Out++] = ',';
    }

    CopyMem (&Buffer[Out], VMWNV_CLOAK_FLAG, sizeof (VMWNV_CLOAK_FLAG) - 1);
    Out += sizeof (VMWNV_CLOAK_FLAG) - 1;
  }

  //
  // Nothing left at all: report an empty value (the caller deletes the
  // variable) rather than a lone NUL.
  //
  if (Out > 0) {
    SetMem (&Buffer[Out], Nuls, '\0');
    Out += Nuls;
  }

  Buffer[Out] = '\0';
  *Result     = Buffer;
  *ResultSize = Out;
  return EFI_SUCCESS;
}
