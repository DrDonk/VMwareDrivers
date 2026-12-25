/** @file
  DebugLib instance that forwards output to OpenCore's OC_LOG_PROTOCOL.

  When the driver is loaded by OpenCore, messages land in the OpenCore log
  (opencore-*.txt, serial, console - whatever Misc > Debug enables), exactly
  like OpenCore's own drivers. Outside OpenCore it falls back to ConOut.

  Copyright (C) 2026-2027, David Parsons. All rights reserved.<BR>
  SPDX-License-Identifier: BSD-3-Clause
**/

#include <Uefi.h>

#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DebugPrintErrorLevelLib.h>
#include <Library/PcdLib.h>
#include <Library/PrintLib.h>

#include <Protocol/OcLog.h>

#define MAX_DEBUG_MESSAGE_LENGTH  0x200

STATIC EFI_SYSTEM_TABLE  *mDebugST     = NULL;
STATIC OC_LOG_PROTOCOL   *mOcLog       = NULL;
STATIC BOOLEAN           mOcLogLocated = FALSE;

EFI_STATUS
EFIAPI
OcLogDebugLibConstructor (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  mDebugST = SystemTable;
  return EFI_SUCCESS;
}

STATIC
OC_LOG_PROTOCOL *
GetOcLog (
  VOID
  )
{
  EFI_STATUS       Status;
  OC_LOG_PROTOCOL  *OcLog;

  if (!mOcLogLocated && (mDebugST != NULL) && (mDebugST->BootServices != NULL)) {
    mOcLogLocated = TRUE;
    Status        = mDebugST->BootServices->LocateProtocol (&gOcLogProtocolGuid, NULL, (VOID **)&OcLog);
    if (!EFI_ERROR (Status) && ((OcLog->Revision >> 16) == OC_LOG_REVISION_MAJOR)) {
      mOcLog = OcLog;
    }
  }

  return mOcLog;
}

/**
  Hand a preformatted line to OpenCore without passing a VA_LIST across the
  module boundary (see Include/Protocol/OcLog.h): '%' is escaped so the line
  can be used as a format string with no arguments, and Marker is NULL.
**/
STATIC
VOID
OcLogAddLine (
  IN OC_LOG_PROTOCOL  *OcLog,
  IN UINTN            ErrorLevel,
  IN CONST CHAR8      *Line
  )
{
  CHAR8  Escaped[MAX_DEBUG_MESSAGE_LENGTH * 2];
  UINTN  Index;

  Index = 0;
  while (*Line != '\0' && Index < sizeof (Escaped) - 2) {
    if (*Line == '%') {
      Escaped[Index++] = '%';
    }

    Escaped[Index++] = *Line++;
  }

  Escaped[Index] = '\0';
  OcLog->AddEntry (OcLog, ErrorLevel, Escaped, NULL);
}

STATIC
VOID
EmitLine (
  IN UINTN        ErrorLevel,
  IN CONST CHAR8  *Line
  )
{
  OC_LOG_PROTOCOL  *OcLog;
  CHAR16           Buffer[MAX_DEBUG_MESSAGE_LENGTH];

  OcLog = GetOcLog ();
  if (OcLog != NULL) {
    OcLogAddLine (OcLog, ErrorLevel, Line);
    return;
  }

  if ((mDebugST != NULL) && (mDebugST->ConOut != NULL)) {
    UnicodeSPrintAsciiFormat (Buffer, sizeof (Buffer), "%a", Line);
    mDebugST->ConOut->OutputString (mDebugST->ConOut, Buffer);
  }
}

