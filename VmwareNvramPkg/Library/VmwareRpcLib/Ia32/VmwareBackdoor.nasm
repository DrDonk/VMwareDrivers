;------------------------------------------------------------------------------
; @file
;   VMware low-bandwidth backdoor call (IA32, cdecl).
;
;   Copyright (C) 2026-2027, David Parsons. All rights reserved.<BR>
;   SPDX-License-Identifier: BSD-3-Clause
;------------------------------------------------------------------------------

  SECTION .text

;------------------------------------------------------------------------------
; VOID
; EFIAPI
; VmwBackdoorInOut (
;   IN OUT VMW_BACKDOOR_REGS  *Regs     // [esp + 4]
;   );
;------------------------------------------------------------------------------
global ASM_PFX(VmwBackdoorInOut)
ASM_PFX(VmwBackdoorInOut):
  push    ebx
  push    esi
  push    edi
  push    ebp

  mov     ebp, [esp + 20]         ; Regs (4 pushes + return address)

  mov     eax, [ebp + 0]
  mov     ebx, [ebp + 4]
  mov     ecx, [ebp + 8]
  mov     edx, [ebp + 12]
  mov     esi, [ebp + 16]
  mov     edi, [ebp + 20]

  in      eax, dx

  mov     ebp, [esp + 20]         ; reload in case the host touched EBP
  mov     [ebp + 0],  eax
  mov     [ebp + 4],  ebx
  mov     [ebp + 8],  ecx
  mov     [ebp + 12], edx
  mov     [ebp + 16], esi
  mov     [ebp + 20], edi

  pop     ebp
  pop     edi
  pop     esi
  pop     ebx
  ret
