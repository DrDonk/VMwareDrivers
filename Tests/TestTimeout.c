/** @file
  Host test for VmwareTimeout: the real driver code against a fake UEFI handle
  database, a fake OpenCanopy and a fake OpenCore picker launch.

  The driver source is #included so its static state can be reset between
  scenarios.

  Copyright (C) 2026-2027, David Parsons. All rights reserved.<BR>
  SPDX-License-Identifier: BSD-3-Clause
**/

#include "../VmwareNvramPkg/Drivers/VmwareTimeout/VmwareTimeout.c"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

STATIC UINTN  mFailures = 0;
STATIC UINTN  mTests    = 0;

#define CHECK(Cond, ...)  do { ++mTests; if (!(Cond)) { ++mFailures; printf ("FAIL %s:%d: ", __FILE__, __LINE__); printf (__VA_ARGS__); printf ("\n"); } } while (0)

EFI_GUID  gOcInterfaceProtocolGuid    = OC_INTERFACE_PROTOCOL_GUID;
EFI_GUID  gEfiLoadedImageProtocolGuid = EFI_LOADED_IMAGE_PROTOCOL_GUID;

//
// ---------------------------------------------------------------------------
// Fake guestinfo
// ---------------------------------------------------------------------------
//
STATIC BOOLEAN      mBackdoor      = TRUE;
STATIC CONST CHAR8  *mTimeoutValue = NULL;   // NULL = key not set

BOOLEAN
VmwBackdoorIsPresent (
  VOID
  )
{
  return mBackdoor;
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
  if ((strcasecmp (Key, "guestinfo.oc4vm.timeout") != 0) || (mTimeoutValue == NULL)) {
    return EFI_NOT_FOUND;
  }

  *Value = AllocateCopyPool (strlen (mTimeoutValue) + 1, mTimeoutValue);
  return EFI_SUCCESS;
}

//
// ---------------------------------------------------------------------------
// Fake handle database and boot services
// ---------------------------------------------------------------------------
//
typedef struct {
  BOOLEAN     Used;
  UINTN       Handle;
  EFI_GUID    Guid;
  VOID        *Interface;
} FAKE_PROTOCOL;

#define MAX_PROTOCOLS  16
STATIC FAKE_PROTOCOL  mDb[MAX_PROTOCOLS];
STATIC UINTN          mNextHandle;

STATIC EFI_EVENT_NOTIFY  mNotifyFunction;
STATIC VOID              *mNotifyContext;
STATIC BOOLEAN           mNotifyRegistered;
STATIC EFI_HANDLE        mPending[8];
STATIC UINTN             mPendingCount;
STATIC BOOLEAN           mInNotify;
STATIC BOOLEAN           mResignal;
STATIC UINTN             mReinstallCount;

STATIC EFI_LOADED_IMAGE_PROTOCOL  mLoadedImage;
STATIC UINTN                      mImageHandleValue = 0x1000;

STATIC
VOID
FakeSignal (
  IN EFI_HANDLE  Handle
  )
{
  if (!mNotifyRegistered) {
    return;
  }

  if (mPendingCount < ARRAY_SIZE (mPending)) {
    mPending[mPendingCount++] = Handle;
  }

  //
  // UEFI queues a signal raised during the notify function and runs it after.
  //
  if (mInNotify) {
    mResignal = TRUE;
    return;
  }

  do {
    mResignal = FALSE;
    mInNotify = TRUE;
    mNotifyFunction ((EFI_EVENT)1, mNotifyContext);
    mInNotify = FALSE;
  } while (mResignal);
}

STATIC
EFI_STATUS
EFIAPI
FakeHandleProtocol (
  IN  EFI_HANDLE  Handle,
  IN  EFI_GUID    *Protocol,
  OUT VOID        **Interface
  )
{
  UINTN  Index;

  if ((Handle == (EFI_HANDLE)mImageHandleValue) && CompareGuid (Protocol, &gEfiLoadedImageProtocolGuid)) {
    *Interface = &mLoadedImage;
    return EFI_SUCCESS;
  }

  for (Index = 0; Index < MAX_PROTOCOLS; ++Index) {
    if (mDb[Index].Used && (mDb[Index].Handle == (UINTN)Handle) && CompareGuid (&mDb[Index].Guid, Protocol)) {
      *Interface = mDb[Index].Interface;
      return EFI_SUCCESS;
    }
  }

  return EFI_UNSUPPORTED;
}

