/** @file
  VMware absolute pointer ("vmmouse") for OpenCore.

  Publishes EFI_ABSOLUTE_POINTER_PROTOCOL from the VMware backdoor's absolute
  pointer commands, the same protocol the VMware Tools / Linux vmmouse driver
  uses. OpenCanopy reads absolute pointers directly, so the host cursor moves
  straight onto the picker with no click-to-grab and no drift.

  Protocol (backdoor port 0x5658, EAX = 'VMXh', ECX = command):
    41 ABSPOINTER_COMMAND  EBX = ENABLE / DISABLE / REQUEST_ABSOLUTE / ...
    40 ABSPOINTER_STATUS   EAX = words queued, or 0xFFFF0000 on error
    39 ABSPOINTER_DATA     EBX = words to read; one packet is 4 words:
                           EAX = flags and buttons, EBX = X, ECX = Y, EDX = wheel
  X and Y run from 0 to 0xFFFF across the VM's screen.

  The device is checked at load and then switched off again. It is switched
  into absolute mode when something first uses the protocol (so no stale
  clicks from before the picker are replayed), and off at ExitBootServices so
  the OS gets the normal mouse back.

  Copyright (C) 2026-2027, David Parsons. All rights reserved.<BR>
  SPDX-License-Identifier: BSD-3-Clause
**/

#include <Uefi.h>

#include <Protocol/AbsolutePointer.h>
#include <Protocol/DevicePath.h>

#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/VmwareRpcLib.h>

//
// Backdoor commands and ABSPOINTER_COMMAND sub-commands.
//
#define VMMS_CMD_DATA     39U
#define VMMS_CMD_STATUS   40U
#define VMMS_CMD_COMMAND  41U

#define VMMS_ENABLE            0x45414552U ///< also "read id": queues VMMS_VERSION_ID
#define VMMS_DISABLE           0x000000F5U
#define VMMS_REQUEST_ABSOLUTE  0x53424152U

#define VMMS_ERROR       0xFFFF0000U
#define VMMS_VERSION_ID  0x3442554AU

//
// First word of a packet.
//
#define VMMS_RELATIVE_PACKET  0x00010000U
#define VMMS_LEFT_BUTTON      0x20U
#define VMMS_RIGHT_BUTTON     0x10U

#define VMMS_WORDS_PER_PACKET  4U
#define VMMS_MAX_COORD         0xFFFFU

///
/// Packets handled per GetState call at most (as in the Linux driver).
///
#define VMMS_MAX_PACKETS  255U

///
/// Recovery messages logged at most; after that recoveries are counted only.
///
#define VMMS_MAX_RECOVERY_LOGS  3U

typedef struct {
  VENDOR_DEVICE_PATH          Vendor;
  EFI_DEVICE_PATH_PROTOCOL    End;
} VMMS_DEVICE_PATH;

typedef struct {
  EFI_ABSOLUTE_POINTER_PROTOCOL    Protocol;
  EFI_ABSOLUTE_POINTER_MODE        Mode;
  EFI_ABSOLUTE_POINTER_STATE       State;     ///< last state handed out
  EFI_HANDLE                       Handle;
  EFI_EVENT                        ExitBootServicesEvent;
  BOOLEAN                          Active;    ///< in absolute mode, queue being read
  BOOLEAN                          Failed;    ///< activation failed; GetState reports an error until Reset
  BOOLEAN                          HavePosition;
  UINT32                           Recoveries;
} VMMS_DEVICE;

STATIC VMMS_DEVICE  mDevice;

STATIC VMMS_DEVICE_PATH  mDevicePath = {
  {
    {
      HARDWARE_DEVICE_PATH,
      HW_VENDOR_DP,
      { (UINT8)sizeof (VENDOR_DEVICE_PATH), (UINT8)(sizeof (VENDOR_DEVICE_PATH) >> 8) }
    },
    // 579D1DBE-4ABA-4785-A2D1-4C78DD2351E2
    { 0x579D1DBE, 0x4ABA, 0x4785, { 0xA2, 0xD1, 0x4C, 0x78, 0xDD, 0x23, 0x51, 0xE2 } }
  },
  {
    END_DEVICE_PATH_TYPE,
    END_ENTIRE_DEVICE_PATH_SUBTYPE,
    { (UINT8)sizeof (EFI_DEVICE_PATH_PROTOCOL), 0 }
  }
};

