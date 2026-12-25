/** @file
  VMware backdoor and RPCI (guestinfo) access, shared by the VMware drivers.

  Copyright (C) 2026-2027, David Parsons. All rights reserved.<BR>
  SPDX-License-Identifier: BSD-3-Clause
**/

#ifndef VMWARE_RPC_LIB_H
#define VMWARE_RPC_LIB_H

#include <Uefi.h>

///
/// Longest guestinfo key accepted by VmwGuestInfoGet (including "guestinfo.").
///
#define VMW_RPC_MAX_KEY_SIZE  64U

///
/// Largest RPC reply accepted (value plus "1 " status prefix).
///
#define VMW_RPC_MAX_REPLY_SIZE  SIZE_64KB

//
// ---------------------------------------------------------------------------
// Backdoor / RPCI
// ---------------------------------------------------------------------------
//

#define VMW_BDOOR_MAGIC  0x564D5868U   ///< 'VMXh', in EAX for every backdoor call
#define VMW_BDOOR_PORT   0x5658U       ///< 'VX', in DX

typedef struct {
  UINT32    Eax;
  UINT32    Ebx;
  UINT32    Ecx;
  UINT32    Edx;
  UINT32    Esi;
  UINT32    Edi;
} VMW_BACKDOOR_REGS;

/**
  Execute IN EAX, DX on the VMware backdoor port with all six GPRs loaded
  from and stored back to Regs. Implemented in NASM per architecture.
**/
VOID
EFIAPI
VmwBackdoorInOut (
  IN OUT VMW_BACKDOOR_REGS  *Regs
  );

typedef struct {
  UINT16     Id;
  UINT32     CookieHigh;
  UINT32     CookieLow;
  BOOLEAN    Open;
} VMW_RPC_CHANNEL;

/**
  Detect a VMware hypervisor with a working backdoor.

  @retval TRUE   Backdoor answered BDOOR_CMD_GETVERSION.
  @retval FALSE  Not VMware, or backdoor disabled.
**/
BOOLEAN
VmwBackdoorIsPresent (
  VOID
  );

EFI_STATUS
VmwRpcOpen (
  OUT VMW_RPC_CHANNEL  *Channel
  );

VOID
VmwRpcClose (
  IN OUT VMW_RPC_CHANNEL  *Channel
  );

/**
  Read guestinfo.<Key> through RPCI "info-get".

  @param[in]   Channel  Open RPCI channel.
  @param[in]   Key      Full key, e.g. "guestinfo.oc4vm.nvram.0.value".
  @param[out]  Value    On success, pool-allocated NUL-terminated value. Caller frees.

  @retval EFI_SUCCESS     Key found (value may be the empty string).
  @retval EFI_NOT_FOUND   Key not set in the VMX / guestinfo store.
  @retval other           Transport error.
**/
EFI_STATUS
VmwGuestInfoGet (
  IN OUT VMW_RPC_CHANNEL  *Channel,
  IN     CONST CHAR8      *Key,
  OUT    CHAR8            **Value
  );

#endif // VMWARE_RPC_LIB_H
