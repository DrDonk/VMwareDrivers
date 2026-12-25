;------------------------------------------------------------------------------
; @file
;   VMware low-bandwidth backdoor call (X64, MS x64 ABI).
;
;   Copyright (C) 2026-2027, David Parsons. All rights reserved.<BR>
;   SPDX-License-Identifier: BSD-3-Clause
;------------------------------------------------------------------------------

  DEFAULT REL
  SECTION .text

;------------------------------------------------------------------------------
; VOID
; EFIAPI
; VmwBackdoorInOut (
;   IN OUT VMW_BACKDOOR_REGS  *Regs     // RCX
;   );
;
; VMW_BACKDOOR_REGS is { UINT32 Eax, Ebx, Ecx, Edx, Esi, Edi; }.
; All six registers are loaded, IN EAX, DX is executed, and all six are
; stored back. RBX, RSI and RDI are callee-saved in the MS ABI.
;------------------------------------------------------------------------------
global ASM_PFX(VmwBackdoorInOut)
ASM_PFX(VmwBackdoorInOut):
  push    rbx
  push    rsi
  push    rdi
  push    rcx                     ; keep Regs pointer across the call

  mov     eax, [rcx + 0]
  mov     ebx, [rcx + 4]
  mov     esi, [rcx + 16]
  mov     edi, [rcx + 20]
  mov     edx, [rcx + 12]
  mov     ecx, [rcx + 8]          ; RCX last, it held the pointer

  in      eax, dx

  push    rcx
  mov     rcx, [rsp + 8]          ; reload Regs pointer
  mov     [rcx + 0],  eax
  mov     [rcx + 4],  ebx
  pop     rax                     ; returned ECX
  mov     [rcx + 8],  eax
  mov     [rcx + 12], edx
  mov     [rcx + 16], esi
  mov     [rcx + 20], edi

  pop     rcx
  pop     rdi
  pop     rsi
  pop     rbx
  ret
