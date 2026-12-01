/** @file
  VMware backdoor RPCI client (low-bandwidth channel only). VmwareRpcLib.

  Protocol constants follow open-vm-tools backdoor_def.h / guest_msg_def.h.

  Copyright (C) 2026, DrDonk. All rights reserved.<BR>
  SPDX-License-Identifier: BSD-3-Clause
**/

#include <Uefi.h>

#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/VmwareRpcLib.h>

#define VMW_BDOOR_MAGIC           0x564D5868U ///< 'VMXh'
#define VMW_BDOOR_PORT            0x5658U     ///< 'VX'
#define VMW_BDOOR_CMD_GETVERSION  10U
#define VMW_BDOOR_CMD_MESSAGE     30U

#define VMW_MSG_TYPE_OPEN         0U
#define VMW_MSG_TYPE_SENDSIZE     1U
#define VMW_MSG_TYPE_SENDPAYLOAD  2U
#define VMW_MSG_TYPE_RECVSIZE     3U
#define VMW_MSG_TYPE_RECVPAYLOAD  4U
#define VMW_MSG_TYPE_RECVSTATUS   5U
#define VMW_MSG_TYPE_CLOSE        6U

#define VMW_MSG_STATUS_SUCCESS  0x0001U
#define VMW_MSG_STATUS_DORECV   0x0002U
#define VMW_MSG_STATUS_CPT      0x0010U ///< Checkpoint occurred, retry the message.

#define VMW_RPCI_PROTOCOL         0x49435052U ///< 'RPCI'
#define VMW_GUESTMSG_FLAG_COOKIE  0x80000000U

#define VMW_RPC_RETRIES  3U

//
// "VMwareVMware" in CPUID 0x40000000 EBX:ECX:EDX.
//
#define VMW_CPUID_SIG_EBX  0x61774D56U
#define VMW_CPUID_SIG_ECX  0x4D566572U
#define VMW_CPUID_SIG_EDX  0x65726177U

#define VMW_STATUS(Regs)  ((UINT16)((Regs)->Ecx >> 16))
#define VMW_DXHIGH(Regs)  ((UINT16)((Regs)->Edx >> 16))

STATIC
VOID
VmwMessageCall (
  IN     CONST VMW_RPC_CHANNEL  *Channel,
  IN     UINT32                 Type,
  IN     UINT32                 Ebx,
  OUT    VMW_BACKDOOR_REGS      *Regs
  )
{
  Regs->Eax = VMW_BDOOR_MAGIC;
  Regs->Ebx = Ebx;
  Regs->Ecx = (Type << 16) | VMW_BDOOR_CMD_MESSAGE;
  Regs->Edx = ((UINT32)Channel->Id << 16) | VMW_BDOOR_PORT;
  Regs->Esi = Channel->CookieHigh;
  Regs->Edi = Channel->CookieLow;
  VmwBackdoorInOut (Regs);
}

BOOLEAN
VmwBackdoorIsPresent (
  VOID
  )
{
  UINT32             Eax;
  UINT32             Ebx;
  UINT32             Ecx;
  UINT32             Edx;
  VMW_BACKDOOR_REGS  Regs;

  //
  // If a hypervisor is advertised it must be VMware. If none is advertised we
  // still probe: macOS VMs frequently run with hypervisor.cpuid.v0 = "FALSE".
  // On real hardware an unclaimed port read returns all ones and the magic
  // check below fails.
  //
  AsmCpuid (1, NULL, NULL, &Ecx, NULL);
  if ((Ecx & BIT31) != 0) {
    AsmCpuid (0x40000000, &Eax, &Ebx, &Ecx, &Edx);
    if (  (Ebx != VMW_CPUID_SIG_EBX)
       || (Ecx != VMW_CPUID_SIG_ECX)
       || (Edx != VMW_CPUID_SIG_EDX))
    {
      DEBUG ((DEBUG_INFO, "VMNV: Hypervisor is not VMware\n"));
      return FALSE;
    }
  }

  Regs.Eax = VMW_BDOOR_MAGIC;
  Regs.Ebx = ~VMW_BDOOR_MAGIC;
  Regs.Ecx = VMW_BDOOR_CMD_GETVERSION;
  Regs.Edx = VMW_BDOOR_PORT;
  Regs.Esi = 0;
  Regs.Edi = 0;
  VmwBackdoorInOut (&Regs);

  if ((Regs.Ebx != VMW_BDOOR_MAGIC) || (Regs.Eax == MAX_UINT32)) {
    DEBUG ((DEBUG_INFO, "VMNV: Backdoor not available\n"));
    return FALSE;
  }

  DEBUG ((DEBUG_INFO, "VMNV: Backdoor version %u, product %u\n", Regs.Eax, Regs.Ecx));
  return TRUE;
}

