## @file
#  VMware guestinfo NVRAM driver for OpenCore - platform description.
#
#  Builds out-of-tree against upstream EDK II (MdePkg only):
#    PACKAGES_PATH=<this repo>:<edk2>  build -p VmwareNvramPkg/VmwareNvramPkg.dsc
#  See build.sh.
#
#  Copyright (C) 2026-2027, David Parsons. All rights reserved.<BR>
#  SPDX-License-Identifier: BSD-3-Clause
##

[Defines]
  PLATFORM_NAME           = VmwareNvramPkg
  PLATFORM_GUID           = 0D3E4C3B-6E52-4B7C-9F1A-7C2C5B8A4E11
  PLATFORM_VERSION        = 1.0
  DSC_SPECIFICATION       = 0x0001001C
  OUTPUT_DIRECTORY        = Build/VmwareNvramPkg
  SUPPORTED_ARCHITECTURES = IA32|X64
  BUILD_TARGETS           = DEBUG|RELEASE|NOOPT
  SKUID_IDENTIFIER        = DEFAULT

#
# Common EDK II library mappings (RegisterFilterLib, StackCheckLib, ...).
#
!include MdePkg/MdeLibs.dsc.inc

[LibraryClasses]
  BaseLib|MdePkg/Library/BaseLib/BaseLib.inf
  BaseMemoryLib|MdePkg/Library/BaseMemoryLibRepStr/BaseMemoryLibRepStr.inf
  DebugLib|VmwareNvramPkg/Library/OcLogDebugLib/OcLogDebugLib.inf
  DebugPrintErrorLevelLib|MdePkg/Library/BaseDebugPrintErrorLevelLib/BaseDebugPrintErrorLevelLib.inf
  MemoryAllocationLib|MdePkg/Library/UefiMemoryAllocationLib/UefiMemoryAllocationLib.inf
  PcdLib|MdePkg/Library/BasePcdLibNull/BasePcdLibNull.inf
  PrintLib|MdePkg/Library/BasePrintLib/BasePrintLib.inf
  UefiBootServicesTableLib|MdePkg/Library/UefiBootServicesTableLib/UefiBootServicesTableLib.inf
  UefiDriverEntryPoint|MdePkg/Library/UefiDriverEntryPoint/UefiDriverEntryPoint.inf
  UefiRuntimeServicesTableLib|MdePkg/Library/UefiRuntimeServicesTableLib/UefiRuntimeServicesTableLib.inf
  VmwareRpcLib|VmwareNvramPkg/Library/VmwareRpcLib/VmwareRpcLib.inf

[PcdsFixedAtBuild]
  #
  # Same logging policy as OpenCorePkg. Upstream's default PcdDebugPropertyMask
  # is 0, which would compile every DEBUG() into a no-op.
  #
!if $(TARGET) == RELEASE
  # DEBUG_PRINT_ENABLED; DEBUG_ERROR | DEBUG_WARN
  gEfiMdePkgTokenSpaceGuid.PcdDebugPropertyMask|0x02
  gEfiMdePkgTokenSpaceGuid.PcdDebugPrintErrorLevel|0x80000002
  gEfiMdePkgTokenSpaceGuid.PcdFixedDebugPrintErrorLevel|0x80000002
!else
  # ASSERT | PRINT | CODE | CLEAR_MEMORY | ASSERT_DEADLOOP; DEBUG_ERROR | DEBUG_WARN | DEBUG_INFO
  gEfiMdePkgTokenSpaceGuid.PcdDebugPropertyMask|0x2F
  gEfiMdePkgTokenSpaceGuid.PcdDebugPrintErrorLevel|0x80000042
  gEfiMdePkgTokenSpaceGuid.PcdFixedDebugPrintErrorLevel|0x80000042
!endif

[Components]
  VmwareNvramPkg/Drivers/VmwareNvram/VmwareNvram.inf
  VmwareNvramPkg/Drivers/VmwareTimeout/VmwareTimeout.inf
  VmwareNvramPkg/Drivers/VmwareMouse/VmwareMouse.inf

[BuildOptions]
  #
  # Test-only: build -D VMWT_TEST_TIMEOUT=N makes VmwareTimeout use a fixed
  # timeout instead of reading the VMX, for testing in QEMU/OVMF.
  #
!ifdef VMWT_TEST_TIMEOUT
  *_*_*_CC_FLAGS = -DVMWT_TEST_TIMEOUT=$(VMWT_TEST_TIMEOUT)
!endif

  #
  # Treat warnings as errors on every toolchain (GCC/CLANG tool_defs already do).
  #
  MSFT:*_*_*_CC_FLAGS = /WX