/**
  One backdoor call. Returns EAX; Regs (optional) receives all registers.
**/
STATIC
UINT32
VmmsCall (
  IN  UINT32             Command,
  IN  UINT32             Argument,
  OUT VMW_BACKDOOR_REGS  *Regs  OPTIONAL
  )
{
  VMW_BACKDOOR_REGS  Local;

  ZeroMem (&Local, sizeof (Local));
  Local.Eax = VMW_BDOOR_MAGIC;
  Local.Ebx = Argument;
  Local.Ecx = Command;
  Local.Edx = VMW_BDOOR_PORT;
  VmwBackdoorInOut (&Local);
  if (Regs != NULL) {
    CopyMem (Regs, &Local, sizeof (Local));
  }

  return Local.Eax;
}

/**
  Switch the device off. This also empties its queue.
**/
STATIC
VOID
VmmsDisable (
  VOID
  )
{
  VmmsCall (VMMS_CMD_COMMAND, VMMS_DISABLE, NULL);
}

/**
  Switch the device on and check it answers with the vmmouse version id.
  It is disabled first, so the queue holds nothing but the id.

  @retval EFI_SUCCESS      Device present and enabled.
  @retval EFI_NOT_FOUND    No vmmouse device (nothing queued after enable).
  @retval EFI_UNSUPPORTED  Something answered, but not with the vmmouse id.
**/
STATIC
EFI_STATUS
VmmsEnable (
  OUT UINT32  *Answer  OPTIONAL
  )
{
  UINT32  Status;
  UINT32  Version;

  VmmsDisable ();
  VmmsCall (VMMS_CMD_COMMAND, VMMS_ENABLE, NULL);

  Status = VmmsCall (VMMS_CMD_STATUS, 0, NULL);
  if (Answer != NULL) {
    *Answer = Status;
  }

  if ((Status & 0xFFFFU) == 0) {
    return EFI_NOT_FOUND;
  }

  Version = VmmsCall (VMMS_CMD_DATA, 1, NULL);
  if (Answer != NULL) {
    *Answer = Version;
  }

  if (Version != VMMS_VERSION_ID) {
    VmmsDisable ();
    return EFI_UNSUPPORTED;
  }

  return EFI_SUCCESS;
}

/**
  Enable the device in absolute mode and start reading its queue.
**/
STATIC
EFI_STATUS
VmmsActivate (
  IN OUT VMMS_DEVICE  *Device
  )
{
  EFI_STATUS  Status;

  Status = VmmsEnable (NULL);
  if (EFI_ERROR (Status)) {
    Device->Active = FALSE;
    Device->Failed = TRUE;
    return Status;
  }

  VmmsCall (VMMS_CMD_COMMAND, VMMS_REQUEST_ABSOLUTE, NULL);
  Device->Active = TRUE;
  Device->Failed = FALSE;
  return EFI_SUCCESS;
}

/**
  The device reported an error (queue overflow, bad length): start it again,
  as the Linux driver does by reconnecting.
**/
STATIC
VOID
VmmsRecover (
  IN OUT VMMS_DEVICE  *Device,
  IN     UINT32       Status
  )
{
  EFI_STATUS  Result;

  ++Device->Recoveries;
  Result = VmmsActivate (Device);
  if (Device->Recoveries <= VMMS_MAX_RECOVERY_LOGS) {
    DEBUG ((DEBUG_WARN, "VMMS: device status 0x%08x, restarted - %r\n", Status, Result));
  }
}

