/**
  Copyright (c) 2012-2013, ARM Limited. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "Sec.h"

#include <Library/DebugLib.h>
#include <Library/PrintLib.h>
#include <Library/SerialPortLib.h>

//
// Fault readout: the low 16 bits of LR as 16 stacked bars.
//
// Read top to bottom; BLUE = 1, ORANGE = 0. Neither colour is black, so the
// readout cannot be confused with an unpainted screen, and no white is used
// because the panel's own splash background is white.
//
// Every bar is a CONTIGUOUS linear fill, never a row-strided bitmap. That
// matters: the stage bands were only ever readable because they are contiguous
// fills, while an attempt to draw text came out sheared into dots — the real
// row pitch of this buffer does not match 1080 pixels. A contiguous block
// occupies however many rows it occupies, so no stride is involved and the
// readout cannot be distorted by that unknown.
//
// v75 — DISABLED overlaying bars on text area.
// Previously, FAULT_BARS_BASE was placed at 0xE4D00000 + 4MB (row 970), which
// painted right across the middle of the display and completely obliterated
// all console text below row 16!
// Instead, print the exception details directly to the framebuffer console
// so the exact ELR/ESR/FAR is visible as text along with all prior trace lines.
//
#define ENABLE_FAULT_BARS  0

#define FAULT_BARS_BASE    (0xE4D00000ULL + 0x400000ULL)   /* +4.0MB */
#define FAULT_BAR_BYTES    0x14000ULL                      /* 80KB per bit */
#define FAULT_BAR_COUNT    16
#define FAULT_GROUP_BYTES  (FAULT_BAR_COUNT * 0x14000ULL)  /* one 16-bit field */
#define FAULT_GAP_BYTES    0x40000ULL                      /* 256KB between   */
#define FAULT_PANEL_BYTES  0x500000ULL                     /* 5MB: three groups + hue */

#define COLOR_ZERO         0xFFFF8000   /* orange (BGRA/RGBA safe)  */
#define COLOR_ONE          0xFF0080FF   /* blue   (BGRA/RGBA safe)  */

#if ENABLE_FAULT_BARS
//
// Plain stores, no stack, no library, no serial port: this runs while the fault
// may itself have been the stack, and before the MMU, malloc or the UART are
// usable. Calling anything here risks faulting again and re-entering the
// handler, which is what made the screen flicker.
//
STATIC
VOID
FillRange (
  IN UINT64  Base,
  IN UINT64  Bytes,
  IN UINT32  Color
  )
{
  volatile UINT32 *Pix   = (volatile UINT32 *)(UINTN)Base;
  UINTN            Words = (UINTN)(Bytes / sizeof (UINT32));

  for (UINTN i = 0; i < Words; i++) {
    Pix[i] = Color;
  }
}

STATIC
VOID
DrawBars (
  IN UINT64  Base,
  IN UINT32  Value
  )
{
  for (UINT32 Bit = 0; Bit < FAULT_BAR_COUNT; Bit++) {
    UINT64 BarBase = Base + (UINT64)(FAULT_BAR_COUNT - 1 - Bit) * FAULT_BAR_BYTES;

    FillRange (BarBase, FAULT_BAR_BYTES, (((UINT64)Value >> Bit) & 1) ? COLOR_ONE : COLOR_ZERO);
  }
}
#endif

VOID
SecCommonExceptionEntry (
  IN UINT32 Type,
  IN UINTN  Elias,
  IN UINTN  Esr,
  IN UINTN  Far
  )
{
  CHAR8  Buf[128];
  UINTN  Len;

  //
  // First, print the exception to the frame buffer serial console so it is legible!
  //
  Len = AsciiSPrint (
          Buf,
          sizeof (Buf),
          "\r\n*** EXCEPTION 0x%x ***\r\nELR: 0x%016lx\r\nESR: 0x%016lx\r\nFAR: 0x%016lx\r\n",
          Type,
          (UINT64)Elias,
          (UINT64)Esr,
          (UINT64)Far
          );
  if (Len > 0) {
    SerialPortWrite ((UINT8 *)Buf, Len);
  }

#if ENABLE_FAULT_BARS
  //
  // Repaint the heap-walk hue across the whole panel first: if the fault came
  // from inside the walk, this is the step that died, and it must survive the
  // stripes. The hue stays visible above the stripe zone; the stripe groups are
  // drawn over the lower part exactly as before.
  //
  FillRange (FAULT_BARS_BASE, FAULT_PANEL_BYTES, WalkHue (g_WalkStep));

  //
  // Three groups of 16 bars, top to bottom. Read each top-down, BLUE = 1,
  // ORANGE = 0, bit 15 at the top of its group:
  //
  //   +4.00MB  ELR[15:0]   which instruction block faulted
  //   +5.50MB  ESR[15:0]   EC[15:10] class / [5:0] DFSC or IFSC
  //   +7.00MB  FAR[15:0]   faulting address, low half
  //
  // The syndrome is what makes this actionable: 0x25/0x35 in the low bits is a
  // data abort, bit 6 is the write flag, and EC 0x24 says the fault came from a
  // lower exception level. Colour alone never separated those.
  //
  DrawBars (FAULT_BARS_BASE,                                   (UINT32)Elias);
  DrawBars (FAULT_BARS_BASE + FAULT_GROUP_BYTES + FAULT_GAP_BYTES, (UINT32)Esr);
  DrawBars (FAULT_BARS_BASE + 2 * (FAULT_GROUP_BYTES + FAULT_GAP_BYTES), (UINT32)Far);
#endif

  __asm__ __volatile__ ("dsb sy" : : : "memory");

  // Stop here.
  for (;;) {
    __asm__ __volatile__ ("wfi");
  }
}