EFI_STATUS
VmwRpcOpen (
  OUT VMW_RPC_CHANNEL  *Channel
  )
{
  VMW_BACKDOOR_REGS  Regs;
  UINT32             Flags;

  ZeroMem (Channel, sizeof (*Channel));

  //
  // Prefer a cookie-protected channel; fall back for very old hosts.
  //
  Flags = VMW_GUESTMSG_FLAG_COOKIE;
  while (TRUE) {
    VmwMessageCall (Channel, VMW_MSG_TYPE_OPEN, VMW_RPCI_PROTOCOL | Flags, &Regs);
    if ((VMW_STATUS (&Regs) & VMW_MSG_STATUS_SUCCESS) != 0) {
      break;
    }

    if (Flags == 0) {
      DEBUG ((DEBUG_WARN, "VMNV: Failed to open RPCI channel\n"));
      return EFI_DEVICE_ERROR;
    }

    Flags = 0;
  }

  Channel->Id = VMW_DXHIGH (&Regs);
  if (Flags != 0) {
    Channel->CookieHigh = Regs.Esi;
    Channel->CookieLow  = Regs.Edi;
  }

  Channel->Open = TRUE;
  return EFI_SUCCESS;
}

VOID
VmwRpcClose (
  IN OUT VMW_RPC_CHANNEL  *Channel
  )
{
  VMW_BACKDOOR_REGS  Regs;

  if (Channel->Open) {
    VmwMessageCall (Channel, VMW_MSG_TYPE_CLOSE, 0, &Regs);
    Channel->Open = FALSE;
  }
}

/**
  Translate a failed status into EFI_ABORTED (retryable checkpoint) or EFI_DEVICE_ERROR.
**/
STATIC
EFI_STATUS
VmwStatusToEfi (
  IN CONST VMW_BACKDOOR_REGS  *Regs
  )
{
  return ((VMW_STATUS (Regs) & VMW_MSG_STATUS_CPT) != 0) ? EFI_ABORTED : EFI_DEVICE_ERROR;
}

