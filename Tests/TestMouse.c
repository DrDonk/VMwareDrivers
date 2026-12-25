/** @file
  Host test for VmwareMouse: the real driver code against a fake vmmouse
  device (modelled on QEMU's hw/i386/vmmouse.c and the Linux driver) and fake
  boot services.

  The driver source is #included so its static state can be reset between
  scenarios.

  Copyright (C) 2026-2027, David Parsons. All rights reserved.<BR>
  SPDX-License-Identifier: BSD-3-Clause
**/

#include "../VmwareNvramPkg/Drivers/VmwareMouse/VmwareMouse.c"

#include <stdio.h>
#include <string.h>

STATIC UINTN  mFailures = 0;
STATIC UINTN  mTests    = 0;

#define CHECK(Cond, ...)  do { ++mTests; if (!(Cond)) { ++mFailures; printf ("FAIL %s:%d: ", __FILE__, __LINE__); printf (__VA_ARGS__); printf ("\n"); } } while (0)

EFI_GUID  gEfiAbsolutePointerProtocolGuid = EFI_ABSOLUTE_POINTER_PROTOCOL_GUID;
EFI_GUID  gEfiDevicePathProtocolGuid      = EFI_DEVICE_PATH_PROTOCOL_GUID;

//
// ---------------------------------------------------------------------------
// Fake vmmouse device
// ---------------------------------------------------------------------------
//
#define FAKE_QUEUE_WORDS  1024U

typedef enum {
  DeviceVmmouse,    // normal
  DeviceAbsent,     // vmmouse.present = FALSE: enable queues nothing
  DeviceWrongId     // something answers, but not the vmmouse id
} FAKE_KIND;

STATIC struct {
  FAKE_KIND    Kind;
  BOOLEAN      Backdoor;     // VmwBackdoorIsPresent
  UINT32       Status;       // 0 = ok, else returned by STATUS (e.g. VMMS_ERROR)
  BOOLEAN      Enabled;
  BOOLEAN      Absolute;
  UINT32       Queue[FAKE_QUEUE_WORDS];
  UINT32       Count;
  UINT32       BadLength;    // > 0: STATUS reports this length once
  UINTN        Calls;
  UINTN        DataCalls;
  UINTN        Disables;
  UINTN        AbsoluteRequests;
  UINTN        BadRegisterCalls;
  EFI_TPL      TplDuringCall;
} mDev;

STATIC EFI_TPL  mTpl = TPL_APPLICATION;

BOOLEAN
VmwBackdoorIsPresent (
  VOID
  )
{
  return mDev.Backdoor;
}

STATIC
VOID
FakePush (
  UINT32  Word
  )
{
  if (mDev.Count < FAKE_QUEUE_WORDS) {
    mDev.Queue[mDev.Count++] = Word;
  }
}

STATIC
UINT32
FakePop (
  VOID
  )
{
  UINT32  Word;

  if (mDev.Count == 0) {
    return 0;
  }

  Word = mDev.Queue[0];
  memmove (&mDev.Queue[0], &mDev.Queue[1], (mDev.Count - 1) * sizeof (UINT32));
  --mDev.Count;
  return Word;
}