STATIC
EFI_STATUS
EFIAPI
FakeLocateHandleBuffer (
  IN  EFI_LOCATE_SEARCH_TYPE  SearchType,
  IN  EFI_GUID                *Protocol,
  IN  VOID                    *SearchKey,
  OUT UINTN                   *NoHandles,
  OUT EFI_HANDLE              **Buffer
  )
{
  UINTN  Index;
  UINTN  Count;

  *Buffer = AllocateZeroPool (MAX_PROTOCOLS * sizeof (EFI_HANDLE));
  for (Index = 0, Count = 0; Index < MAX_PROTOCOLS; ++Index) {
    if (mDb[Index].Used && CompareGuid (&mDb[Index].Guid, Protocol)) {
      (*Buffer)[Count++] = (EFI_HANDLE)mDb[Index].Handle;
    }
  }

  *NoHandles = Count;
  if (Count == 0) {
    FreePool (*Buffer);
    *Buffer = NULL;
    return EFI_NOT_FOUND;
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
FakeLocateHandle (
  IN     EFI_LOCATE_SEARCH_TYPE  SearchType,
  IN     EFI_GUID                *Protocol,
  IN     VOID                    *SearchKey,
  IN OUT UINTN                   *BufferSize,
  OUT    EFI_HANDLE              *Buffer
  )
{
  UINTN  Index;

  if ((SearchType != ByRegisterNotify) || (mPendingCount == 0)) {
    return EFI_NOT_FOUND;
  }

  *Buffer = mPending[0];
  for (Index = 1; Index < mPendingCount; ++Index) {
    mPending[Index - 1] = mPending[Index];
  }

  --mPendingCount;
  *BufferSize = sizeof (EFI_HANDLE);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
FakeReinstallProtocolInterface (
  IN EFI_HANDLE  Handle,
  IN EFI_GUID    *Protocol,
  IN VOID        *OldInterface,
  IN VOID        *NewInterface
  )
{
  UINTN  Index;

  for (Index = 0; Index < MAX_PROTOCOLS; ++Index) {
    if (  mDb[Index].Used && (mDb[Index].Handle == (UINTN)Handle) && CompareGuid (&mDb[Index].Guid, Protocol)
       && (mDb[Index].Interface == OldInterface))
    {
      mDb[Index].Interface = NewInterface;
      ++mReinstallCount;
      FakeSignal (Handle);
      return EFI_SUCCESS;
    }
  }

  return EFI_NOT_FOUND;
}

STATIC
EFI_STATUS
EFIAPI
FakeInstallMultipleProtocolInterfaces (
  IN OUT EFI_HANDLE  *Handle,
  ...
  )
{
  VA_LIST   Marker;
  EFI_GUID  *Guid;
  VOID      *Interface;
  UINTN     Index;

  VA_START (Marker, Handle);
  Guid      = VA_ARG (Marker, EFI_GUID *);
  Interface = VA_ARG (Marker, VOID *);
  VA_END (Marker);

  for (Index = 0; Index < MAX_PROTOCOLS && mDb[Index].Used; ++Index) {
  }

  if (*Handle == NULL) {
    *Handle = (EFI_HANDLE)(++mNextHandle);
  }

  mDb[Index].Used      = TRUE;
  mDb[Index].Handle    = (UINTN)*Handle;
  mDb[Index].Interface = Interface;
  CopyMem (&mDb[Index].Guid, Guid, sizeof (EFI_GUID));
  FakeSignal (*Handle);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
FakeCreateEvent (
  IN  UINT32            Type,
  IN  EFI_TPL           NotifyTpl,
  IN  EFI_EVENT_NOTIFY  NotifyFunction,
  IN  VOID              *NotifyContext,
  OUT EFI_EVENT         *Event
  )
{
  mNotifyFunction = NotifyFunction;
  mNotifyContext  = NotifyContext;
  *Event          = (EFI_EVENT)1;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
FakeRegisterProtocolNotify (
  IN  EFI_GUID   *Protocol,
  IN  EFI_EVENT  Event,
  OUT VOID       **Registration
  )
{
  mNotifyRegistered = TRUE;
  *Registration     = (VOID *)0x42;
  return EFI_SUCCESS;
}

STATIC EFI_BOOT_SERVICES  mFakeBs;
EFI_BOOT_SERVICES         *gBS = &mFakeBs;

//
// ---------------------------------------------------------------------------
// Fake OpenCanopy and fake OpenCore
// ---------------------------------------------------------------------------
//

//
// Full-size picker context: the prefix the driver knows, then fields it must
// never touch.
//
typedef struct {
  OC_PICKER_CONTEXT_PREFIX    Prefix;
  UINT32                      TakeoffDelay;
  UINT32                      PickerCommand;
  UINT64                      Sentinel;
} FAKE_PICKER;

STATIC UINTN   mCanopyCalls;
STATIC UINT32  mCanopySawTimeout;
STATIC VOID    *mCanopyThis;

STATIC
EFI_STATUS
EFIAPI
FakeCanopyPopulate (
  IN     OC_INTERFACE_PROTOCOL     *This,
  IN     VOID                      *Storage,
  IN OUT OC_PICKER_CONTEXT_PREFIX  *Picker
  )
{
  ++mCanopyCalls;
  mCanopyThis       = This;
  mCanopySawTimeout = Picker->TimeoutSeconds;
  return EFI_SUCCESS;
}

STATIC OC_INTERFACE_PROTOCOL  mCanopy = { 9, FakeCanopyPopulate };

/**
  Same check as OpenCanopy's UefiMain: refuse if any interface already exists.
**/
STATIC
EFI_STATUS
FakeLoadCanopy (
  IN UINT32  Revision
  )
{
  EFI_HANDLE  *Handles;
  UINTN       Count;
  EFI_HANDLE  Handle;

  if (!EFI_ERROR (FakeLocateHandleBuffer (ByProtocol, &gOcInterfaceProtocolGuid, NULL, &Count, &Handles))) {
    FreePool (Handles);
    return EFI_ALREADY_STARTED;   // "OCUI: Another GUI is already present"
  }

  mCanopy.Revision = Revision;
  Handle           = NULL;
  return FakeInstallMultipleProtocolInterfaces (&Handle, &gOcInterfaceProtocolGuid, &mCanopy, NULL);
}

STATIC UINTN  mOcAccepted;

/**
  What OcMiscBoot does with PickerMode = External: locate the interface,
  require Revision == OpenCore's revision, call PopulateContext.
**/
STATIC
VOID
FakeOpenCoreBoot (
  IN UINT32       OcRevision,
  IN FAKE_PICKER  *Picker
  )
{
  EFI_HANDLE             *Handles;
  UINTN                  Count;
  OC_INTERFACE_PROTOCOL  *Interface;

  mOcAccepted = 0;
  if (EFI_ERROR (FakeLocateHandleBuffer (ByProtocol, &gOcInterfaceProtocolGuid, NULL, &Count, &Handles))) {
    return;
  }

  FakeHandleProtocol (Handles[0], &gOcInterfaceProtocolGuid, (VOID **)&Interface);
  FreePool (Handles);
  if (Interface->Revision != OcRevision) {
    return;   // "OC: Incompatible external GUI protocol"
  }

  mOcAccepted = 1;
  Interface->PopulateContext (Interface, NULL, &Picker->Prefix);
}

//
// ---------------------------------------------------------------------------
// Scenarios
// ---------------------------------------------------------------------------
//
STATIC
VOID
Reset (
  IN CONST CHAR8   *TimeoutValue,
  IN CONST CHAR16  *LoadOptions
  )
{
  ZeroMem (mDb, sizeof (mDb));
  mNextHandle       = 0;
  mNotifyRegistered = FALSE;
  mPendingCount     = 0;
  mInNotify         = FALSE;
  mResignal         = FALSE;
  mReinstallCount   = 0;
  mCanopyCalls      = 0;
  mCanopySawTimeout = 0xFFFFFFFF;
  mCanopyThis       = NULL;
  mBackdoor         = TRUE;
  mTimeoutValue     = TimeoutValue;

  ZeroMem (&mLoadedImage, sizeof (mLoadedImage));
  if (LoadOptions != NULL) {
    mLoadedImage.LoadOptions     = (VOID *)LoadOptions;
    mLoadedImage.LoadOptionsSize = (UINT32)(StrLen (LoadOptions) * sizeof (CHAR16));   // no NUL, as OpenCore may pass
  }

  //
  // driver statics
  //
  mTimeout            = 0;
  mOriginal           = NULL;
  mNotifyRegistration = NULL;
  mWrapper.Revision   = 0;
}

STATIC
FAKE_PICKER
NewPicker (
  VOID
  )
{
  FAKE_PICKER  Picker;

  Picker.Prefix.ScanPolicy     = 0x10F0103;
  Picker.Prefix.DmgLoading     = 1;
  Picker.Prefix.TimeoutSeconds = 5;           // config.plist value
  Picker.TakeoffDelay          = 0;
  Picker.PickerCommand         = 2;
  Picker.Sentinel              = 0x1122334455667788ULL;
  return Picker;
}

STATIC
VOID
ExpectUntouched (
  IN CONST FAKE_PICKER  *Picker,
  IN CONST CHAR8        *What
  )
{
  CHECK (
    Picker->Prefix.ScanPolicy == 0x10F0103 && Picker->Prefix.DmgLoading == 1 && Picker->PickerCommand == 2 && Picker->Sentinel == 0x1122334455667788ULL,
    "%s: other picker fields changed",
    What
    );
}

STATIC
EFI_STATUS
LoadDriver (
  VOID
  )
{
  return UefiMain ((EFI_HANDLE)mImageHandleValue, NULL);
}

STATIC
VOID
TestParse (
  VOID
  )
{
  STATIC CONST struct {
    CONST CHAR8    *In;
    BOOLEAN        Ok;
    UINT32         Value;
  } Cases[] = {
    { "5",          TRUE,  5          }, { " 10 ", TRUE, 10 }, { "0", TRUE, 0 },
    { "4294967295", TRUE,  0xFFFFFFFF }, { "007", TRUE, 7 },
    { "4294967296", FALSE, 0          }, { "",  FALSE, 0 }, { " ", FALSE, 0 }, { "-1", FALSE, 0 },
    { "+5",         FALSE, 0          }, { "5s", FALSE, 0 }, { "0x5", FALSE, 0 }, { "1 2", FALSE, 0 },
  };
  UINTN    Index;
  UINT32   Value;
  BOOLEAN  Ok;

  for (Index = 0; Index < ARRAY_SIZE (Cases); ++Index) {
    Value = 0xDEAD;
    Ok    = VmwtParseTimeout (Cases[Index].In, &Value);
    CHECK (Ok == Cases[Index].Ok && (!Ok || Value == Cases[Index].Value), "parse \"%s\": ok=%d value=%u", Cases[Index].In, Ok, Value);
  }
}

int
main (
  int   argc,
  char  *argv[]
  )
{
  FAKE_PICKER  Picker;

  mFakeBs.HandleProtocol                  = FakeHandleProtocol;
  mFakeBs.LocateHandleBuffer              = FakeLocateHandleBuffer;
  mFakeBs.LocateHandle                    = FakeLocateHandle;
  mFakeBs.ReinstallProtocolInterface      = FakeReinstallProtocolInterface;
  mFakeBs.InstallMultipleProtocolInterfaces = FakeInstallMultipleProtocolInterfaces;
  mFakeBs.CreateEvent                     = FakeCreateEvent;
  mFakeBs.RegisterProtocolNotify          = FakeRegisterProtocolNotify;

  TestParse ();

  // 1. OpenCanopy loads first, then the driver: wrapped immediately
  Reset ("3", NULL);
  CHECK (FakeLoadCanopy (9) == EFI_SUCCESS, "canopy loads");
  CHECK (LoadDriver () == EFI_SUCCESS, "driver returns success");
  CHECK (!mNotifyRegistered, "no notify needed when canopy already present");
  Picker = NewPicker ();
  FakeOpenCoreBoot (9, &Picker);
  CHECK (mOcAccepted == 1, "OpenCore accepts the wrapper (revision copied)");
  CHECK (Picker.Prefix.TimeoutSeconds == 3, "timeout set to 3, got %u", Picker.Prefix.TimeoutSeconds);
  CHECK (mCanopyCalls == 1 && mCanopyThis == &mCanopy, "canopy called once with its own This");
  CHECK (mCanopySawTimeout == 3, "canopy sees the new timeout during PopulateContext (%u)", mCanopySawTimeout);
  ExpectUntouched (&Picker, "canopy first");

  // 2. Driver loads first: waits, then wraps when OpenCanopy installs (any order)
  Reset ("7", NULL);
  CHECK (LoadDriver () == EFI_SUCCESS && mNotifyRegistered, "driver registers for notification");
  CHECK (FakeLoadCanopy (9) == EFI_SUCCESS, "canopy still loads after the driver (no interface installed early)");
  CHECK (mReinstallCount == 1, "wrapped exactly once despite the re-signal from our own reinstall (%u)", (unsigned)mReinstallCount);
  Picker = NewPicker ();
  FakeOpenCoreBoot (9, &Picker);
  CHECK (mOcAccepted == 1 && Picker.Prefix.TimeoutSeconds == 7 && mCanopyCalls == 1, "driver first: timeout 7, canopy called once");
  ExpectUntouched (&Picker, "driver first");

  // 3. "0" = wait forever
  Reset ("0", NULL);
  FakeLoadCanopy (9);
  LoadDriver ();
  Picker = NewPicker ();
  FakeOpenCoreBoot (9, &Picker);
  CHECK (Picker.Prefix.TimeoutSeconds == 0, "timeout 0 applied");

  // 4. Unknown interface revision: still accepted by OpenCore, GUI still works, timeout untouched
  Reset ("3", NULL);
  FakeLoadCanopy (10);
  LoadDriver ();
  Picker = NewPicker ();
  FakeOpenCoreBoot (10, &Picker);
  CHECK (mOcAccepted == 1 && mCanopyCalls == 1, "unknown revision: wrapper accepted, canopy still called");
  CHECK (Picker.Prefix.TimeoutSeconds == 5, "unknown revision: timeout left at config value, got %u", Picker.Prefix.TimeoutSeconds);
  ExpectUntouched (&Picker, "unknown revision");

  // 5. Key not set, invalid, or not on VMware: driver does nothing at all
  {
    STATIC CONST CHAR8  *Values[] = { NULL, "abc", "-1", "4294967296", "", "5 s" };
    UINTN               Index;

    for (Index = 0; Index < ARRAY_SIZE (Values); ++Index) {
      Reset (Values[Index], NULL);
      LoadDriver ();
      CHECK (!mNotifyRegistered, "value %s: no notify registered", Values[Index] ? Values[Index] : "(unset)");
      CHECK (FakeLoadCanopy (9) == EFI_SUCCESS && mReinstallCount == 0, "value %s: canopy untouched", Values[Index] ? Values[Index] : "(unset)");
      Picker = NewPicker ();
      FakeOpenCoreBoot (9, &Picker);
      CHECK (Picker.Prefix.TimeoutSeconds == 5 && mCanopyCalls == 1, "value %s: timeout unchanged", Values[Index] ? Values[Index] : "(unset)");
    }

    Reset ("3", NULL);
    mBackdoor = FALSE;
    LoadDriver ();
    CHECK (!mNotifyRegistered && FakeLoadCanopy (9) == EFI_SUCCESS && mReinstallCount == 0, "no backdoor: nothing done");
  }

  // 6. --standalone without OpenCanopy: own interface, OpenCore keeps its builtin picker
  Reset ("2", L"--standalone");
  LoadDriver ();
  Picker = NewPicker ();
  FakeOpenCoreBoot (9, &Picker);
  CHECK (mOcAccepted == 1 && Picker.Prefix.TimeoutSeconds == 2, "standalone: timeout 2, got %u", Picker.Prefix.TimeoutSeconds);
  ExpectUntouched (&Picker, "standalone");
  CHECK (FakeLoadCanopy (9) == EFI_ALREADY_STARTED, "standalone blocks OpenCanopy (documented: don't combine)");

  // 7. --standalone is ignored when OpenCanopy is already there (wraps instead)
  Reset ("4", L"-x --standalone");
  FakeLoadCanopy (9);
  LoadDriver ();
  Picker = NewPicker ();
  FakeOpenCoreBoot (9, &Picker);
  CHECK (Picker.Prefix.TimeoutSeconds == 4 && mCanopyCalls == 1, "standalone + canopy present: wrapped, canopy still used");

  // 8. Argument matching is whole-word
  Reset ("4", L"--standaloneX");
  LoadDriver ();
  CHECK (mNotifyRegistered, "--standaloneX is not --standalone");

  printf ("%u timeout tests, %u failures\n", (unsigned)mTests, (unsigned)mFailures);
  return mFailures == 0 ? 0 : 1;
}
