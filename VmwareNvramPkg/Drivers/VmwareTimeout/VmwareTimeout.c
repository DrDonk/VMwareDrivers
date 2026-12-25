/** @file
  Set the OpenCore boot picker timeout from the VMware .vmx file.

    guestinfo.oc4vm.timeout = "5"        seconds; "0" = wait forever

  OpenCore reads config.plist before it loads any driver, so the value can't
  be changed there. Instead this driver uses OpenCore's own extension point:
  with Misc > Boot > PickerMode = External, OpenCore calls
  OC_INTERFACE_PROTOCOL.PopulateContext with the live picker context just
  before showing the picker. OpenCanopy provides that protocol.

  The driver wraps OpenCanopy's protocol instance: the wrapper sets
  TimeoutSeconds and then calls OpenCanopy's PopulateContext unchanged. The
  order in UEFI > Drivers doesn't matter: if OpenCanopy isn't loaded yet, a
  protocol notification wraps it when it appears. It never installs its own
  interface in front of OpenCanopy (OpenCanopy refuses to load if one exists),
  except with the --standalone argument for setups without OpenCanopy.

  The wrapper reports OpenCanopy's own Revision, so OpenCore accepts it as
  before. TimeoutSeconds is only written for interface revisions whose
  OC_PICKER_CONTEXT layout is known; otherwise everything passes through
  untouched and a warning is logged.

  Copyright (C) 2026-2027, David Parsons. All rights reserved.<BR>
  SPDX-License-Identifier: BSD-3-Clause
**/

#include <Uefi.h>

#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/VmwareRpcLib.h>

#include <Protocol/LoadedImage.h>
#include <Protocol/OcInterface.h>

#define VMWT_TIMEOUT_KEY  "guestinfo.oc4vm.timeout"

///
/// OC_INTERFACE_REVISION values whose OC_PICKER_CONTEXT starts with
/// ScanPolicy, DmgLoading, TimeoutSeconds (see Protocol/OcInterface.h).
///
STATIC CONST UINT32  mKnownRevisions[] = { 9 };

STATIC UINT32                 mTimeout;
STATIC OC_INTERFACE_PROTOCOL  *mOriginal = NULL;
STATIC VOID                   *mNotifyRegistration = NULL;

STATIC
BOOLEAN
VmwtRevisionKnown (
  IN UINT32  Revision
  )
{
  UINTN  Index;

  for (Index = 0; Index < ARRAY_SIZE (mKnownRevisions); ++Index) {
    if (mKnownRevisions[Index] == Revision) {
      return TRUE;
    }
  }

  return FALSE;
}

/**
  Parse a decimal number of seconds: digits only (surrounding spaces allowed),
  no sign, must fit in 32 bits.
**/
BOOLEAN
VmwtParseTimeout (
  IN  CONST CHAR8  *String,
  OUT UINT32       *Value
  )
{
  UINT64  Result;
  UINTN   Digits;

  while (*String == ' ' || *String == '\t') {
    ++String;
  }

  Result = 0;
  for (Digits = 0; *String >= '0' && *String <= '9'; ++Digits, ++String) {
    Result = Result * 10 + (UINT64)(*String - '0');
    if (Result > MAX_UINT32) {
      return FALSE;
    }
  }

  while (*String == ' ' || *String == '\t') {
    ++String;
  }

  if ((Digits == 0) || (*String != '\0')) {
    return FALSE;
  }

  *Value = (UINT32)Result;
  return TRUE;
}

STATIC
VOID
VmwtApplyTimeout (
  IN OUT OC_PICKER_CONTEXT_PREFIX  *Picker,
  IN     UINT32                    Revision
  )
{
  if (!VmwtRevisionKnown (Revision)) {
    DEBUG ((
      DEBUG_WARN,
      "VMWT: OpenCore interface revision %u is not supported by this build; picker timeout unchanged\n",
      Revision
      ));
    return;
  }

  DEBUG ((
    DEBUG_INFO,
    "VMWT: Picker timeout %u -> %u from %a\n",
    Picker->TimeoutSeconds,
    mTimeout,
    VMWT_TIMEOUT_KEY
    ));
  Picker->TimeoutSeconds = mTimeout;
}