VOID
EFIAPI
VmwBackdoorInOut (
  IN OUT VMW_BACKDOOR_REGS  *Regs
  )
{
  ++mDev.Calls;
  if (mTpl > mDev.TplDuringCall) {
    mDev.TplDuringCall = mTpl;
  }

  if ((Regs->Eax != VMW_BDOOR_MAGIC) || ((Regs->Edx & 0xFFFF) != VMW_BDOOR_PORT)) {
    ++mDev.BadRegisterCalls;
    return;
  }

  switch (Regs->Ecx & 0xFFFF) {
    case VMMS_CMD_COMMAND:
      if (Regs->Ebx == VMMS_DISABLE) {
        ++mDev.Disables;
        mDev.Enabled  = FALSE;
        mDev.Absolute = FALSE;
        mDev.Count    = 0;
        mDev.Status   = VMMS_ERROR;
      } else if (Regs->Ebx == VMMS_ENABLE) {
        if (mDev.Kind == DeviceAbsent) {
          mDev.Status = 0;
        } else {
          FakePush (mDev.Kind == DeviceWrongId ? 0x12345678U : VMMS_VERSION_ID);
          mDev.Status  = 0;
          mDev.Enabled = TRUE;
        }
      } else if (Regs->Ebx == VMMS_REQUEST_ABSOLUTE) {
        ++mDev.AbsoluteRequests;
        mDev.Absolute = mDev.Enabled;
      }

      break;

    case VMMS_CMD_STATUS:
      if (mDev.BadLength != 0) {
        Regs->Eax      = mDev.BadLength;
        mDev.BadLength = 0;
      } else {
        Regs->Eax = mDev.Status != 0 ? mDev.Status : mDev.Count;
      }

      break;

    case VMMS_CMD_DATA:
      ++mDev.DataCalls;
      if ((Regs->Ebx < 1) || (Regs->Ebx > 4) || (Regs->Ebx > mDev.Count)) {
        mDev.Status = VMMS_ERROR;
        Regs->Eax   = VMMS_ERROR;
        break;
      }

      {
        UINT32  N = Regs->Ebx;
        Regs->Eax = FakePop ();
        if (N > 1) {
          Regs->Ebx = FakePop ();
        }

        if (N > 2) {
          Regs->Ecx = FakePop ();
        }

        if (N > 3) {
          Regs->Edx = FakePop ();
        }
      }

      break;

    default:
      ++mDev.BadRegisterCalls;
  }
}

//
// The host moves the mouse: only an enabled device in absolute mode queues.
//
STATIC
VOID
HostEvent (
  UINT32  Flags,
  UINT32  X,
  UINT32  Y,
  UINT32  Z
  )
{
  if (!mDev.Enabled || !mDev.Absolute || (mDev.Status != 0)) {
    return;
  }

  if (mDev.Count + 4 > FAKE_QUEUE_WORDS) {
    mDev.Status = VMMS_ERROR;     // overflow
    return;
  }

  FakePush (Flags);
  FakePush (X);
  FakePush (Y);
  FakePush (Z);
}

#define MOVE(X, Y)            HostEvent (0, (X), (Y), 0)
#define LEFT_AT(X, Y)         HostEvent (VMMS_LEFT_BUTTON, (X), (Y), 0)

//
// ---------------------------------------------------------------------------
// Fake boot services
// ---------------------------------------------------------------------------
//
#define FAKE_EVENTS  4

STATIC struct {
  UINT32              Type;
  EFI_TPL             Tpl;
  EFI_EVENT_NOTIFY    Notify;
  BOOLEAN             Closed;
  UINTN               Signals;
} mEvents[FAKE_EVENTS];

STATIC UINTN       mEventCount;
STATIC UINTN       mFailCreateEvent;      // fail the Nth CreateEvent (1-based), 0 = never
STATIC EFI_STATUS  mInstallResult;
STATIC UINTN       mInstallCalls;
STATIC VOID        *mInstalledDevicePath;
STATIC VOID        *mInstalledPointer;
STATIC UINTN       mConnectCalls;
STATIC BOOLEAN     mConnectRecursive;
STATIC UINTN       mRaiseCalls;
STATIC BOOLEAN     mTplBalanced = TRUE;

STATIC
EFI_TPL
EFIAPI
FakeRaiseTpl (
  IN EFI_TPL  NewTpl
  )
{
  EFI_TPL  Old = mTpl;

  ++mRaiseCalls;
  if (NewTpl < mTpl) {
    mTplBalanced = FALSE;
  }

  mTpl = NewTpl;
  return Old;
}

