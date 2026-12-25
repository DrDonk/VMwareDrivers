/** @file
  Forced include for host builds of EDK II BaseLib sources: stands in for the
  AutoGen.h that the EDK II build would generate.

  Copyright (C) 2026-2027, David Parsons. All rights reserved.<BR>
  SPDX-License-Identifier: BSD-3-Clause
**/

#ifndef VMWARE_NVRAM_HOST_AUTOGEN_H
#define VMWARE_NVRAM_HOST_AUTOGEN_H

#define _PCD_GET_MODE_32_PcdMaximumAsciiStringLength    1000000U
#define _PCD_GET_MODE_32_PcdMaximumUnicodeStringLength  1000000U
#define _PCD_GET_MODE_32_PcdMaximumLinkedListLength     1000000U
#define _PCD_GET_MODE_BOOL_PcdVerifyNodeInList          0
#define _PCD_GET_MODE_8_PcdDebugPropertyMask            0x0F
#define _PCD_GET_MODE_32_PcdFixedDebugPrintErrorLevel   0xFFFFFFFFU

#endif