STATIC
VOID
DebugPrintMarker (
  IN UINTN        ErrorLevel,
  IN CONST CHAR8  *Format,
  IN VA_LIST      VaListMarker,
  IN BASE_LIST    BaseListMarker
  )
{
  CHAR8  Buffer[MAX_DEBUG_MESSAGE_LENGTH];

  ASSERT (Format != NULL);

  if ((ErrorLevel & GetDebugPrintErrorLevel ()) == 0) {
    return;
  }

  if (BaseListMarker == NULL) {
    AsciiVSPrint (Buffer, sizeof (Buffer), Format, VaListMarker);
  } else {
    AsciiBSPrint (Buffer, sizeof (Buffer), Format, BaseListMarker);
  }

  EmitLine (ErrorLevel, Buffer);
}

VOID
EFIAPI
DebugPrint (
  IN UINTN        ErrorLevel,
  IN CONST CHAR8  *Format,
  ...
  )
{
  VA_LIST  Marker;

  VA_START (Marker, Format);
  DebugVPrint (ErrorLevel, Format, Marker);
  VA_END (Marker);
}

VOID
EFIAPI
DebugVPrint (
  IN UINTN        ErrorLevel,
  IN CONST CHAR8  *Format,
  IN VA_LIST      VaListMarker
  )
{
  DebugPrintMarker (ErrorLevel, Format, VaListMarker, NULL);
}

VOID
EFIAPI
DebugBPrint (
  IN UINTN        ErrorLevel,
  IN CONST CHAR8  *Format,
  IN BASE_LIST    BaseListMarker
  )
{
  DebugPrintMarker (ErrorLevel, Format, NULL, BaseListMarker);
}

VOID
EFIAPI
DebugAssert (
  IN CONST CHAR8  *FileName,
  IN UINTN        LineNumber,
  IN CONST CHAR8  *Description
  )
{
  CHAR8  Buffer[MAX_DEBUG_MESSAGE_LENGTH];

  AsciiSPrint (
    Buffer,
    sizeof (Buffer),
    "ASSERT [%a] %a(%u): %a\n",
    gEfiCallerBaseName,
    FileName,
    (UINT32)LineNumber,
    Description
    );
  EmitLine (DEBUG_ERROR, Buffer);

  if ((PcdGet8 (PcdDebugPropertyMask) & DEBUG_PROPERTY_ASSERT_BREAKPOINT_ENABLED) != 0) {
    CpuBreakpoint ();
  } else if ((PcdGet8 (PcdDebugPropertyMask) & DEBUG_PROPERTY_ASSERT_DEADLOOP_ENABLED) != 0) {
    CpuDeadLoop ();
  }
}

VOID *
EFIAPI
DebugClearMemory (
  OUT VOID  *Buffer,
  IN  UINTN  Length
  )
{
  ASSERT (Buffer != NULL);
  return SetMem (Buffer, Length, PcdGet8 (PcdDebugClearMemoryValue));
}

BOOLEAN
EFIAPI
DebugAssertEnabled (
  VOID
  )
{
  return (BOOLEAN)((PcdGet8 (PcdDebugPropertyMask) & DEBUG_PROPERTY_DEBUG_ASSERT_ENABLED) != 0);
}

BOOLEAN
EFIAPI
DebugPrintEnabled (
  VOID
  )
{
  return (BOOLEAN)((PcdGet8 (PcdDebugPropertyMask) & DEBUG_PROPERTY_DEBUG_PRINT_ENABLED) != 0);
}

BOOLEAN
EFIAPI
DebugCodeEnabled (
  VOID
  )
{
  return (BOOLEAN)((PcdGet8 (PcdDebugPropertyMask) & DEBUG_PROPERTY_DEBUG_CODE_ENABLED) != 0);
}

BOOLEAN
EFIAPI
DebugClearMemoryEnabled (
  VOID
  )
{
  return (BOOLEAN)((PcdGet8 (PcdDebugPropertyMask) & DEBUG_PROPERTY_CLEAR_MEMORY_ENABLED) != 0);
}

BOOLEAN
EFIAPI
DebugPrintLevelEnabled (
  IN  CONST UINTN  ErrorLevel
  )
{
  return (BOOLEAN)((ErrorLevel & PcdGet32 (PcdFixedDebugPrintErrorLevel)) != 0);
}