//
// Wrapper installed in place of OpenCanopy's (or another GUI's) interface.
//
STATIC
EFI_STATUS
EFIAPI
VmwtWrapperPopulate (
  IN     OC_INTERFACE_PROTOCOL     *This,
  IN     VOID                      *Storage,
  IN OUT OC_PICKER_CONTEXT_PREFIX  *Picker
  )
{
  VmwtApplyTimeout (Picker, mOriginal->Revision);
  return mOriginal->PopulateContext (mOriginal, Storage, Picker);
}

STATIC OC_INTERFACE_PROTOCOL  mWrapper = {
  0,                        // Revision copied from the wrapped interface
  VmwtWrapperPopulate
};

//
// Own interface, only with --standalone (no OpenCanopy). OpenCore keeps its
// builtin picker because ShowMenu is left alone.
//
STATIC
EFI_STATUS
EFIAPI
VmwtStandalonePopulate (
  IN     OC_INTERFACE_PROTOCOL     *This,
  IN     VOID                      *Storage,
  IN OUT OC_PICKER_CONTEXT_PREFIX  *Picker
  )
{
  VmwtApplyTimeout (Picker, This->Revision);
  return EFI_SUCCESS;
}

STATIC OC_INTERFACE_PROTOCOL  mStandalone = {
  OC_INTERFACE_REVISION,
  VmwtStandalonePopulate
};

/**
  Replace the interface on Handle with mWrapper (once).
**/
STATIC
EFI_STATUS
VmwtWrap (
  IN EFI_HANDLE  Handle
  )
{
  EFI_STATUS             Status;
  OC_INTERFACE_PROTOCOL  *Interface;

  Status = gBS->HandleProtocol (Handle, &gOcInterfaceProtocolGuid, (VOID **)&Interface);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  //
  // Our own reinstall signals the notification again; ignore ourselves.
  //
  if ((Interface == &mWrapper) || (Interface == &mStandalone) || (mOriginal != NULL)) {
    return EFI_ALREADY_STARTED;
  }

  mOriginal        = Interface;
  mWrapper.Revision = Interface->Revision;

  Status = gBS->ReinstallProtocolInterface (Handle, &gOcInterfaceProtocolGuid, Interface, &mWrapper);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_WARN, "VMWT: Failed to wrap OpenCore interface - %r\n", Status));
    mOriginal = NULL;
    return Status;
  }

  DEBUG ((
    DEBUG_INFO,
    "VMWT: Wrapped OpenCore interface (revision %u%a)\n",
    Interface->Revision,
    VmwtRevisionKnown (Interface->Revision) ? "" : ", unsupported: timeout will not be changed"
    ));
  return EFI_SUCCESS;
}

STATIC
VOID
EFIAPI
VmwtInterfaceNotify (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  EFI_HANDLE  Handle;
  UINTN       Size;

  while (TRUE) {
    Size = sizeof (Handle);
    if (EFI_ERROR (gBS->LocateHandle (ByRegisterNotify, NULL, mNotifyRegistration, &Size, &Handle))) {
      break;
    }

    VmwtWrap (Handle);
  }
}

STATIC
BOOLEAN
VmwtHasArgument (
  IN EFI_HANDLE    ImageHandle,
  IN CONST CHAR16  *Argument
  )
{
  EFI_LOADED_IMAGE_PROTOCOL  *LoadedImage;
  CHAR16                     *Options;
  UINTN                      Length;
  UINTN                      ArgLength;
  UINTN                      Index;

  if (EFI_ERROR (gBS->HandleProtocol (ImageHandle, &gEfiLoadedImageProtocolGuid, (VOID **)&LoadedImage))) {
    return FALSE;
  }

  if ((LoadedImage->LoadOptions == NULL) || (LoadedImage->LoadOptionsSize < sizeof (CHAR16))) {
    return FALSE;
  }

  //
  // LoadOptions may not be NUL-terminated; scan within LoadOptionsSize.
  //
  Options   = LoadedImage->LoadOptions;
  Length    = LoadedImage->LoadOptionsSize / sizeof (CHAR16);
  ArgLength = StrLen (Argument);
  for (Index = 0; Index + ArgLength <= Length; ++Index) {
    if (  (CompareMem (&Options[Index], Argument, ArgLength * sizeof (CHAR16)) == 0)
       && ((Index == 0) || (Options[Index - 1] == L' '))
       && ((Index + ArgLength == Length) || (Options[Index + ArgLength] == L' ') || (Options[Index + ArgLength] == L'\0')))
    {
      return TRUE;
    }
  }

  return FALSE;
}