/**
  Read queued packets into Device->State.

  Motion is merged, but reading stops after a packet that changes the
  buttons, so every press and release is handed out separately: a quick
  click is never merged away.

  @retval TRUE   State changed.
  @retval FALSE  Nothing new.
**/
STATIC
BOOLEAN
VmmsReadPackets (
  IN OUT VMMS_DEVICE  *Device
  )
{
  UINT32             Count;
  UINT32             Status;
  UINT32             Buttons;
  BOOLEAN            Changed;
  VMW_BACKDOOR_REGS  Regs;

  Changed = FALSE;
  for (Count = 0; Count < VMMS_MAX_PACKETS; ++Count) {
    Status = VmmsCall (VMMS_CMD_STATUS, 0, NULL);
    if ((Status & VMMS_ERROR) == VMMS_ERROR) {
      VmmsRecover (Device, Status);
      break;
    }

    if ((Status & 0xFFFFU) == 0) {
      break;
    }

    if ((Status & 0xFFFFU) % VMMS_WORDS_PER_PACKET != 0) {
      VmmsRecover (Device, Status);
      break;
    }

    VmmsCall (VMMS_CMD_DATA, VMMS_WORDS_PER_PACKET, &Regs);

    Buttons = 0;
    if ((Regs.Eax & VMMS_LEFT_BUTTON) != 0) {
      Buttons |= EFI_ABSP_TouchActive;
    }

    if ((Regs.Eax & VMMS_RIGHT_BUTTON) != 0) {
      Buttons |= EFI_ABS_AltActive;
    }

    //
    // A relative packet (the host is in relative mode) carries deltas, not
    // a position: keep its buttons, ignore its motion.
    //
    if ((Regs.Eax & VMMS_RELATIVE_PACKET) == 0) {
      Device->State.CurrentX = MIN (Regs.Ebx, VMMS_MAX_COORD);
      Device->State.CurrentY = MIN (Regs.Ecx, VMMS_MAX_COORD);
      Device->HavePosition   = TRUE;
      Changed                = TRUE;
    }

    if (Buttons != Device->State.ActiveButtons) {
      Device->State.ActiveButtons = Buttons;
      Changed                     = TRUE;
      break;
    }
  }

  //
  // Nothing to hand out before the first position: a consumer would
  // otherwise jump the cursor to the corner.
  //
  return Changed && Device->HavePosition;
}

/**
  Start reading on first use. Returns FALSE if the device can't be used.
**/
STATIC
BOOLEAN
VmmsEnsureActive (
  IN OUT VMMS_DEVICE  *Device
  )
{
  EFI_STATUS  Status;

  if (Device->Active) {
    return TRUE;
  }

  if (Device->Failed) {
    return FALSE;
  }

  Status = VmmsActivate (Device);
  DEBUG ((
    EFI_ERROR (Status) ? DEBUG_WARN : DEBUG_INFO,
    "VMMS: absolute mode on first use - %r\n",
    Status
    ));
  return !EFI_ERROR (Status);
}