STATIC
EFI_STATUS
VmwRpcSend (
  IN CONST VMW_RPC_CHANNEL  *Channel,
  IN CONST UINT8            *Buffer,
  IN UINT32                 Size
  )
{
  VMW_BACKDOOR_REGS  Regs;
  UINT32             Chunk;
  UINT32             Word;

  VmwMessageCall (Channel, VMW_MSG_TYPE_SENDSIZE, Size, &Regs);
  if ((VMW_STATUS (&Regs) & VMW_MSG_STATUS_SUCCESS) == 0) {
    return VmwStatusToEfi (&Regs);
  }

  while (Size > 0) {
    Chunk = MIN (Size, sizeof (UINT32));
    Word  = 0;
    CopyMem (&Word, Buffer, Chunk);

    VmwMessageCall (Channel, VMW_MSG_TYPE_SENDPAYLOAD, Word, &Regs);
    if ((VMW_STATUS (&Regs) & VMW_MSG_STATUS_SUCCESS) == 0) {
      return VmwStatusToEfi (&Regs);
    }

    Buffer += Chunk;
    Size   -= Chunk;
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
VmwRpcReceive (
  IN  CONST VMW_RPC_CHANNEL  *Channel,
  OUT CHAR8                  **Reply,
  OUT UINT32                 *ReplySize
  )
{
  VMW_BACKDOOR_REGS  Regs;
  UINT32             Size;
  UINT32             Offset;
  UINT32             Chunk;
  CHAR8              *Buffer;

  *Reply     = NULL;
  *ReplySize = 0;

  VmwMessageCall (Channel, VMW_MSG_TYPE_RECVSIZE, 0, &Regs);
  if ((VMW_STATUS (&Regs) & VMW_MSG_STATUS_SUCCESS) == 0) {
    return VmwStatusToEfi (&Regs);
  }

  if ((VMW_STATUS (&Regs) & VMW_MSG_STATUS_DORECV) == 0) {
    //
    // No reply pending. RPCI always replies, so treat as an error.
    //
    return EFI_DEVICE_ERROR;
  }

  if (VMW_DXHIGH (&Regs) != VMW_MSG_TYPE_SENDSIZE) {
    return EFI_PROTOCOL_ERROR;
  }

  Size = Regs.Ebx;
  if (Size > VMW_RPC_MAX_REPLY_SIZE) {
    DEBUG ((DEBUG_WARN, "VMNV: RPC reply too large (%u bytes)\n", Size));
    return EFI_BAD_BUFFER_SIZE;
  }

  Buffer = AllocateZeroPool (Size + 1);
  if (Buffer == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  for (Offset = 0; Offset < Size; Offset += Chunk) {
    VmwMessageCall (Channel, VMW_MSG_TYPE_RECVPAYLOAD, VMW_MSG_STATUS_SUCCESS, &Regs);
    if ((VMW_STATUS (&Regs) & VMW_MSG_STATUS_SUCCESS) == 0) {
      FreePool (Buffer);
      return VmwStatusToEfi (&Regs);
    }

    if (VMW_DXHIGH (&Regs) != VMW_MSG_TYPE_SENDPAYLOAD) {
      FreePool (Buffer);
      return EFI_PROTOCOL_ERROR;
    }

    Chunk = MIN (Size - Offset, sizeof (UINT32));
    CopyMem (&Buffer[Offset], &Regs.Ebx, Chunk);
  }

  VmwMessageCall (Channel, VMW_MSG_TYPE_RECVSTATUS, VMW_MSG_STATUS_SUCCESS, &Regs);
  if ((VMW_STATUS (&Regs) & VMW_MSG_STATUS_SUCCESS) == 0) {
    FreePool (Buffer);
    return VmwStatusToEfi (&Regs);
  }

  *Reply     = Buffer;
  *ReplySize = Size;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
VmwRpcCall (
  IN  CONST VMW_RPC_CHANNEL  *Channel,
  IN  CONST CHAR8            *Request,
  OUT CHAR8                  **Reply,
  OUT UINT32                 *ReplySize
  )
{
  EFI_STATUS  Status;
  UINT32      Attempt;

  Status = EFI_DEVICE_ERROR;
  for (Attempt = 0; Attempt < VMW_RPC_RETRIES; ++Attempt) {
    Status = VmwRpcSend (Channel, (CONST UINT8 *)Request, (UINT32)AsciiStrLen (Request));
    if (!EFI_ERROR (Status)) {
      Status = VmwRpcReceive (Channel, Reply, ReplySize);
    }

    if (Status != EFI_ABORTED) {
      break;
    }
  }

  return Status;
}

EFI_STATUS
VmwGuestInfoGet (
  IN OUT VMW_RPC_CHANNEL  *Channel,
  IN     CONST CHAR8      *Key,
  OUT    CHAR8            **Value
  )
{
  EFI_STATUS  Status;
  CHAR8       Request[sizeof ("info-get ") + VMW_RPC_MAX_KEY_SIZE];
  CHAR8       *Reply;
  UINT32      ReplySize;
  UINTN       ValueSize;

  *Value = NULL;

  Status = AsciiStrCpyS (Request, sizeof (Request), "info-get ");
  if (!EFI_ERROR (Status)) {
    Status = AsciiStrCatS (Request, sizeof (Request), Key);
  }

  if (EFI_ERROR (Status)) {
    return EFI_INVALID_PARAMETER;
  }

  Status = VmwRpcCall (Channel, Request, &Reply, &ReplySize);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_WARN, "VMNV: RPC for %a failed - %r\n", Key, Status));
    return Status;
  }

  //
  // Reply is "1 <value>" on success, "0 <error text>" otherwise.
  //
  if ((ReplySize < 1) || (Reply[0] != '1')) {
    FreePool (Reply);
    return EFI_NOT_FOUND;
  }

  ValueSize = (ReplySize >= 2) ? ReplySize - 2 : 0;
  *Value    = AllocateCopyPool (ValueSize + 1, ReplySize >= 2 ? &Reply[2] : "");
  FreePool (Reply);

  if (*Value == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  (*Value)[ValueSize] = '\0';
  return EFI_SUCCESS;
}
