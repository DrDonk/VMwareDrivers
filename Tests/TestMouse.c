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

EFI_GUID  gEfiAbsolutePointerProtocolGuid  = EFI_ABSOLUTE_POINTER_PROTOCOL_GUID;
EFI_GUID  gEfiDevicePathProtocolGuid       = EFI_DEVICE_PATH_PROTOCOL_GUID;
EFI_GUID  gEfiSimplePointerProtocolGuid    = EFI_SIMPLE_POINTER_PROTOCOL_GUID;
EFI_GUID  gEfiDevicePathToTextProtocolGuid = EFI_DEVICE_PATH_TO_TEXT_PROTOCOL_GUID;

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

extern BOOLEAN  gHostDebugEnabled;
extern VOID     (*gHostDebugHook)(UINTN ErrorLevel, CONST CHAR8 *Format);

STATIC UINTN    mLogLines;
STATIC UINTN    mLogLinesAtRaisedTpl;

STATIC
VOID
RecordLog (
  UINTN        ErrorLevel,
  CONST CHAR8  *Format
  )
{
  ++mLogLines;
  if (mTpl > TPL_APPLICATION && mTpl != TPL_CALLBACK) {
    ++mLogLinesAtRaisedTpl;
  }
}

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
#define FAKE_EVENTS  5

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

//
// Fake firmware mice: a PS/2 mouse (ACPI PNP0F13), a USB mouse, and a
// pointer with no device path (like ConSplitter's), which forwards to the
// PS/2 mouse through its protocol, as ConSplitter does.
//
typedef struct {
  EFI_SIMPLE_POINTER_PROTOCOL    Protocol;
  EFI_SIMPLE_POINTER_MODE        Mode;
  EFI_SIMPLE_POINTER_STATE       Pending;
  BOOLEAN                        HasPending;
  UINTN                          Reads;
} FAKE_MOUSE;

STATIC FAKE_MOUSE  mPs2;
STATIC FAKE_MOUSE  mUsb;
STATIC FAKE_MOUSE  mSplitter;
STATIC BOOLEAN     mHaveMice;
STATIC EFI_EVENT   mPointerNotifyEvent;
STATIC VOID        *mPointerNotifyReg;
STATIC UINTN       mNewHandles;        // handles queued for LocateHandle(ByRegisterNotify)
STATIC EFI_HANDLE  mNewHandle[3];
STATIC EFI_STATUS  mRegisterNotifyResult;

#pragma pack(1)
typedef struct {
  ACPI_HID_DEVICE_PATH        Root;
  PCI_DEVICE_PATH             Lpc;
  ACPI_HID_DEVICE_PATH        Mouse;
  EFI_DEVICE_PATH_PROTOCOL    End;
} FAKE_PS2_PATH;
typedef struct {
  ACPI_HID_DEVICE_PATH        Root;
  PCI_DEVICE_PATH             Xhci;
  USB_DEVICE_PATH             Usb;
  EFI_DEVICE_PATH_PROTOCOL    End;
} FAKE_USB_PATH;
#pragma pack()

#define DP_LEN(T)  { (UINT8)sizeof (T), (UINT8)(sizeof (T) >> 8) }

STATIC FAKE_PS2_PATH  mPs2Path = {
  { { ACPI_DEVICE_PATH, ACPI_DP, DP_LEN (ACPI_HID_DEVICE_PATH) }, EISA_PNP_ID (0x0A03), 0 },
  { { HARDWARE_DEVICE_PATH, HW_PCI_DP, DP_LEN (PCI_DEVICE_PATH) }, 0, 7 },
  // as VMware's firmware reports it: PciRoot(0x0)/Pci(0x7,0x0)/Acpi(PNP0303,0x1)
  { { ACPI_DEVICE_PATH, ACPI_DP, DP_LEN (ACPI_HID_DEVICE_PATH) }, EISA_PNP_ID (0x0303), 1 },
  { END_DEVICE_PATH_TYPE, END_ENTIRE_DEVICE_PATH_SUBTYPE, DP_LEN (EFI_DEVICE_PATH_PROTOCOL) }
};
STATIC FAKE_USB_PATH  mUsbPath = {
  { { ACPI_DEVICE_PATH, ACPI_DP, DP_LEN (ACPI_HID_DEVICE_PATH) }, EISA_PNP_ID (0x0A03), 0 },
  { { HARDWARE_DEVICE_PATH, HW_PCI_DP, DP_LEN (PCI_DEVICE_PATH) }, 0, 0x14 },
  { { MESSAGING_DEVICE_PATH, MSG_USB_DP, DP_LEN (USB_DEVICE_PATH) }, 1, 0 },
  { END_DEVICE_PATH_TYPE, END_ENTIRE_DEVICE_PATH_SUBTYPE, DP_LEN (EFI_DEVICE_PATH_PROTOCOL) }
};

