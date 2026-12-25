## @file
#  Host unit tests for VmwareNvram's value/id/attribute parsers.
#  BaseLib is compiled from the real EDK II sources; see HostShim.c for the rest.
#
#  make EDK2_DIR=../.edk2 run
#
#  Copyright (C) 2026-2027, David Parsons. All rights reserved.
#  SPDX-License-Identifier: BSD-3-Clause
##

EDK2_DIR ?= ../.edk2
CC       ?= cc
OUT      := build

UNAME_M := $(shell uname -m)
ifneq (,$(filter x86_64 amd64,$(UNAME_M)))
  PROC_INC := X64
else ifneq (,$(filter arm64 aarch64,$(UNAME_M)))
  PROC_INC := AArch64
else
  $(error unsupported host architecture $(UNAME_M))
endif

DRIVER  := ../VmwareNvramPkg/Drivers/VmwareNvram
BASELIB := $(EDK2_DIR)/MdePkg/Library/BaseLib

SRCS := TestVmwareNvram.c HostShim.c \
        $(DRIVER)/VmwareNvramValue.c \
        $(BASELIB)/String.c $(BASELIB)/SafeString.c $(BASELIB)/LShiftU64.c \
        $(BASELIB)/Math64.c $(BASELIB)/Unaligned.c $(BASELIB)/DivU64x32.c \
        $(BASELIB)/MultU64x32.c $(BASELIB)/RShiftU64.c $(BASELIB)/SwapBytes16.c \
        $(BASELIB)/SwapBytes32.c $(BASELIB)/BitField.c $(BASELIB)/DivU64x32Remainder.c

# Host ABI throughout: no ms_abi, plain va_list. -fshort-wchar so L"" is CHAR16.
CFLAGS += -std=gnu11 -O1 -g -Wall -Werror -fshort-wchar \
          -Wno-unused-parameter -Wno-unused-function -Wno-unknown-warning-option \
          -DEFIAPI= -DNO_MSABI_VA_FUNCS \
          -include HostAutoGen.h \
          -I$(DRIVER) -I../VmwareNvramPkg/Include -I$(EDK2_DIR)/MdePkg/Include -I$(EDK2_DIR)/MdePkg/Include/$(PROC_INC) \
          -I$(BASELIB)

ifneq ($(SANITIZE),0)
  CFLAGS  += -fsanitize=address,undefined -fno-omit-frame-pointer
  LDFLAGS += -fsanitize=address,undefined
endif

PRINTLIB := $(EDK2_DIR)/MdePkg/Library/BasePrintLib
BASELIB_SRCS := $(filter $(BASELIB)/%,$(SRCS))

ENUM_SRCS := TestEnumeration.c HostShim.c \
             $(DRIVER)/VmwareNvram.c $(DRIVER)/VmwareNvramValue.c \
             $(PRINTLIB)/PrintLib.c $(PRINTLIB)/PrintLibInternal.c \
             $(BASELIB_SRCS)

TIMEOUT_SRCS := TestTimeout.c HostShim.c $(BASELIB_SRCS)

MOUSE_SRCS := TestMouse.c HostShim.c $(BASELIB_SRCS)

# rebuild when a driver or package header changes, not only a .c file
HEADERS := $(wildcard $(DRIVER)/*.h ../VmwareNvramPkg/Include/*/*.h)

all: $(OUT)/TestVmwareNvram $(OUT)/TestEnumeration $(OUT)/TestTimeout $(OUT)/TestMouse

$(OUT)/TestMouse: $(MOUSE_SRCS) ../VmwareNvramPkg/Drivers/VmwareMouse/VmwareMouse.c HostAutoGen.h $(HEADERS)
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(MOUSE_SRCS) $(LDFLAGS) -o $@

$(OUT)/TestTimeout: $(TIMEOUT_SRCS) ../VmwareNvramPkg/Drivers/VmwareTimeout/VmwareTimeout.c HostAutoGen.h $(HEADERS)
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(TIMEOUT_SRCS) $(LDFLAGS) -o $@

$(OUT)/TestEnumeration: $(ENUM_SRCS) HostAutoGen.h $(HEADERS) vm/vmnv-test.vmx
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) -I$(PRINTLIB) $(ENUM_SRCS) $(LDFLAGS) -o $@

$(OUT)/TestVmwareNvram: $(SRCS) HostAutoGen.h $(HEADERS)
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(SRCS) $(LDFLAGS) -o $@

run: all
	./$(OUT)/TestVmwareNvram
	./$(OUT)/TestEnumeration $(CURDIR)/vm/vmnv-test.vmx
	./$(OUT)/TestTimeout
	./$(OUT)/TestMouse

clean:
	rm -rf $(OUT)

.PHONY: all run clean
