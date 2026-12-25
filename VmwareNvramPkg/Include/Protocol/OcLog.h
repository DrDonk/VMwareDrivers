/** @file
  Minimal consumer view of OpenCore's OC_LOG_PROTOCOL.

  Only the fields up to AddEntry are declared; that prefix of the structure
  has been stable across OpenCore 1.x (protocol major revision 1). The
  authoritative definition is OpenCorePkg/Include/Acidanthera/Protocol/OcLog.h.

  Copyright (C) 2026-2027, David Parsons. All rights reserved.<BR>
  SPDX-License-Identifier: BSD-3-Clause
**/

#ifndef VMWARE_NVRAM_OC_LOG_H
#define VMWARE_NVRAM_OC_LOG_H

#include <Uefi.h>

#define OC_LOG_PROTOCOL_GUID \
  { 0xDBB6008F, 0x89E4, 0x4272, { 0x98, 0x81, 0xCE, 0x3A, 0xFD, 0x97, 0x24, 0xD0 } }

///
/// Accepted protocol major revision (OC_LOG_REVISION >> 16).
///
#define OC_LOG_REVISION_MAJOR  0x01U

typedef struct OC_LOG_PROTOCOL_ OC_LOG_PROTOCOL;

//
// The real prototype takes `IN VA_LIST Marker`. VA_LIST is NOT ABI-stable
// across EDK II toolchains: OpenCore release binaries are built with XCODE5
// (clang, x86_64-pc-win32-macho, NO_MSABI_VA_FUNCS), where VA_LIST is a
// 24-byte array type and the parameter decays to a pointer to that object.
// GCC/CLANGPDB builds use a plain MS `char *`. Passing one to the other makes
// OpenCore dereference the wrong level and #GP.
//
// So Marker is declared as an opaque pointer-sized value here, and callers
// must only pass a FormatString with no conversion specifiers (escape '%' as
// "%%") and Marker = NULL, so it is never read.
//
typedef
EFI_STATUS
(EFIAPI *OC_LOG_ADD_ENTRY)(
  IN OC_LOG_PROTOCOL  *This,
  IN UINTN            ErrorLevel,
  IN CONST CHAR8      *FormatString,
  IN VOID             *MarkerMustBeUnused
  );

struct OC_LOG_PROTOCOL_ {
  UINT32              Revision;
  UINTN               Reserved;
  OC_LOG_ADD_ENTRY    AddEntry;
  //
  // GetLog, SaveLog, ResetTimers, ... follow; not used here.
  //
};

extern EFI_GUID  gOcLogProtocolGuid;

#endif // VMWARE_NVRAM_OC_LOG_H