STATIC
EFI_STATUS
EFIAPI
FakeMouseGetState (
  IN     EFI_SIMPLE_POINTER_PROTOCOL  *This,
  IN OUT EFI_SIMPLE_POINTER_STATE     *State
  )
{
  FAKE_MOUSE  *Mouse = (FAKE_MOUSE *)This;

  ++Mouse->Reads;
  if (!Mouse->HasPending) {
    return EFI_NOT_READY;
  }

  *State             = Mouse->Pending;
  Mouse->HasPending  = FALSE;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
FakeSplitterGetState (
  IN     EFI_SIMPLE_POINTER_PROTOCOL  *This,
  IN OUT EFI_SIMPLE_POINTER_STATE     *State
  )
{
  ++mSplitter.Reads;
  // ConSplitter calls its children through their protocol
  return mPs2.Protocol.GetState (&mPs2.Protocol, State);
}

STATIC
VOID
Ps2Packet (
  BOOLEAN  Left,
  INT32    Dx
  )
{
  mPs2.Pending.LeftButton     = Left;
  mPs2.Pending.RightButton    = FALSE;
  mPs2.Pending.RelativeMovementX = Dx;
  mPs2.Pending.RelativeMovementY = 0;
  mPs2.Pending.RelativeMovementZ = 0;
  mPs2.HasPending             = TRUE;
}

STATIC
VOID
ResetMice (
  BOOLEAN  Present
  )
{
  ZeroMem (&mPs2, sizeof (mPs2));
  ZeroMem (&mUsb, sizeof (mUsb));
  ZeroMem (&mSplitter, sizeof (mSplitter));
  mPs2.Protocol.GetState      = FakeMouseGetState;
  mUsb.Protocol.GetState      = FakeMouseGetState;
  mSplitter.Protocol.GetState = FakeSplitterGetState;
  mPs2.Protocol.Mode          = &mPs2.Mode;
  mUsb.Protocol.Mode          = &mUsb.Mode;
  mSplitter.Protocol.Mode     = &mSplitter.Mode;
  mHaveMice                   = Present;
  mPointerNotifyEvent         = NULL;
  mPointerNotifyReg           = NULL;
  mNewHandles                 = 0;
  mRegisterNotifyResult       = EFI_SUCCESS;
}

#define H_SPLITTER  ((EFI_HANDLE)0x501)
#define H_PS2       ((EFI_HANDLE)0x502)
#define H_USB       ((EFI_HANDLE)0x503)

STATIC
EFI_STATUS
EFIAPI
FakeLocateHandleBuffer (
  IN     EFI_LOCATE_SEARCH_TYPE  SearchType,
  IN     EFI_GUID                *Protocol,
  IN     VOID                    *SearchKey,
  OUT    UINTN                   *NoHandles,
  OUT    EFI_HANDLE              **Buffer
  )
{
  if (!mHaveMice || !CompareGuid (Protocol, &gEfiSimplePointerProtocolGuid)) {
    return EFI_NOT_FOUND;
  }

  *Buffer       = AllocatePool (3 * sizeof (EFI_HANDLE));
  (*Buffer)[0]  = H_SPLITTER;
  (*Buffer)[1]  = H_PS2;
  (*Buffer)[2]  = H_USB;
  *NoHandles    = 3;
  return EFI_SUCCESS;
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
  if (CompareGuid (Protocol, &gEfiSimplePointerProtocolGuid)) {
    *Interface = Handle == H_PS2 ? (VOID *)&mPs2 : Handle == H_USB ? (VOID *)&mUsb : (VOID *)&mSplitter;
    return EFI_SUCCESS;
  }

  if (CompareGuid (Protocol, &gEfiDevicePathProtocolGuid)) {
    if (Handle == H_PS2) {
      *Interface = &mPs2Path;
      return EFI_SUCCESS;
    }

    if (Handle == H_USB) {
      *Interface = &mUsbPath;
      return EFI_SUCCESS;
    }
  }

  return EFI_UNSUPPORTED;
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
  if (EFI_ERROR (mRegisterNotifyResult)) {
    return mRegisterNotifyResult;
  }

  if (!CompareGuid (Protocol, &gEfiSimplePointerProtocolGuid)) {
    return EFI_INVALID_PARAMETER;
  }

  mPointerNotifyEvent = Event;
  mPointerNotifyReg   = (VOID *)0x77;
  *Registration       = mPointerNotifyReg;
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
  if ((SearchType != ByRegisterNotify) || (SearchKey != mPointerNotifyReg) || (mNewHandles == 0)) {
    return EFI_NOT_FOUND;
  }

  if (*BufferSize < sizeof (EFI_HANDLE)) {
    *BufferSize = sizeof (EFI_HANDLE);
    return EFI_BUFFER_TOO_SMALL;
  }

  *Buffer = mNewHandle[0];
  memmove (&mNewHandle[0], &mNewHandle[1], (--mNewHandles) * sizeof (EFI_HANDLE));
  *BufferSize = sizeof (EFI_HANDLE);
  return EFI_SUCCESS;
}

//
// The firmware's drivers start after VmwareMouse loads: the mice appear and
// the protocol notification runs (as during OpenCore's "Connecting drivers").
//
STATIC
VOID
MiceAppear (
  VOID
  )
{
  INTN  Index;

  mHaveMice     = TRUE;
  mNewHandle[0] = H_SPLITTER;
  mNewHandle[1] = H_PS2;
  mNewHandle[2] = H_USB;
  mNewHandles   = 3;
  for (Index = 0; Index < (INTN)mEventCount; ++Index) {
    if ((EFI_EVENT)(UINTN)(Index + 1) == mPointerNotifyEvent) {
      mTpl = TPL_CALLBACK;
      mEvents[Index].Notify (mPointerNotifyEvent, NULL);
      mTpl = TPL_APPLICATION;
    }
  }
}

STATIC
EFI_STATUS
EFIAPI
FakeLocateProtocol (
  IN  EFI_GUID  *Protocol,
  IN  VOID      *Registration OPTIONAL,
  OUT VOID      **Interface
  )
{
  return EFI_NOT_FOUND;   // no DevicePathToText: the driver must cope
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
  mFakeBs.LocateHandleBuffer               = FakeLocateHandleBuffer;
  mFakeBs.HandleProtocol                   = FakeHandleProtocol;
  mFakeBs.LocateProtocol                   = FakeLocateProtocol;
  mFakeBs.RegisterProtocolNotify           = FakeRegisterProtocolNotify;
  mFakeBs.LocateHandle                     = FakeLocateHandle;
  ResetMice (FALSE);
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
  EFI_STATUS  Status;
  UINTN       Before = mLogLines;

  memset (S, 0xA5, sizeof (*S));
  // OpenCanopy polls from a timer
  mTpl   = TPL_CALLBACK;
  Status = P->GetState (P, S);
  mTpl   = TPL_APPLICATION;
  CHECK (mLogLines == Before, "GetState logged %zu line(s) from timer context", (size_t)(mLogLines - Before));
  return Status;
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
  P->GetState (P, &S);
  MOVE (1, 2);
  P->GetState (P, &S);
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


STATIC
EFI_STATUS
ReadMouse (
  FAKE_MOUSE                *Mouse,
  EFI_SIMPLE_POINTER_STATE  *State
  )
{
  memset (State, 0xA5, sizeof (*State));
  return Mouse->Protocol.GetState (&Mouse->Protocol, State);
}

STATIC
VOID
TestPs2Duplicates (
  VOID
  )
{
  EFI_ABSOLUTE_POINTER_PROTOCOL  *P;
  EFI_ABSOLUTE_POINTER_STATE     S;
  EFI_SIMPLE_POINTER_STATE       M;
  UINTN                          Lines;

  // device paths
  CHECK (VmmsIsPs2Mouse ((EFI_DEVICE_PATH_PROTOCOL *)&mPs2Path), "VMware's Acpi(PNP0303,0x1) pointer is the PS/2 mouse");
  CHECK (!VmmsIsPs2Mouse ((EFI_DEVICE_PATH_PROTOCOL *)&mUsbPath), "USB mouse is not");
  {
    FAKE_PS2_PATH  Other = mPs2Path;
    Other.Mouse.HID = EISA_PNP_ID (0x0F13);
    CHECK (VmmsIsPs2Mouse ((EFI_DEVICE_PATH_PROTOCOL *)&Other), "PNP0F13 is");
    Other.Mouse.HID = EISA_PNP_ID (0x0F03);
    CHECK (VmmsIsPs2Mouse ((EFI_DEVICE_PATH_PROTOCOL *)&Other), "PNP0F03 is");
    Other.Mouse.HID = EISA_PNP_ID (0x0501);
    CHECK (!VmmsIsPs2Mouse ((EFI_DEVICE_PATH_PROTOCOL *)&Other), "a serial port (PNP0501) is not");
    Other.Mouse.HID = 0x0F1312D1;   // not an EISA PNP id
    CHECK (!VmmsIsPs2Mouse ((EFI_DEVICE_PATH_PROTOCOL *)&Other), "non-PNP id");
    Other.Lpc.Header.Length[0] = 0;
    CHECK (!VmmsIsPs2Mouse ((EFI_DEVICE_PATH_PROTOCOL *)&Other), "malformed path rejected");
  }

  // ---- the mice appear after VmwareMouse loads (the usual order) ----
  ResetAll (DeviceVmmouse);
  gHostDebugEnabled = TRUE;
  gHostDebugHook    = RecordLog;
  mLogLines = mLogLinesAtRaisedTpl = 0;
  P = Load ();
  CHECK (mPointerNotifyEvent != NULL && mEvents[(UINTN)mPointerNotifyEvent - 1].Type == EVT_NOTIFY_SIGNAL && mEvents[(UINTN)mPointerNotifyEvent - 1].Tpl == TPL_CALLBACK, "pointer notification registered at TPL_CALLBACK");
  CHECK (mPs2.Protocol.GetState == FakeMouseGetState, "nothing to hook at load");
  Lines = mLogLines;
  MiceAppear ();
  CHECK (mPs2.Protocol.GetState == VmmsMutedGetState, "PS/2 mouse hooked when it appears");
  CHECK (mUsb.Protocol.GetState == FakeMouseGetState && mSplitter.Protocol.GetState == FakeSplitterGetState, "USB mouse and the splitter left alone");
  CHECK (mLogLines == Lines + 3, "one log line per pointer (%zu)", (size_t)(mLogLines - Lines));
  CHECK (mDevice.MutedCount == 1, "hooked once");
  // a repeat notification for the same handle doesn't hook it twice
  mNewHandle[0] = H_PS2;
  mNewHandles   = 1;
  mEvents[(UINTN)mPointerNotifyEvent - 1].Notify (mPointerNotifyEvent, NULL);
  CHECK (mDevice.MutedCount == 1 && mPs2.Protocol.GetState == VmmsMutedGetState, "not hooked twice");

  // before first use and before any vmmouse data the PS/2 mouse works normally
  Ps2Packet (FALSE, 5);
  CHECK (ReadMouse (&mPs2, &M) == EFI_SUCCESS && M.RelativeMovementX == 5, "PS/2 passes through before first use");
  Poll (P, &S);            // first use: absolute mode, queue empty
  Ps2Packet (TRUE, 0);
  CHECK (ReadMouse (&mSplitter, &M) == EFI_SUCCESS && M.LeftButton, "PS/2 press through the splitter while vmmouse has nothing");

  // the race in VMware: the PS/2 doorbell is read before vmmouse's packet.
  // vmmouse has data queued, so it is already a duplicate; the press the
  // consumer saw is released once, then silence.
  MOVE (100, 200);
  Ps2Packet (TRUE, 1);
  CHECK (ReadMouse (&mSplitter, &M) == EFI_SUCCESS && !M.LeftButton && !M.RightButton && M.RelativeMovementX == 0, "pending press released once");
  CHECK (mDev.Count == 4, "vmmouse data left for GetState");
  Ps2Packet (FALSE, 1);
  CHECK (ReadMouse (&mPs2, &M) == EFI_NOT_READY && !mPs2.HasPending, "then silent, but drained");
  CHECK (Poll (P, &S) == EFI_SUCCESS && S.CurrentX == 100, "vmmouse packet still delivered");

  // the drift from the second log: doorbell motion never reaches the consumer
  {
    UINTN  I, Leaked = 0;
    for (I = 0; I < 50; ++I) {
      MOVE (100 + (UINT32)I, 200 + (UINT32)I);
      Ps2Packet (FALSE, 1);
      if (ReadMouse (&mSplitter, &M) == EFI_SUCCESS && (M.RelativeMovementX != 0 || M.RelativeMovementY != 0)) {
        ++Leaked;
      }

      Poll (P, &S);
    }

    CHECK (Leaked == 0 && S.CurrentX == 149, "no PS/2 motion leaks (%zu)", (size_t)Leaked);
  }

  // the click from the logs: arrives on both paths, reaches the consumer once
  LEFT_AT (100, 200);
  Ps2Packet (TRUE, 0);
  CHECK (ReadMouse (&mPs2, &M) == EFI_NOT_READY, "duplicate press hidden");
  CHECK (Poll (P, &S) == EFI_SUCCESS && S.ActiveButtons == EFI_ABSP_TouchActive, "press from vmmouse");
  MOVE (100, 200);
  Ps2Packet (FALSE, 0);
  CHECK (ReadMouse (&mSplitter, &M) == EFI_NOT_READY, "duplicate release hidden");
  CHECK (Poll (P, &S) == EFI_SUCCESS && S.ActiveButtons == 0, "release from vmmouse");

  // USB mouse untouched throughout
  mUsb.Pending.LeftButton = TRUE;
  mUsb.HasPending         = TRUE;
  CHECK (ReadMouse (&mUsb, &M) == EFI_SUCCESS && M.LeftButton, "USB mouse still reports");

  // vmmouse fails for good: the PS/2 mouse comes back
  mDev.Kind   = DeviceAbsent;
  mDev.Status = VMMS_ERROR;
  Poll (P, &S);
  Ps2Packet (FALSE, 3);
  CHECK (ReadMouse (&mPs2, &M) == EFI_SUCCESS && M.RelativeMovementX == 3, "PS/2 back when vmmouse fails");
  mDev.Kind = DeviceVmmouse;
  P->Reset (P, FALSE);
  MOVE (1, 1);
  Poll (P, &S);
  Ps2Packet (FALSE, 3);
  CHECK (ReadMouse (&mPs2, &M) == EFI_NOT_READY, "muted again once vmmouse is back");

  // ExitBootServices: the PS/2 mouse's own GetState is put back, nothing logged
  Lines = mLogLines;
  mEvents[FindEvent (EVT_SIGNAL_EXIT_BOOT_SERVICES)].Notify (NULL, NULL);
  CHECK (mPs2.Protocol.GetState == FakeMouseGetState && mDevice.MutedCount == 0, "PS/2 handler restored at ExitBootServices");
  CHECK (mLogLines == Lines, "nothing logged at ExitBootServices");
  CHECK (mLogLinesAtRaisedTpl == 0, "%zu line(s) logged above TPL_CALLBACK", (size_t)mLogLinesAtRaisedTpl);

  // ---- mice already there at load ----
  ResetAll (DeviceVmmouse);
  ResetMice (TRUE);
  P = Load ();
  CHECK (mPs2.Protocol.GetState == VmmsMutedGetState && mDevice.MutedCount == 1, "hooked at load when already present");

  // ---- no protocol notification available: still hooks what exists, no crash ----
  ResetAll (DeviceVmmouse);
  mRegisterNotifyResult = EFI_OUT_OF_RESOURCES;
  P = Load ();
  CHECK (P != NULL && mPointerNotifyEvent == NULL, "works without the notification");
  CHECK (mEvents[mEventCount - 1].Closed, "notify event closed when registration fails");

  // a GetState the driver doesn't know is refused, not followed
  {
    FAKE_MOUSE  Stray;
    ZeroMem (&Stray, sizeof (Stray));
    CHECK (VmmsMutedGetState (&Stray.Protocol, &M) == EFI_DEVICE_ERROR, "unknown instance");
  }

  gHostDebugHook    = NULL;
  gHostDebugEnabled = FALSE;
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
  TestPs2Duplicates ();

  printf ("%zu mouse tests, %zu failures\n", (size_t)mTests, (size_t)mFailures);
  return mFailures != 0;
}
