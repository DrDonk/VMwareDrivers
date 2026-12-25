/** @file
  Host (libc) implementations of the BaseMemoryLib, MemoryAllocationLib and
  DebugLib functions used by the code under test. BaseLib itself is compiled
  from the real EDK II sources.

  Copyright (C) 2026-2027, David Parsons. All rights reserved.<BR>
  SPDX-License-Identifier: BSD-3-Clause
**/

#include <Uefi.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

VOID *EFIAPI CopyMem (VOID *Dst, CONST VOID *Src, UINTN Len)   { return memmove (Dst, Src, Len); }
VOID *EFIAPI SetMem (VOID *Buf, UINTN Len, UINT8 Val)          { return memset (Buf, Val, Len); }
VOID *EFIAPI ZeroMem (VOID *Buf, UINTN Len)                    { return memset (Buf, 0, Len); }
INTN EFIAPI  CompareMem (CONST VOID *A, CONST VOID *B, UINTN L) { return memcmp (A, B, L); }
BOOLEAN EFIAPI CompareGuid (CONST GUID *A, CONST GUID *B)      { return memcmp (A, B, sizeof (GUID)) == 0; }

VOID *EFIAPI AllocatePool (UINTN Size)                         { return malloc (Size ? Size : 1); }
VOID *EFIAPI AllocateZeroPool (UINTN Size)                     { return calloc (1, Size ? Size : 1); }
VOID EFIAPI  FreePool (VOID *Buffer)                           { free (Buffer); }

VOID *
EFIAPI
AllocateCopyPool (
  UINTN       Size,
  CONST VOID  *Src
  )
{
  VOID  *Buffer = AllocatePool (Size);

  return Buffer != NULL ? memcpy (Buffer, Src, Size) : NULL;
}

VOID
EFIAPI
DebugAssert (
  CONST CHAR8  *FileName,
  UINTN        LineNumber,
  CONST CHAR8  *Description
  )
{
  fprintf (stderr, "ASSERT %s(%u): %s\n", FileName, (unsigned)LineNumber, Description);
  abort ();
}

//
// Logging is off unless a test turns it on and hooks it (TestMouse checks
// that nothing is logged from timer context).
//
BOOLEAN  gHostDebugEnabled = FALSE;
VOID     (*gHostDebugHook)(UINTN ErrorLevel, CONST CHAR8 *Format) = NULL;

VOID EFIAPI DebugPrint (UINTN ErrorLevel, CONST CHAR8 *Format, ...) { if (gHostDebugHook != NULL) { gHostDebugHook (ErrorLevel, Format); } }
BOOLEAN EFIAPI DebugAssertEnabled (VOID)                   { return TRUE; }
BOOLEAN EFIAPI DebugPrintEnabled (VOID)                    { return gHostDebugEnabled; }
BOOLEAN EFIAPI DebugCodeEnabled (VOID)                     { return FALSE; }
BOOLEAN EFIAPI DebugClearMemoryEnabled (VOID)              { return FALSE; }
BOOLEAN EFIAPI DebugPrintLevelEnabled (CONST UINTN Level)  { return gHostDebugEnabled; }

GUID *
EFIAPI
CopyGuid (
  GUID        *Dst,
  CONST GUID  *Src
  )
{
  return memcpy (Dst, Src, sizeof (GUID));
}
