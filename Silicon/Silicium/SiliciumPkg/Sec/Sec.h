/**
  Copyright (c) 2011 - 2020, Arm Limited. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef _SEC_H_
#define _SEC_H_

//
// Heap-walk step in flight (0..14 while walking, 15 once the whole heap
// probed clean). The exception handler reads it to keep the walk's hue on
// screen under the LR stripes. Plain global, no library calls involved.
//
extern volatile UINT32 g_WalkStep;

//
// Hue for a walk step (or the "walk done" sentinel). Shared by SecMain,
// which repaints the panel before each step, and the exception handler.
//
UINT32
WalkHue (
  IN UINT32  Step
  );

VOID
SecVectorTable ();

//
// Type = exception class from the vector entry; Elias = ELR (faulting
// instruction); Esr = syndrome; Far = faulting address. Three registers
// because ELR alone localises the fault but cannot explain it.
//
VOID
SecCommonExceptionEntry (
  IN UINT32 Type,
  IN UINTN  Elias,
  IN UINTN  Esr,
  IN UINTN  Far
  );

EFI_STATUS
EFIAPI
MemoryPeim (
  IN EFI_PHYSICAL_ADDRESS  UefiMemoryBase,
  IN UINT64                UefiMemorySize
  );

EFI_STATUS
EFIAPI
PlatformPeim ();

VOID
EFIAPI
ProcessLibraryConstructorList ();

#endif /* _SEC_H_ */