STATIC
EFI_STATUS
EFIAPI
VmmsGetState (
  IN     EFI_ABSOLUTE_POINTER_PROTOCOL  *This,
  IN OUT EFI_ABSOLUTE_POINTER_STATE     *State
  )
{
  EFI_TPL     OldTpl;
  EFI_STATUS  Status;

  if ((This == NULL) || (State == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  //
  // OpenCanopy polls from a timer and ConSplitter may poll too: keep the
  // backdoor sequence and the state from interleaving.
  //
  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);

  if (!VmmsEnsureActive (&mDevice)) {
    Status = EFI_DEVICE_ERROR;
  } else if (VmmsReadPackets (&mDevice)) {
    CopyMem (State, &mDevice.State, sizeof (*State));
    Status = EFI_SUCCESS;
  } else {
    Status = mDevice.Active ? EFI_NOT_READY : EFI_DEVICE_ERROR;
  }

  gBS->RestoreTPL (OldTpl);
  return Status;
}

STATIC
EFI_STATUS
EFIAPI
VmmsReset (
  IN EFI_ABSOLUTE_POINTER_PROTOCOL  *This,
  IN BOOLEAN                        ExtendedVerification
  )
{
  EFI_TPL     OldTpl;
  EFI_STATUS  Status;

  if (This == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
  ZeroMem (&mDevice.State, sizeof (mDevice.State));
  mDevice.HavePosition = FALSE;
  Status               = VmmsActivate (&mDevice);
  gBS->RestoreTPL (OldTpl);

  return EFI_ERROR (Status) ? EFI_DEVICE_ERROR : EFI_SUCCESS;
}

/**
  WaitForInput: signalled when packets are queued. Reading happens in GetState.
**/
STATIC
VOID
EFIAPI
VmmsWaitForInput (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  UINT32  Status;

  if (!VmmsEnsureActive (&mDevice)) {
    return;
  }

  Status = VmmsCall (VMMS_CMD_STATUS, 0, NULL);
  if (((Status & VMMS_ERROR) != VMMS_ERROR) && ((Status & 0xFFFFU) >= VMMS_WORDS_PER_PACKET)) {
    gBS->SignalEvent (Event);
  }
}

/**
  Hand the mouse back before the OS starts: in absolute mode VMware sends the
  pointer here, and the OS's own mouse would stay still.
**/
STATIC
VOID
EFIAPI
VmmsExitBootServices (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  VmmsDisable ();
  mDevice.Active = FALSE;
}

EFI_STATUS
EFIAPI
UefiMain (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS  Status;
  UINT32      Answer;

  //
  // Always EFI_SUCCESS: an error from a driver can halt OpenCore (HaltLevel).
  //
  if (!VmwBackdoorIsPresent ()) {
    DEBUG ((DEBUG_INFO, "VMMS: no VMware backdoor - nothing to do\n"));
    return EFI_SUCCESS;
  }

  Status = VmmsEnable (&Answer);
  VmmsDisable ();
  if (EFI_ERROR (Status)) {
    DEBUG ((
      DEBUG_WARN,
      "VMMS: no vmmouse device (answer 0x%08x, %r) - is vmmouse.present FALSE?\n",
      Answer,
      Status
      ));
    return EFI_SUCCESS;
  }

  ZeroMem (&mDevice, sizeof (mDevice));
  mDevice.Protocol.Reset    = VmmsReset;
  mDevice.Protocol.GetState = VmmsGetState;
  mDevice.Protocol.Mode     = &mDevice.Mode;
  //
  // The device sends 0..0xFFFF, but the maximum is given as 0x10000:
  // OpenCanopy maps the maximum to the screen width itself, one pixel past
  // the edge, which trips its "inside the screen" check. With 0x10000 the
  // right and bottom edge land on the last pixel.
  //
  mDevice.Mode.AbsoluteMinX = 0;
  mDevice.Mode.AbsoluteMinY = 0;
  mDevice.Mode.AbsoluteMaxX = VMMS_MAX_COORD + 1;
  mDevice.Mode.AbsoluteMaxY = VMMS_MAX_COORD + 1;
  mDevice.Mode.Attributes   = EFI_ABSP_SupportsAltActive;

  Status = gBS->CreateEvent (
                  EVT_NOTIFY_WAIT,
                  TPL_NOTIFY,
                  VmmsWaitForInput,
                  NULL,
                  &mDevice.Protocol.WaitForInput
                  );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_WARN, "VMMS: WaitForInput event - %r\n", Status));
    return EFI_SUCCESS;
  }

  Status = gBS->CreateEvent (
                  EVT_SIGNAL_EXIT_BOOT_SERVICES,
                  TPL_NOTIFY,
                  VmmsExitBootServices,
                  NULL,
                  &mDevice.ExitBootServicesEvent
                  );
  if (EFI_ERROR (Status)) {
    //
    // Without it the OS would not get its mouse back: don't install.
    //
    DEBUG ((DEBUG_WARN, "VMMS: ExitBootServices event - %r\n", Status));
    gBS->CloseEvent (mDevice.Protocol.WaitForInput);
    return EFI_SUCCESS;
  }

  Status = gBS->InstallMultipleProtocolInterfaces (
                  &mDevice.Handle,
                  &gEfiDevicePathProtocolGuid,
                  &mDevicePath,
                  &gEfiAbsolutePointerProtocolGuid,
                  &mDevice.Protocol,
                  NULL
                  );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_WARN, "VMMS: install - %r\n", Status));
    gBS->CloseEvent (mDevice.ExitBootServicesEvent);
    gBS->CloseEvent (mDevice.Protocol.WaitForInput);
    return EFI_SUCCESS;
  }

  //
  // Let the console splitter take the device in, so it also reaches
  // consumers that use the ConIn handle's absolute pointer.
  //
  Status = gBS->ConnectController (mDevice.Handle, NULL, NULL, TRUE);
  DEBUG ((DEBUG_INFO, "VMMS: absolute pointer installed (connect - %r)\n", Status));
  return EFI_SUCCESS;
}