/**
  Read guestinfo.oc4vm.timeout. EFI_NOT_FOUND if not set.
**/
STATIC
EFI_STATUS
VmwtReadTimeout (
  OUT UINT32  *Timeout
  )
{
  EFI_STATUS       Status;
  VMW_RPC_CHANNEL  Channel;
  CHAR8            *Value;

 #ifdef VMWT_TEST_TIMEOUT
  //
  // Test builds only (build -D VMWT_TEST_TIMEOUT=N): a fixed value, so the
  // OpenCore integration can be tested in QEMU/OVMF without VMware.
  //
  *Timeout = VMWT_TEST_TIMEOUT;
  DEBUG ((DEBUG_WARN, "VMWT: TEST BUILD - using fixed timeout %u instead of the VMX\n", *Timeout));
  return EFI_SUCCESS;
 #endif

  if (!VmwBackdoorIsPresent ()) {
    return EFI_UNSUPPORTED;
  }

  Status = VmwRpcOpen (&Channel);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Value  = NULL;
  Status = VmwGuestInfoGet (&Channel, VMWT_TIMEOUT_KEY, &Value);
  VmwRpcClose (&Channel);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if (!VmwtParseTimeout (Value, Timeout)) {
    DEBUG ((DEBUG_WARN, "VMWT: %a = \"%a\" is not a number of seconds - ignored\n", VMWT_TIMEOUT_KEY, Value));
    Status = EFI_INVALID_PARAMETER;
  }

  FreePool (Value);
  return Status;
}

EFI_STATUS
EFIAPI
UefiMain (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS  Status;
  EFI_HANDLE  *Handles;
  UINTN       HandleCount;
  EFI_HANDLE  NewHandle;
  EFI_EVENT   Event;

  //
  // Always return EFI_SUCCESS: a failing driver is logged by OpenCore at
  // DEBUG_ERROR, which halts the boot with the default HaltLevel.
  //
  Status = VmwtReadTimeout (&mTimeout);
  if (Status == EFI_NOT_FOUND) {
    DEBUG ((DEBUG_INFO, "VMWT: %a not set; picker timeout unchanged\n", VMWT_TIMEOUT_KEY));
    return EFI_SUCCESS;
  }

  if (EFI_ERROR (Status)) {
    if (Status != EFI_INVALID_PARAMETER) {
      DEBUG ((DEBUG_INFO, "VMWT: Cannot read %a (%r); picker timeout unchanged\n", VMWT_TIMEOUT_KEY, Status));
    }

    return EFI_SUCCESS;
  }

  DEBUG ((DEBUG_INFO, "VMWT: %a = %u\n", VMWT_TIMEOUT_KEY, mTimeout));

  //
  // OpenCanopy (or another GUI) already loaded: wrap it now.
  //
  Status = gBS->LocateHandleBuffer (ByProtocol, &gOcInterfaceProtocolGuid, NULL, &HandleCount, &Handles);
  if (!EFI_ERROR (Status)) {
    if (HandleCount > 0) {
      VmwtWrap (Handles[0]);
    }

    FreePool (Handles);
    return EFI_SUCCESS;
  }

  if (VmwtHasArgument (ImageHandle, L"--standalone")) {
    NewHandle = NULL;
    Status    = gBS->InstallMultipleProtocolInterfaces (&NewHandle, &gOcInterfaceProtocolGuid, &mStandalone, NULL);
    DEBUG ((
      EFI_ERROR (Status) ? DEBUG_WARN : DEBUG_INFO,
      "VMWT: Installed standalone interface (revision %u) - %r\n",
      OC_INTERFACE_REVISION,
      Status
      ));
    return EFI_SUCCESS;
  }

  //
  // Not loaded yet: wrap it when it is installed.
  //
  Status = gBS->CreateEvent (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, VmwtInterfaceNotify, NULL, &Event);
  if (!EFI_ERROR (Status)) {
    Status = gBS->RegisterProtocolNotify (&gOcInterfaceProtocolGuid, Event, &mNotifyRegistration);
  }

  DEBUG ((
    EFI_ERROR (Status) ? DEBUG_WARN : DEBUG_INFO,
    "VMWT: Waiting for OpenCanopy to load - %r\n",
    Status
    ));
  return EFI_SUCCESS;
}
