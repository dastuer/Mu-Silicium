//
// Copyright (c) 2011 - 2025, Arm Limited. All rights reserved.
// SPDX-License-Identifier: BSD-2-Clause-Patent
//

#include <AsmMacroLib.h>

#include <Library/ArmLib.h>

//
// SCTRL_EL1 Bits
//
.set CTRL_SPAN_BIT, BIT23

//
// rmx2202 stage-card (v15): colour-coded bands painted straight into the live
// scanout framebuffer with the MMU still off. Each stage of the entry path
// gets its OWN colour, so the readout is "which colour is the lowest one on
// screen", not "how tall is the painted region" — v14 tried the latter and the
// answer was ambiguous because the pre-jump band and the first ME band were
// both magenta.
//
// Colours are chosen for what the PANEL shows, not what we store: the display
// swaps red and blue (v8: cyan looked yellow, orange looked blue), so a stored
// 0xFF0000FF comes out RED and 0xFFFF0000 comes out BLUE. Values below are the
// stored ones, and the comment says what the eye sees.
//
//   0xE5180000 (+2.0000MB) BLUE   _ModuleEntryPoint entered (branch landed)
//   0xE5240000 (+2.2500MB) YELLOW our own stack installed (no C call yet)
//   0xE5280000 (+2.5000MB) CYAN   PlatformAssemblyInitialize + SPAN + VFP OK
//   0xE52C0000 (+2.7500MB) RED    exception level set up, stack cleared
//   0xE5300000 (+3.0000MB) PURPLE SecEntry address resolved, about to `blr`
//
// The stack is installed BEFORE the first C call on purpose. The upstream code
// only sets sp at MainEntryPoint, leaving the first `bl` to run on whatever
// stack the bootloader handed us; if that region is not writable in this boot
// context the C prologue dies on its first push. Installing our own stack first
// removes that dependency and makes a failure inside PlatformAssemblyInitialize
// an unambiguous "the stack region itself is bad" signal.
//
// v16: `ldr x0, =SecEntry` was replaced by a PC-relative `adrp`+`add`. That
// literal load was the ONLY memory read on the whole entry path (everything
// else is movz/movk immediates, and BootShim only invalidated the I-cache).
// The FD is written to DRAM by ABL, so a stale D-cache line at the literal's
// address would hand `blr` a garbage target — which matches v15 exactly: every
// band through RED painted, then nothing. `adrp`+`add` is resolved by the
// linker and needs no memory access at all, so it cannot be corrupted this way.
//
// Clobbers x9-x11 only; x0-x3 stay live across the macro.
.macro PAINT_BAND, addr, color
  MOV64 (x9, \addr)
  MOV64 (x10, \color)
  mov   x11, #0x40000
91:stp  x10, x10, [x9], #16
  subs  x11, x11, #16
  b.ne  91b
  dsb   sy
.endm

//
// Set sp to the top of the fixed SEC stack region. Leaves x0-x2 holding the
// region base/size/end for the stack-clear loop further down.
//
.macro INSTALL_STACK
  MOV64 (x0, FixedPcdGet64 (PcdCPUCoresStackBase))
  MOV32 (x1, FixedPcdGet32 (PcdCPUCorePrimaryStackSize))
  add   x2, x0, x1
  mov   sp, x2
.endm

ASM_FUNC (_ModuleEntryPoint)

  // Take the stack over before calling into C.
  INSTALL_STACK

  // Do Platform Specific Initialization
  bl    ASM_PFX (PlatformAssemblyInitialize)

  // Disable SPAN
  EL1_OR_EL2 (x0)
1:mrs   x0, sctlr_el1
  orr   x0, x0, #CTRL_SPAN_BIT
  msr   sctlr_el1, x0
2:nop

  // Enable Floating Point
  bl    ASM_PFX (ArmEnableVFP)


  // Setup Exception Vector
  EL1_OR_EL2 (x0)
1:bl    ASM_PFX (SetupExceptionLevel1)
  b     ASM_PFX (MainEntryPoint)
2:bl    ASM_PFX (SetupExceptionLevel2)
  b     ASM_PFX (MainEntryPoint)

ASM_PFX (MainEntryPoint):
  // Stack was installed at entry; re-establish the region bounds and wipe it.
  INSTALL_STACK

  // Clear Stack
  mov   x3, xzr
0:stp   x3, x3, [x0], #16
  cmp   x0, x2
  b.lt  0b


  // Set Jump Location — PC-relative, no memory read (see v16 note above).
  adrp  x0, ASM_PFX (SecEntry)
  add   x0, x0, :lo12:ASM_PFX (SecEntry)


  // Clear Frame Pointer
  mov   x29, xzr

  // Jump to C Code
  blr   x0

  // Do Infinite Spin
  b     .