STATIC
VOID
EFIAPI
FakeRestoreTpl (
  IN EFI_TPL  OldTpl
  )
{
  if (OldTpl > mTpl) {
    mTplBalanced = FALSE;
  }

  mTpl = OldTpl;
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
  if (mFailCreateEvent == mEventCount + 1) {
    mFailCreateEvent = 0;
    return EFI_OUT_OF_RESOURCES;
  }

  if (mEventCount >= FAKE_EVENTS) {
    return EFI_OUT_OF_RESOURCES;
  }

  mEvents[mEventCount].Type   = Type;
  mEvents[mEventCount].Tpl    = NotifyTpl;
  mEvents[mEventCount].Notify = NotifyFunction;
  *Event                      = (EFI_EVENT)(UINTN)(mEventCount + 1);
  ++mEventCount;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
FakeCloseEvent (
  IN EFI_EVENT  Event
  )
{
  mEvents[(UINTN)Event - 1].Closed = TRUE;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
FakeSignalEvent (
  IN EFI_EVENT  Event
  )
{
  ++mEvents[(UINTN)Event - 1].Signals;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
FakeInstallMultipleProtocolInterfaces (
  IN OUT EFI_HANDLE  *Handle,
  ...
  )
{
  VA_LIST   Args;
  EFI_GUID  *Guid;

  ++mInstallCalls;
  if (EFI_ERROR (mInstallResult)) {
    return mInstallResult;
  }

  VA_START (Args, Handle);
  while ((Guid = VA_ARG (Args, EFI_GUID *)) != NULL) {
    VOID  *Interface = VA_ARG (Args, VOID *);
    if (CompareGuid (Guid, &gEfiDevicePathProtocolGuid)) {
      mInstalledDevicePath = Interface;
    } else if (CompareGuid (Guid, &gEfiAbsolutePointerProtocolGuid)) {
      mInstalledPointer = Interface;
    }
  }

  VA_END (Args);
  *Handle = (EFI_HANDLE)0x1234;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
FakeConnectController (
  IN EFI_HANDLE                ControllerHandle,
  IN EFI_HANDLE                *DriverImageHandle,
  IN EFI_DEVICE_PATH_PROTOCOL  *RemainingDevicePath,
  IN BOOLEAN                   Recursive
  )
{
  ++mConnectCalls;
  mConnectRecursive = Recursive && ControllerHandle == (EFI_HANDLE)0x1234;
  return EFI_SUCCESS;
}

STATIC EFI_BOOT_SERVICES  mFakeBs;
EFI_BOOT_SERVICES         *gBS = &mFakeBs;

//
// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------
//
STATIC
VOID
ResetAll (
  FAKE_KIND  Kind
  )
{
  ZeroMem (&mDev, sizeof (mDev));
  mDev.Kind     = Kind;
  mDev.Backdoor = TRUE;
  mDev.Status   = VMMS_ERROR;   // a device starts disabled
  mTpl          = TPL_APPLICATION;

  ZeroMem (mEvents, sizeof (mEvents));
  mEventCount          = 0;
  mFailCreateEvent     = 0;
  mInstallResult       = EFI_SUCCESS;
  mInstallCalls        = 0;
  mInstalledDevicePath = NULL;
  mInstalledPointer    = NULL;
  mConnectCalls        = 0;
  mConnectRecursive    = FALSE;
  mRaiseCalls          = 0;
  mTplBalanced         = TRUE;

  ZeroMem (&mDevice, sizeof (mDevice));

  ZeroMem (&mFakeBs, sizeof (mFakeBs));
  mFakeBs.RaiseTPL                         = FakeRaiseTpl;
  mFakeBs.RestoreTPL                       = FakeRestoreTpl;
  mFakeBs.CreateEvent                      = FakeCreateEvent;
  mFakeBs.CloseEvent                       = FakeCloseEvent;
  mFakeBs.SignalEvent                      = FakeSignalEvent;
  mFakeBs.InstallMultipleProtocolInterfaces = FakeInstallMultipleProtocolInterfaces;
  mFakeBs.ConnectController                = FakeConnectController;
}

STATIC
EFI_ABSOLUTE_POINTER_PROTOCOL *
Load (
  VOID
  )
{
  EFI_STATUS  Status;

  Status = UefiMain (NULL, NULL);
  CHECK (Status == EFI_SUCCESS, "UefiMain returned %d, must always be EFI_SUCCESS", (int)Status);
  return mInstalledPointer;
}

STATIC
INTN
FindEvent (
  UINT32  Type
  )
{
  UINTN  Index;

  for (Index = 0; Index < mEventCount; ++Index) {
    if (mEvents[Index].Type == Type) {
      return (INTN)Index;
    }
  }

  return -1;
}

STATIC
EFI_STATUS
Poll (
  EFI_ABSOLUTE_POINTER_PROTOCOL  *P,
  EFI_ABSOLUTE_POINTER_STATE     *S
  )
{
  memset (S, 0xA5, sizeof (*S));
  return P->GetState (P, S);
}

//
// ---------------------------------------------------------------------------
// Scenarios
// ---------------------------------------------------------------------------
//
STATIC
VOID
TestNotVmware (
  VOID
  )
{
  ResetAll (DeviceVmmouse);
  mDev.Backdoor = FALSE;
  CHECK (Load () == NULL, "installed without a VMware backdoor");
  CHECK (mDev.Calls == 0 && mEventCount == 0 && mInstallCalls == 0, "touched the port or boot services: %zu calls", (size_t)mDev.Calls);
}

STATIC
VOID
TestNoDevice (
  VOID
  )
{
  ResetAll (DeviceAbsent);
  CHECK (Load () == NULL, "installed without a vmmouse device");
  CHECK (mInstallCalls == 0 && mEventCount == 0, "boot services used without a device");

  ResetAll (DeviceWrongId);
  CHECK (Load () == NULL, "installed with a wrong id");
  CHECK (!mDev.Enabled && mDev.Disables >= 2, "wrong-id device left enabled (%zu disables)", (size_t)mDev.Disables);
}

STATIC
VOID
TestInstall (
  VOID
  )
{
  EFI_ABSOLUTE_POINTER_PROTOCOL  *P;
  INTN                           Wait;
  INTN                           Ebs;
  VMMS_DEVICE_PATH               *Dp;

  ResetAll (DeviceVmmouse);
  P = Load ();
  CHECK (P != NULL, "not installed");
  if (P == NULL) {
    return;
  }

  CHECK (mDev.BadRegisterCalls == 0, "%zu backdoor calls with wrong magic/port/command", (size_t)mDev.BadRegisterCalls);
  // probe leaves it off: nothing queued until something uses the pointer
  CHECK (!mDev.Enabled && !mDev.Absolute && mDev.AbsoluteRequests == 0, "device left on after probe");

  CHECK (P->Mode != NULL && P->Mode->AbsoluteMinX == 0 && P->Mode->AbsoluteMinY == 0, "min");
  CHECK (P->Mode->AbsoluteMaxX == 0x10000 && P->Mode->AbsoluteMaxY == 0x10000, "max must be 0x10000 (OpenCanopy edge), got %llx/%llx", (unsigned long long)P->Mode->AbsoluteMaxX, (unsigned long long)P->Mode->AbsoluteMaxY);
  CHECK (P->Mode->AbsoluteMinZ == 0 && P->Mode->AbsoluteMaxZ == 0, "no z axis");
  CHECK (P->Mode->Attributes == EFI_ABSP_SupportsAltActive, "attributes %x", P->Mode->Attributes);

  Dp = mInstalledDevicePath;
  CHECK (Dp != NULL && Dp->Vendor.Header.Type == HARDWARE_DEVICE_PATH && Dp->Vendor.Header.SubType == HW_VENDOR_DP, "vendor device path");
  CHECK (Dp != NULL && Dp->End.Type == END_DEVICE_PATH_TYPE && Dp->End.SubType == END_ENTIRE_DEVICE_PATH_SUBTYPE, "end node");
  CHECK (Dp != NULL && Dp->Vendor.Header.Length[0] == sizeof (VENDOR_DEVICE_PATH) && Dp->End.Length[0] == 4, "node lengths");

  CHECK (mConnectCalls == 1 && mConnectRecursive, "ConnectController on our handle (recursive) for ConSplitter");

  Wait = FindEvent (EVT_NOTIFY_WAIT);
  Ebs  = FindEvent (EVT_SIGNAL_EXIT_BOOT_SERVICES);
  CHECK (Wait >= 0 && P->WaitForInput == (EFI_EVENT)(UINTN)(Wait + 1), "WaitForInput is a wait event");
  CHECK (Ebs >= 0, "ExitBootServices event created");
}

STATIC
VOID
TestFirstUse (
  VOID
  )
{
  EFI_ABSOLUTE_POINTER_PROTOCOL  *P;
  EFI_ABSOLUTE_POINTER_STATE     S;

  ResetAll (DeviceVmmouse);
  P = Load ();
  // host activity before anything polls is not queued (device off)
  MOVE (100, 100);
  LEFT_AT (100, 100);
  MOVE (100, 100);
  CHECK (mDev.Count == 0, "events queued before first use");

  CHECK (Poll (P, &S) == EFI_NOT_READY, "first poll: nothing yet");
  CHECK (mDev.Enabled && mDev.Absolute && mDev.AbsoluteRequests == 1, "first use switches to absolute mode");
  CHECK (mDev.Count == 0, "version word left in the queue");

  MOVE (0x4000, 0x8000);
  CHECK (Poll (P, &S) == EFI_SUCCESS && S.CurrentX == 0x4000 && S.CurrentY == 0x8000 && S.CurrentZ == 0 && S.ActiveButtons == 0, "position");
  CHECK (Poll (P, &S) == EFI_NOT_READY, "nothing new");
  CHECK (mDev.AbsoluteRequests == 1, "absolute requested again on later polls");

  // WaitForInput first use also activates
  ResetAll (DeviceVmmouse);
  P = Load ();
  mEvents[FindEvent (EVT_NOTIFY_WAIT)].Notify (P->WaitForInput, NULL);
  CHECK (mDev.Absolute, "WaitForInput activates");
}

STATIC
VOID
TestMotionAndClicks (
  VOID
  )
{
  EFI_ABSOLUTE_POINTER_PROTOCOL  *P;
  EFI_ABSOLUTE_POINTER_STATE     S;

  ResetAll (DeviceVmmouse);
  P = Load ();
  Poll (P, &S);

  // motion is merged: one poll, last position
  MOVE (10, 10);
  MOVE (20, 30);
  MOVE (500, 600);
  CHECK (Poll (P, &S) == EFI_SUCCESS && S.CurrentX == 500 && S.CurrentY == 600, "merged motion -> %llu,%llu", (unsigned long long)S.CurrentX, (unsigned long long)S.CurrentY);
  CHECK (mDev.Count == 0, "queue not drained");

  // a quick click between two polls is not lost: press and release separately
  MOVE (1000, 1000);
  LEFT_AT (1000, 1000);
  MOVE (1000, 1000);
  CHECK (Poll (P, &S) == EFI_SUCCESS && S.ActiveButtons == EFI_ABSP_TouchActive && S.CurrentX == 1000, "press reported");
  CHECK (Poll (P, &S) == EFI_SUCCESS && S.ActiveButtons == 0 && S.CurrentX == 1000, "release reported on the next poll");
  CHECK (Poll (P, &S) == EFI_NOT_READY, "then nothing");

  // drag: press, motion while held, release
  LEFT_AT (2000, 2000);
  LEFT_AT (2100, 2100);
  LEFT_AT (2200, 2300);
  MOVE (2200, 2300);
  CHECK (Poll (P, &S) == EFI_SUCCESS && S.ActiveButtons == EFI_ABSP_TouchActive && S.CurrentX == 2000, "drag press at its own position");
  // motion while held is merged up to the next button change: the release
  // comes at the end position
  CHECK (Poll (P, &S) == EFI_SUCCESS && S.ActiveButtons == 0 && S.CurrentX == 2200 && S.CurrentY == 2300, "drag release at the end position");
  CHECK (Poll (P, &S) == EFI_NOT_READY, "drag done");
  // held motion with no release yet is handed out as it comes
  LEFT_AT (2400, 2400);
  CHECK (Poll (P, &S) == EFI_SUCCESS && S.ActiveButtons == EFI_ABSP_TouchActive, "press");
  LEFT_AT (2500, 2600);
  CHECK (Poll (P, &S) == EFI_SUCCESS && S.ActiveButtons == EFI_ABSP_TouchActive && S.CurrentX == 2500 && S.CurrentY == 2600, "held motion");
  MOVE (2500, 2600);
  CHECK (Poll (P, &S) == EFI_SUCCESS && S.ActiveButtons == 0, "release");

  // double click: four transitions, four polls
  LEFT_AT (3000, 3000);
  MOVE (3000, 3000);
  LEFT_AT (3000, 3000);
  MOVE (3000, 3000);
  {
    UINT32  Seen[4];
    UINTN   I;
    for (I = 0; I < 4; ++I) {
      Seen[I] = (Poll (P, &S) == EFI_SUCCESS) ? S.ActiveButtons : 99;
    }

    CHECK (Seen[0] == 1 && Seen[1] == 0 && Seen[2] == 1 && Seen[3] == 0, "double click %u %u %u %u", Seen[0], Seen[1], Seen[2], Seen[3]);
  }

  // right button -> AltActive; middle and wheel ignored
  HostEvent (VMMS_RIGHT_BUTTON, 50, 60, 0);
  CHECK (Poll (P, &S) == EFI_SUCCESS && S.ActiveButtons == EFI_ABS_AltActive, "right button");
  HostEvent (0x08, 50, 60, 0xFF);
  CHECK (Poll (P, &S) == EFI_SUCCESS && S.ActiveButtons == 0 && S.CurrentZ == 0, "middle/wheel ignored, right released");

  // out-of-range coordinates are clamped to 0xFFFF
  MOVE (0x1FFFF, 0xFFFFFFFF);
  CHECK (Poll (P, &S) == EFI_SUCCESS && S.CurrentX == 0xFFFF && S.CurrentY == 0xFFFF, "clamp");
  MOVE (0xFFFF, 0xFFFF);
  CHECK (Poll (P, &S) == EFI_SUCCESS && S.CurrentX < P->Mode->AbsoluteMaxX && S.CurrentY < P->Mode->AbsoluteMaxY, "edge below the declared maximum");
}

STATIC
VOID
TestRelativePackets (
  VOID
  )
{
  EFI_ABSOLUTE_POINTER_PROTOCOL  *P;
  EFI_ABSOLUTE_POINTER_STATE     S;

  ResetAll (DeviceVmmouse);
  P = Load ();
  Poll (P, &S);

  // before any position: not handed out (would jump the cursor to 0,0)
  HostEvent (VMMS_RELATIVE_PACKET, 5, 5, 0);
  HostEvent (VMMS_RELATIVE_PACKET | VMMS_LEFT_BUTTON, 5, 5, 0);
  CHECK (Poll (P, &S) == EFI_NOT_READY, "relative-only data before a position");

  HostEvent (VMMS_RELATIVE_PACKET, 0, 0, 0);
  MOVE (700, 800);
  Poll (P, &S);
  // relative packet: buttons count, motion doesn't
  HostEvent (VMMS_RELATIVE_PACKET | VMMS_LEFT_BUTTON, (UINT32)-3, 4, 0);
  CHECK (Poll (P, &S) == EFI_SUCCESS && S.ActiveButtons == EFI_ABSP_TouchActive && S.CurrentX == 700 && S.CurrentY == 800, "relative packet: button kept, position unchanged");
  HostEvent (VMMS_RELATIVE_PACKET, 9, 9, 0);
  CHECK (Poll (P, &S) == EFI_SUCCESS && S.ActiveButtons == 0 && S.CurrentX == 700, "relative release");
  HostEvent (VMMS_RELATIVE_PACKET, 9, 9, 0);
  CHECK (Poll (P, &S) == EFI_NOT_READY, "relative motion alone is no change");
}

STATIC
VOID
TestLimitsAndErrors (
  VOID
  )
{
  EFI_ABSOLUTE_POINTER_PROTOCOL  *P;
  EFI_ABSOLUTE_POINTER_STATE     S;
  UINTN                          Index;

  ResetAll (DeviceVmmouse);
  P = Load ();
  Poll (P, &S);

  // at most 255 packets per call
  for (Index = 0; Index < 256; ++Index) {
    MOVE ((UINT32)Index, (UINT32)Index);
  }

  mDev.DataCalls = 0;
  CHECK (Poll (P, &S) == EFI_SUCCESS && mDev.DataCalls == VMMS_MAX_PACKETS && S.CurrentX == 254, "255-packet cap: %zu reads, x=%llu", (size_t)mDev.DataCalls, (unsigned long long)S.CurrentX);
  CHECK (Poll (P, &S) == EFI_SUCCESS && S.CurrentX == 255, "rest on the next call");

  // queue overflow (device error): restarted, then works again
  for (Index = 0; Index < 300; ++Index) {
    MOVE (1, 1);
  }

  CHECK (mDev.Status == VMMS_ERROR, "fake overflowed");
  mDev.AbsoluteRequests = 0;
  CHECK (Poll (P, &S) == EFI_NOT_READY || Poll (P, &S) == EFI_NOT_READY, "after error");
  CHECK (mDev.Absolute && mDev.AbsoluteRequests == 1 && mDevice.Recoveries == 1, "restarted after error (recoveries %u)", mDevice.Recoveries);
  MOVE (42, 43);
  CHECK (Poll (P, &S) == EFI_SUCCESS && S.CurrentX == 42, "works after recovery");

  // queue length not a multiple of 4: restarted
  MOVE (50, 50);
  mDev.BadLength = 3;
  Poll (P, &S);
  CHECK (mDevice.Recoveries == 2 && mDev.Absolute, "bad length restarts");

  // device gone for good: restart fails, then errors until Reset works
  mDev.Kind   = DeviceAbsent;
  mDev.Status = VMMS_ERROR;
  CHECK (Poll (P, &S) == EFI_DEVICE_ERROR, "failed restart reported");
  mDev.Calls = 0;
  CHECK (Poll (P, &S) == EFI_DEVICE_ERROR && mDev.Calls == 0, "no retries on every poll (%zu calls)", (size_t)mDev.Calls);
  CHECK (P->Reset (P, FALSE) == EFI_DEVICE_ERROR, "Reset while device absent");
  mDev.Kind = DeviceVmmouse;
  CHECK (P->Reset (P, TRUE) == EFI_SUCCESS && mDev.Absolute, "Reset brings it back");
  CHECK (Poll (P, &S) == EFI_NOT_READY, "Reset clears the old state");
  MOVE (7, 8);
  CHECK (Poll (P, &S) == EFI_SUCCESS && S.CurrentX == 7, "works after Reset");

  // recovery log is capped, counting continues
  for (Index = 0; Index < 10; ++Index) {
    mDev.BadLength = 5;
    Poll (P, &S);
  }

  // overflow, bad length, failed restart, then 10 more
  CHECK (mDevice.Recoveries == 13, "recoveries counted: %u", mDevice.Recoveries);

  // parameters
  CHECK (P->GetState (P, NULL) == EFI_INVALID_PARAMETER && P->GetState (NULL, &S) == EFI_INVALID_PARAMETER, "GetState NULL");
  CHECK (P->Reset (NULL, FALSE) == EFI_INVALID_PARAMETER, "Reset NULL");
}

STATIC
VOID
TestTplAndWait (
  VOID
  )
{
  EFI_ABSOLUTE_POINTER_PROTOCOL  *P;
  EFI_ABSOLUTE_POINTER_STATE     S;
  INTN                           Wait;

  ResetAll (DeviceVmmouse);
  P = Load ();
  mDev.TplDuringCall = 0;
  mTpl               = TPL_CALLBACK;     // OpenCanopy polls from a timer
  Poll (P, &S);
  MOVE (1, 2);
  Poll (P, &S);
  CHECK (mDev.TplDuringCall == TPL_NOTIFY, "backdoor not at TPL_NOTIFY in GetState (%u)", (unsigned)mDev.TplDuringCall);
  CHECK (mTpl == TPL_CALLBACK && mTplBalanced, "TPL restored");
  mTpl = TPL_APPLICATION;
  P->Reset (P, FALSE);
  CHECK (mTpl == TPL_APPLICATION && mTplBalanced, "TPL restored after Reset");

  Wait = FindEvent (EVT_NOTIFY_WAIT);
  CHECK (mEvents[Wait].Tpl == TPL_NOTIFY, "wait notify TPL");
  mEvents[Wait].Notify (P->WaitForInput, NULL);
  CHECK (mEvents[Wait].Signals == 0, "signalled with nothing queued");
  MOVE (3, 4);
  mEvents[Wait].Notify (P->WaitForInput, NULL);
  CHECK (mEvents[Wait].Signals == 1 && mDev.Count == 4, "signalled, and data left for GetState");
  CHECK (Poll (P, &S) == EFI_SUCCESS && S.CurrentX == 3, "GetState after wait");
  mDev.Status = VMMS_ERROR;
  mEvents[Wait].Notify (P->WaitForInput, NULL);
  CHECK (mEvents[Wait].Signals == 1, "not signalled on device error");
}

STATIC
VOID
TestExitBootServices (
  VOID
  )
{
  EFI_ABSOLUTE_POINTER_PROTOCOL  *P;
  EFI_ABSOLUTE_POINTER_STATE     S;
  INTN                           Ebs;

  ResetAll (DeviceVmmouse);
  P = Load ();
  Poll (P, &S);
  MOVE (9, 9);
  CHECK (mDev.Absolute, "active before boot");

  Ebs = FindEvent (EVT_SIGNAL_EXIT_BOOT_SERVICES);
  mDev.Disables = 0;
  mEvents[Ebs].Notify ((EFI_EVENT)(UINTN)(Ebs + 1), NULL);
  CHECK (mDev.Disables == 1 && !mDev.Enabled && !mDev.Absolute && mDev.Count == 0, "device handed back at ExitBootServices");
  CHECK (!mDevice.Active, "driver knows it's off");

  // never activated: the disable is still harmless
  ResetAll (DeviceVmmouse);
  P   = Load ();
  Ebs = FindEvent (EVT_SIGNAL_EXIT_BOOT_SERVICES);
  mEvents[Ebs].Notify ((EFI_EVENT)(UINTN)(Ebs + 1), NULL);
  CHECK (!mDev.Enabled, "off after ExitBootServices without use");
}

STATIC
VOID
TestBootServiceFailures (
  VOID
  )
{
  ResetAll (DeviceVmmouse);
  mFailCreateEvent = 1;
  CHECK (Load () == NULL && mInstallCalls == 0, "WaitForInput event failure: not installed");

  ResetAll (DeviceVmmouse);
  mFailCreateEvent = 2;
  CHECK (Load () == NULL && mInstallCalls == 0, "ExitBootServices event failure: not installed");
  CHECK (mEvents[0].Closed, "WaitForInput event closed");

  ResetAll (DeviceVmmouse);
  mInstallResult = EFI_OUT_OF_RESOURCES;
  Load ();
  CHECK (mEvents[0].Closed && mEvents[1].Closed && mConnectCalls == 0, "install failure: events closed, no connect");
  CHECK (!mDev.Enabled, "device off after install failure");
}

int
main (
  void
  )
{
  TestNotVmware ();
  TestNoDevice ();
  TestInstall ();
  TestFirstUse ();
  TestMotionAndClicks ();
  TestRelativePackets ();
  TestLimitsAndErrors ();
  TestTplAndWait ();
  TestExitBootServices ();
  TestBootServiceFailures ();

  printf ("%zu mouse tests, %zu failures\n", (size_t)mTests, (size_t)mFailures);
  return mFailures != 0;
}
