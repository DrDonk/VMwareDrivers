/** @file
  Minimal consumer view of OpenCore's OC_INTERFACE_PROTOCOL.

  OpenCore calls PopulateContext on this protocol just before running the boot
  picker, but only when Misc > Boot > PickerMode is "External". OpenCanopy
  installs it to provide the graphical picker.

  Only what VmwareTimeout needs is declared. The authoritative definitions are
  OpenCorePkg/Include/Acidanthera/Protocol/OcInterface.h and
  OpenCorePkg/Include/Acidanthera/Library/OcBootManagementLib.h.

  Copyright (C) 2026-2027, David Parsons. All rights reserved.<BR>
  SPDX-License-Identifier: BSD-3-Clause
**/

#ifndef VMWARE_OC_INTERFACE_H
#define VMWARE_OC_INTERFACE_H

#include <Uefi.h>

#define OC_INTERFACE_PROTOCOL_GUID \
  { 0x53027CDF, 0x3A89, 0x4255, { 0xAE, 0x29, 0xD6, 0x66, 0x6E, 0xFE, 0x99, 0xEF } }

///
/// OC_INTERFACE_REVISION this header matches (OpenCore 1.0.x). OpenCore only
/// accepts an interface whose Revision equals its own.
///
#define OC_INTERFACE_REVISION  9

///
/// The start of OC_PICKER_CONTEXT, identical for every revision listed in
/// VmwareTimeout's known-revision table. Nothing after TimeoutSeconds is
/// touched, so the rest of the (large) structure doesn't need to be declared.
///
typedef struct {
  UINT32    ScanPolicy;
  UINT32    DmgLoading;         ///< OC_DMG_LOADING_SUPPORT (enum, 4 bytes)
  UINT32    TimeoutSeconds;     ///< 0 = wait forever
  //
  // TakeoffDelay, PickerCommand, ... follow; not used here.
  //
} OC_PICKER_CONTEXT_PREFIX;

typedef struct OC_INTERFACE_PROTOCOL_ OC_INTERFACE_PROTOCOL;

typedef
EFI_STATUS
(EFIAPI *OC_POPULATE_CONTEXT)(
  IN     OC_INTERFACE_PROTOCOL     *This,
  IN     VOID                      *Storage,    ///< OC_STORAGE_CONTEXT, opaque here
  IN OUT OC_PICKER_CONTEXT_PREFIX  *Picker      ///< OC_PICKER_CONTEXT
  );

struct OC_INTERFACE_PROTOCOL_ {
  UINT32                 Revision;
  OC_POPULATE_CONTEXT    PopulateContext;
};

extern EFI_GUID  gOcInterfaceProtocolGuid;

#endif // VMWARE_OC_INTERFACE_H
