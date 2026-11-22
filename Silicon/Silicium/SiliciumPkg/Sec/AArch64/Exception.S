//
// Copyright (c) 2011-2021, Arm Limited. All rights reserved.
// SPDX-License-Identifier: BSD-2-Clause-Patent
//

#include <AsmMacroLib.h>

#include <AArch64/AArch64.h>

.text

//
// Exception Handler
//
// Three registers instead of one, because LR alone says where the fault was
// reported but not why it happened or what address it touched:
//
//   x0  exception type (from the vector entry)
//   x1  ELR_EL1/ELR_EL2 — the instruction that faulted
//   x2  ESR_EL1/ESR_EL2 — syndrome: DFSC/IFSC tells abort kind, WnR tells
//                         read vs write, EC tells which exception class
//   x3  FAR_EL1/FAR_EL2 — the faulting address, when the fault sets one
//
// Reading these costs three MRS and no memory, so it stays safe in a handler
// that must not fault again.
//
#define TO_HANDLER                         \
  EL1_OR_EL2 (x1)                          \
1:mrs  x1, elr_el1                        ;\
  mrs   x2, esr_el1                        ;\
  mrs   x3, far_el1                        ;\
  b     3f                                 ;\
2:mrs  x1, elr_el2                        ;\
  mrs   x2, esr_el2                        ;\
  mrs   x3, far_el2                        ;\
3:bl   ASM_PFX (SecCommonExceptionEntry)  ;

//
// Excetion Vector
//
#define EXCEPTION_VECTOR                                  \
VECTOR_ENTRY (SecVectorTable, ARM_VECTOR_CUR_SP0_SYNC)    \
_DefaultSyncExceptHandler_t:                              \
  mov   x0, #EXCEPT_AARCH64_SYNCHRONOUS_EXCEPTIONS       ;\
  TO_HANDLER                                             ;\
                                                          \
VECTOR_ENTRY (SecVectorTable, ARM_VECTOR_CUR_SP0_IRQ)     \
_DefaultIrq_t:                                            \
  mov   x0, #EXCEPT_AARCH64_IRQ                          ;\
  TO_HANDLER                                             ;\
                                                          \
VECTOR_ENTRY (SecVectorTable, ARM_VECTOR_CUR_SP0_FIQ)     \
_DefaultFiq_t:                                            \
  mov   x0, #EXCEPT_AARCH64_FIQ                          ;\
  TO_HANDLER                                             ;\
                                                          \
VECTOR_ENTRY (SecVectorTable, ARM_VECTOR_CUR_SP0_SERR)    \
_DefaultSError_t:                                         \
  mov   x0, #EXCEPT_AARCH64_SERROR                       ;\
  TO_HANDLER                                             ;\
                                                          \
VECTOR_ENTRY (SecVectorTable, ARM_VECTOR_CUR_SPX_SYNC)    \
_DefaultSyncExceptHandler_h:                              \
  mov   x0, #EXCEPT_AARCH64_SYNCHRONOUS_EXCEPTIONS       ;\
  TO_HANDLER                                             ;\
                                                          \
VECTOR_ENTRY (SecVectorTable, ARM_VECTOR_CUR_SPX_IRQ)     \
_DefaultIrq_h:                                            \
  mov   x0, #EXCEPT_AARCH64_IRQ                          ;\
  TO_HANDLER                                             ;\
                                                          \
VECTOR_ENTRY (SecVectorTable, ARM_VECTOR_CUR_SPX_FIQ)     \
_DefaultFiq_h:                                            \
  mov   x0, #EXCEPT_AARCH64_FIQ                          ;\
  TO_HANDLER                                             ;\
                                                          \
VECTOR_ENTRY (SecVectorTable, ARM_VECTOR_CUR_SPX_SERR)    \
_DefaultSError_h:                                         \
  mov   x0, #EXCEPT_AARCH64_SERROR                       ;\
  TO_HANDLER                                             ;\
                                                          \
VECTOR_ENTRY (SecVectorTable, ARM_VECTOR_LOW_A64_SYNC)    \
_DefaultSyncExceptHandler_LowerA64:                       \
  mov   x0, #EXCEPT_AARCH64_SYNCHRONOUS_EXCEPTIONS       ;\
  TO_HANDLER                                             ;\
                                                          \
VECTOR_ENTRY (SecVectorTable, ARM_VECTOR_LOW_A64_IRQ)     \
_DefaultIrq_LowerA64:                                     \
  mov   x0, #EXCEPT_AARCH64_IRQ                          ;\
  TO_HANDLER                                             ;\
                                                          \
VECTOR_ENTRY (SecVectorTable, ARM_VECTOR_LOW_A64_FIQ)     \
_DefaultFiq_LowerA64:                                     \
  mov   x0, #EXCEPT_AARCH64_FIQ                          ;\
  TO_HANDLER                                             ;\
                                                          \
VECTOR_ENTRY (SecVectorTable, ARM_VECTOR_LOW_A64_SERR)    \
_DefaultSError_LowerA64:                                  \
  mov   x0, #EXCEPT_AARCH64_SERROR                       ;\
  TO_HANDLER                                             ;\
                                                          \
VECTOR_ENTRY (SecVectorTable, ARM_VECTOR_LOW_A32_SYNC)    \
_DefaultSyncExceptHandler_LowerA32:                       \
  mov   x0, #EXCEPT_AARCH64_SYNCHRONOUS_EXCEPTIONS       ;\
  TO_HANDLER                                             ;\
                                                          \
VECTOR_ENTRY (SecVectorTable, ARM_VECTOR_LOW_A32_IRQ)     \
_DefaultIrq_LowerA32:                                     \
  mov   x0, #EXCEPT_AARCH64_IRQ                          ;\
  TO_HANDLER                                             ;\
                                                          \
VECTOR_ENTRY (SecVectorTable, ARM_VECTOR_LOW_A32_FIQ)     \
_DefaultFiq_LowerA32:                                     \
  mov   x0, #EXCEPT_AARCH64_FIQ                          ;\
  TO_HANDLER                                             ;\
                                                          \
VECTOR_ENTRY (SecVectorTable, ARM_VECTOR_LOW_A32_SERR)    \
_DefaultSError_LowerA32:                                  \
  mov   x0, #EXCEPT_AARCH64_SERROR                       ;\
  TO_HANDLER                                             ;

//
// Excetion Vector Table
//
VECTOR_TABLE (SecVectorTable, EXCEPTION_VECTOR)

AARCH64_BTI_NOTE ()
