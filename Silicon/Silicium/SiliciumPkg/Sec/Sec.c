/**
  Copyright (c) 2011-2017, ARM Limited. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Library/PcdLib.h>
#include <Library/DebugLib.h>
#include <Library/PrePiLib.h>
#include <Library/DebugAgentLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/SerialPortLib.h>
#include <Library/PlatformSecLib.h>
#include <Library/PrePiHobListPointerLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/MemoryMapHelperLib.h>
#include <Library/TimerLib.h>
#include <Library/HobLib.h>

#include "Sec.h"

//
// v170: defined in FrameBufferSerialPortLib. Resets the crash-log staging for
// this boot (the staging lives in physical RAM and survives warm resets).
//
VOID
EFIAPI
RamoopsBootResetStaging (
  VOID
  );


//
// Keep in step with [boot_shim] keep_panel in the build config.
//
#ifndef CORPSE_KEEP_PANEL
#define CORPSE_KEEP_PANEL 0
#endif

#ifndef MDEPKG_NDEBUG
#if CORPSE_KEEP_PANEL == 0
STATIC
VOID
ClearFrameBuffer (VOID)
{
  EFI_MEMORY_REGION_DESCRIPTOR FrameBufferRegion;

  // Locate "Display Reserved" Memory Region
  LocateMemoryRegionByName ("Display Reserved", &FrameBufferRegion);
  LocateMemoryRegionByName ("Display_Reserved", &FrameBufferRegion);

  // Clear Memory Region
  if (FrameBufferRegion.Address != 0 && FrameBufferRegion.Length != 0) {
    ZeroMem ((VOID *)FrameBufferRegion.Address, FrameBufferRegion.Length);
  }
}
#endif /* CORPSE_KEEP_PANEL */

STATIC
VOID
PrintFirmwareVersion (VOID)
{
  //
  // Corpse mode: see KEEP_PANEL in BootShim.S. When the console is being kept
  // across reboots, this clear would erase the previous run's last lines --
  // which after a reset loop are the only record of where it died.
  //
#if CORPSE_KEEP_PANEL == 0
  ClearFrameBuffer ();
#endif

  // Print UEFI Version Message
  DEBUG ((EFI_D_WARN, "\n"));
  DEBUG ((EFI_D_WARN, "Project Silicium for %a %a\n",            FixedPcdGetPtr (PcdSmbiosSystemManufacturer), FixedPcdGetPtr (PcdSmbiosSystemModel)));
  DEBUG ((EFI_D_WARN, "Firmware Version %s Build at %a on %a\n", PcdGetPtr (PcdFirmwareVersionString), __TIME__, __DATE__));
  DEBUG ((EFI_D_WARN, "\n"));
}
#endif

//
// One-colour result panel.
//
// This port has no working UART and USB never re-enumerates, so once upon a
// time a photo of the framebuffer was the only way out: every milestone
// repainted ONE rectangle at a fixed address and the colour was the answer.
//
// That scaffold is now retired. The character console renders correctly (the
// panel pitch turned out to be the native 1080 after all, see BOOTTEST v50/v51),
// so DEBUG() text below the status line says more than a colour ever could.
// Painting a solid block here would only cover the lower half of that text.
//
// Set RESULT_PANEL to 1 to bring the solid panel back for bisecting a boot that
// dies before the serial port is usable.
//
#define RESULT_PANEL   0

//
// Feature switches, declared up front because FillPanelRange below is shared
// by the two diagnostic painters and must be compiled only when one is on.
// The long rationale for each lives next to its implementation.
//
#define PITCH_RULER        0
#define HW_STRIDE_PROBE    0

#define RESULT_BASE    (0xE4D00000ULL + 0x400000ULL)   /* +4.0MB */
#define RESULT_BYTES   0x300000ULL                     /* 3MB    */

#define RESULT_FAIL    0xFF0000FF   /* blue   */
#define RESULT_OK      0xFF00FF00   /* green  */
#define RESULT_FVFOUND 0xFFFF00FF   /* magenta: FV image file found, entering FfsProcessFvFile */

//
// v42 heap walk — the panel stays ONE solid colour, and that colour names
// the step in flight.
//
// The decompressor keeps aborting while reading the section header of a
// buffer AllocatePages() returned (LR 0x80085F00). HobConstructor proved the
// heap BASE writable long ago, but the allocator hands pages out from the
// top of the region downward, and not one byte above the base has ever been
// proven to be RAM. So the walk touches every page of the actual DXE heap
// region in 4MB steps, reads each word back, and repaints the panel a
// different hue BEFORE probing that step. The screen always shows exactly
// one solid colour:
//
//   red..grey        = hue of the step that was being probed when RAM ran
//                      out (step N covers heap +4N MB .. +4(N+1) MB)
//   dark grey        = the whole heap walked clean, moving on to the FV code
//   green            = decompression finished, DXE Core entered
//   blue             = a named SecMain failure before the walk finished
//
// On an exception the vector handler repaints the same hue above the stripe
// zone, so one photograph carries both the failing step and the faulting
// address. A word that reads back wrong stops the walk with NO stripes, so
// "colour only" can never be confused with an exception.
//
volatile UINT32 g_WalkStep = 0;

#define WALK_STEP_BYTES   0x400000ULL          /* 4MB per step */
#define WALK_DONE_STEP    15                   /* sentinel: heap clean */

STATIC CONST UINT32 mWalkHues[] = {
  0xFFFF0000, /*  0  red        */
  0xFFFF7F00, /*  1  orange     */
  0xFFFFFF00, /*  2  yellow     */
  0xFF80FF00, /*  3  chartreuse */
  0xFF00FF00, /*  4  green      */
  0xFF00FF80, /*  5  spring     */
  0xFF00FFFF, /*  6  cyan       */
  0xFF0080FF, /*  7  azure      */
  0xFF0000FF, /*  8  blue       */
  0xFF8000FF, /*  9  violet     */
  0xFFFF00FF, /* 10  magenta    */
  0xFFFF0080, /* 11  rose       */
  0xFFFFFFFF, /* 12  white      */
  0xFF808080, /* 13  grey       */
  0xFF303030, /* 14  dark grey / walk clean  */
};

UINT32
WalkHue (
  IN UINT32  Step
  )
{
  if (Step >= WALK_DONE_STEP) {
    return mWalkHues[14];
  }

  return mWalkHues[Step];
}

//
// Contiguous fill: no stride, no library, no stack. Used by both the progress
// panel and the hardware readout, because a solid rectangle cannot be distorted
// by an unknown row pitch the way a row-strided bitmap can.
//
#if RESULT_PANEL || HW_STRIDE_PROBE
STATIC
VOID
FillPanelRange (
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
#endif

STATIC
VOID
Show (
  IN UINT32  Color
  )
{
#if RESULT_PANEL
  FillPanelRange (RESULT_BASE, RESULT_BYTES, Color);

  __asm__ __volatile__ ("dsb sy" : : : "memory");
#else
  //
  // Console is live: let the text carry the milestone instead of stamping a
  // rectangle over it. Unused parameter is intentional rather than annotated,
  // to keep the call sites readable.
  //
  (VOID)Color;
#endif
}

//
// v49 fine pitch sweep — diagnostic build, no DXE.
//
// v48 answered a lot even though none of its candidates was correct:
//
//   * All six rules came out smeared, so the true pitch is NOT 1088/1120/
//     1152/1216/1280/2400.
//   * The vertical spacings in that photo are four independent measurements
//     of the same unknown. Slot spacing, and the two end-cap gaps of the
//     green/cyan/magenta candidates, all reduce to sy/Ph and agreed to within
//     5% (8.13 8.02 8.15 8.45 e-4). The geometry model is right; only the
//     absolute scale was missing.
//   * The 40-px end caps measured 38.5 px in the photo, so sx = 0.9625.
//     Assuming an isotropic camera (sy = sx) inverts the agreed ratio to
//     Ph = 0.9625 / 8.13e-4 = 1184. That value is 128-byte aligned
//     (4736 = 37 * 128) and sits exactly between the two neighbours that
//     were already flashed and rejected.
//
// 1184 is therefore an inference, not a reading, so this build does not bet
// on it being exact. It sweeps a fine ladder across the 1150..1220 band:
//
//   Pc == Ph  ->  drift per row is 0        ->  a DEAD STRAIGHT rule
//   Pc != Ph  ->  drift of Pc mod Ph px/row ->  sawtooth / smear
//
// Exactly one rule can be straight, and its colour names the pitch. This test
// needs no calibration, no aspect ratio and no camera model: perspective maps
// straight lines to straight lines, so it cannot promote a wrong candidate.
//
// The switch itself is declared at the top of the file, with the other ones.
//

//
// v50 hardware stride readout — the display controller answers, not the camera.
//
// v48 and v49 both asked the panel to judge a candidate ("is this rule
// straight?"). Every candidate came out smeared, which only ever proved the
// pitch was not in the list; it could never report the value that IS on the
// wire. XBL leaves the display block running to hold continuous splash, and
// the layer pipe keeps its own copy of the scanout address and the row stride.
// SEC runs with the MMU off, so those MMIO words are reachable at their
// physical addresses before MemoryPeim builds any page tables.
//
// The readout reuses the contiguous-fill bars rather than text: a solid block
// occupies whatever rows it occupies, so no stride enters the drawing and the
// picture cannot be distorted by the very unknown being measured.
//
//   band at +3.75MB, 256KB   GREEN  matched, value below is authoritative
//                            YELLOW no match in the splash window, value is
//                                   the first usable pipe XBL left configured
//                            RED    no pipe reported a plausible stride
//   16 bars at +4.00MB       SRC_YSTRIDE0[15:0], bit 15 topmost
//   16 bars at +6.00MB       SRC0_ADDR[31:16], 0xE4D0 confirms 0xE4D00000
//
// Magnitude alone separates the plausible units: a 1080-wide panel means a
// byte stride near 4700 and a pixel stride near 1180, and the two cannot be
// confused once the number is on screen.
//
#define MDSS_MDP_BASE      0x0AE01000ULL
#define SSPP_REG_SRC0_ADDR     0x14
#define SSPP_REG_SRC_YSTRIDE0  0x24

//
// Explicit layer-pipe instances instead of walking the whole aperture: a read
// to an unimplemented offset can raise a synchronous external abort even with
// the MMU off, and that would land in the exception handler instead of
// producing a readout. These are the SSPP block offsets of the lahaina DPU as
// laid out by the mainline qcom display driver.
//
STATIC CONST UINT32 mSsppOffset[] = {
  0x00004000,   /* VIG0  */
  0x00006000,   /* VIG1  */
  0x00008000,   /* VIG2  */
  0x0000A000,   /* VIG3  */
  0x00024000,   /* DMA0  */
  0x00026000,   /* DMA1  */
  0x00028000,   /* DMA2  */
  0x0002A000,   /* DMA3  */
};

//
// Splash lives somewhere in this window on every lahaina variant seen so far
// (0xE1000000, 0xE5700000 and 0xE4D00000 all appear in this device's own
// XBL as candidates, only the last one uncommented).
//
#define SPLASH_WINDOW_LO   0xE0000000ULL
#define SPLASH_WINDOW_HI   0xE8000000ULL

#define HW_PANEL_START     (0xE4D00000ULL + 0x3C0000ULL)   /* +3.75MB */
#define HW_PANEL_BYTES     0x300000ULL                     /* 3MB     */
#define HW_BAND_BYTES      0x040000ULL                     /* status  */
#define HW_BAR_BYTES       0x14000ULL                      /* per bit */
#define HW_BAR_COUNT       16
#define HW_BARS_SKIP       0x040000ULL                     /* after band */
#define HW_GAP_BYTES       0x040000ULL                     /* between groups */

#define HW_FOUND           0xFF00FF00   /* green  */
#define HW_FALLBACK        0xFFFFFF00   /* yellow */
#define HW_NOTFOUND        0xFFFF0000   /* red    */

#define FB_BASE_PHYS       0xE4D00000ULL
#define FB_BYTES           0x02400000ULL   /* region MemoryMapLib reserves */
#define RULER_SLOT_BYTES   0x100000ULL     /* 1MB per candidate, 7 of them */
#define RULER_X            40              /* horizontal start column      */
#define RULER_CAP          36              /* px, length of each end cap   */
#define RULER_HEIGHT       200             /* 200*1216*4 = 972KB, one slot */
#define RULER_THICK        8               /* px, line thickness           */

#if PITCH_RULER
STATIC CONST UINT32 mRulerPitch[] = {
  1152, 1168, 1176, 1184, 1192, 1200, 1216
};

STATIC CONST UINT32 mRulerColor[] = {
  0xFFFF0000,   /* red     : 1152 */
  0xFFFF7F00,   /* orange  : 1168 */
  0xFFFFFF00,   /* yellow  : 1176 */
  0xFF00FF00,   /* green   : 1184  <- derived candidate */
  0xFF00FFFF,   /* cyan    : 1192 */
  0xFF0080FF,   /* blue    : 1200 */
  0xFFFF00FF,   /* magenta : 1216 */
};

STATIC
VOID
DrawPitchRuler (VOID)
{
  UINT32  *Fb    = (UINT32 *)(UINTN)FB_BASE_PHYS;
  UINTN    Words = (UINTN)(FB_BYTES / sizeof (UINT32));

  // Black canvas: whatever survives is one of the candidate rules.
  for (UINTN i = 0; i < Words; i++) {
    Fb[i] = 0;
  }

  for (UINTN c = 0; c < ARRAY_SIZE (mRulerPitch); c++) {
    UINT32  Pitch = mRulerPitch[c];
    UINT32  Color = mRulerColor[c];
    UINT32  *Base = Fb + (c * (UINTN)(RULER_SLOT_BYTES / sizeof (UINT32)));

    // Vertical rule: one word per row at this candidate's stride. This is the
    // line that must come out dead straight if the candidate is correct.
    for (UINTN y = 0; y <= RULER_HEIGHT; y++) {
      for (UINTN t = 0; t < RULER_THICK; t++) {
        Base[y * Pitch + RULER_X + t] = Color;
      }
    }

    // Two end caps, written with the same stride, so a correct candidate is a
    // bracket rather than a bare line.
    for (UINTN t = 0; t < RULER_THICK; t++) {
      for (UINTN x = 0; x < RULER_CAP; x++) {
        Base[t * Pitch + RULER_X + x]                            = Color;
        Base[(RULER_HEIGHT + t) * Pitch + RULER_X + x]           = Color;
      }
    }
  }

  __asm__ __volatile__ ("dsb sy" : : : "memory");

  // Nothing may repaint the ruler, so this build goes no further.
  for (;;) {
    __asm__ __volatile__ ("wfi");
  }
}
#endif /* PITCH_RULER */

#if HW_STRIDE_PROBE
//
// v50: paint one 16-bit value as 16 contiguous bars, bit 15 at the lowest
// address so the stack reads top-down when photographed. Base is advanced in
// place so several values can share one panel without recomputing offsets.
//
STATIC
VOID
DrawValueBars (
  IN OUT UINT64 *Base,
  IN     UINT32  Value
  )
{
  for (UINT32 Bit = 0; Bit < HW_BAR_COUNT; Bit++) {
    UINT32  Color = ((Value >> Bit) & 1) ? 0xFF0080FF : 0xFFFF8000;

    FillPanelRange (
      *Base + (UINT64)(HW_BAR_COUNT - 1 - Bit) * HW_BAR_BYTES,
      HW_BAR_BYTES,
      Color
      );
  }

  *Base += (UINT64)HW_BAR_COUNT * HW_BAR_BYTES + HW_GAP_BYTES;
}

//
// v50: read the live scanout address and stride straight out of the DPU.
//
// Walks the layer-pipe aperture looking for a pipe whose SRC0_ADDR points into
// this device's splash window; that is the pipe XBL configured for the boot
// splash. The stride it reports is what the hardware is actually fetching, so
// it settles the pitch question without any inference from photographs.
//
// Returns the byte stride, or 0 when nothing matched. *AddrOut receives the
// scanout address that was seen, for the second set of bars.
//
STATIC
UINT32
ProbeDpuStride (
  OUT UINT32 *AddrOut
  )
{
  UINT32  FallbackStride = 0;
  UINT32  FallbackAddr   = 0;

  *AddrOut = 0;

  for (UINTN i = 0; i < ARRAY_SIZE (mSsppOffset); i++) {
    volatile UINT32 *Pipe = (volatile UINT32 *)(UINTN)(MDSS_MDP_BASE + mSsppOffset[i]);
    UINT32           Addr = Pipe[SSPP_REG_SRC0_ADDR / sizeof (UINT32)];
    UINT32           Stride;

    //
    // A live pipe points somewhere; an unused one reads 0 or all-ones. The
    // splash window test is what separates the pipe XBL actually drives from
    // the others, since SEC itself has not programmed any of them.
    //
    if ((Addr < SPLASH_WINDOW_LO) || (Addr >= SPLASH_WINDOW_HI)) {
      continue;
    }

    Stride = Pipe[SSPP_REG_SRC_YSTRIDE0 / sizeof (UINT32)] & 0xFFFF;

    //
    // Plausibility gate. A 1080-wide 32bpp row is about 4700 bytes; anything
    // under 1024 or over 0x4000 cannot be this panel and means the word we
    // read is not a stride (wrong pipe revision, or UBWC metadata instead).
    //
    if ((Stride < 1024) || (Stride > 0x4000)) {
      if (FallbackStride == 0) {
        FallbackStride = Stride;
        FallbackAddr   = Addr;
      }

      continue;
    }

    *AddrOut = Addr;
    return Stride;
  }

  *AddrOut = FallbackAddr;
  return FallbackStride;
}

//
// v50: status band + two 16-bit readouts, then halt. Nothing repaints this, so
// one photograph carries the whole answer.
//
STATIC
VOID
DrawStrideReadout (VOID)
{
  UINT32  ScanAddr = 0;
  UINT32  Stride   = ProbeDpuStride (&ScanAddr);
  UINT64  Base     = HW_PANEL_START;

  // Black canvas so only what this function paints survives.
  FillPanelRange (HW_PANEL_START, HW_PANEL_BYTES, 0x00000000);

  //
  // Status band. Green = the pipe was found inside the splash window and its
  // stride passed the plausibility gate, i.e. the number below is the hardware
  // answer. Yellow = a splash pipe was found but its stride did not look like a
  // byte stride, so the readout is reported anyway for interpretation. Red = no
  // pipe looked alive, so the readout is meaningless as a pitch.
  //
  if (Stride == 0) {
    FillPanelRange (Base, HW_BAND_BYTES, HW_NOTFOUND);
  } else if ((Stride >= 1024) && (Stride <= 0x4000)) {
    FillPanelRange (Base, HW_BAND_BYTES, HW_FOUND);
  } else {
    FillPanelRange (Base, HW_BAND_BYTES, HW_FALLBACK);
  }

  Base += HW_BAND_BYTES + HW_BARS_SKIP;

  // SRC_YSTRIDE0[15:0] — the byte stride, if the pipe speaks bytes.
  DrawValueBars (&Base, Stride);

  // SRC0_ADDR[31:16] — 0xE4D0 confirms BASE+0x0000 scanout origin.
  DrawValueBars (&Base, ScanAddr >> 16);

  __asm__ __volatile__ ("dsb sy" : : : "memory");

  for (;;) {
    __asm__ __volatile__ ("wfi");
  }
}
#endif /* HW_STRIDE_PROBE */

STATIC
VOID
SecMain (VOID)
{

  // v170: start the log staging clean for this boot (RAM survives warm
  // resets). Defined in FrameBufferSerialPortLib.
  RamoopsBootResetStaging ();
  EFI_STATUS                    Status;
  EFI_HOB_HANDOFF_INFO_TABLE   *HobList;
  EFI_MEMORY_REGION_DESCRIPTOR  UefiMemoryRegion = { 0 };
  UINTN                         UefiMemoryBase;
  UINTN                         UefiMemorySize;

  // Initialize the architecture specific bits
  PlatformInitialize ();

#if PITCH_RULER
  DrawPitchRuler ();
#endif

#if HW_STRIDE_PROBE
  //
  // Read the live DPU scanout stride before anything else touches memory: the
  // MMU is still off here, so the display block is reachable at its physical
  // address and no page tables can fault the access.
  //
  DrawStrideReadout ();
#endif

#ifndef MDEPKG_NDEBUG
  SerialPortInitialize ();
  PrintFirmwareVersion ();
  InitializeDebugAgent (DEBUG_AGENT_INIT_POSTMEM_SEC, NULL, NULL);
  SaveAndSetDebugTimerInterrupt (TRUE);

  //
  // Keep this line. PcdFvBaseAddress is only an assumption about where ABL put
  // the payload, and BootShim jumps to whatever it finds rather than to that
  // address. Printing the real run address is what exposed a wrong base that
  // had survived since the first build (see the v60 note in MemoryMapLib).
  //
  DEBUG ((
    EFI_D_WARN,
    "running at 0x%llx\r\n",
    (UINT64)(UINTN)SecMain
    ));
#endif

  //
  // Declare the PI/UEFI memory region. The heap comes from the platform
  // memory map so the port keeps working if that map is regenerated.
  //
  LocateMemoryRegionByName ("DXE Heap", &UefiMemoryRegion);
  LocateMemoryRegionByName ("DXE_Heap", &UefiMemoryRegion);

  UefiMemoryBase = UefiMemoryRegion.Address;
  UefiMemorySize = UefiMemoryRegion.Length;

  if ((UefiMemoryBase == 0) && (UefiMemorySize == 0)) {
    Show (RESULT_FAIL);
    DEBUG ((EFI_D_ERROR, "Failed to locate the DXE heap region!\n"));
    return;
  }

  HobList = HobConstructor (
              (VOID *)UefiMemoryBase,
              UefiMemorySize,
              (VOID *)UefiMemoryBase,
              (VOID *)(UefiMemoryBase + UefiMemorySize)
              );
  PrePeiSetHobList (HobList);

  // Initialize MMU and Memory HOBs (Resource Descriptor HOBs)
  Status = MemoryPeim (UefiMemoryBase, UefiMemorySize);
  if (EFI_ERROR (Status)) {
    Show (RESULT_FAIL);
    DEBUG ((EFI_D_ERROR, "MemoryPeim() failed, status = %r\n", Status));
    return;
  }

  DEBUG ((
    EFI_D_WARN,
    "post-MMU read -> 0x%x\r\n",
    *(volatile UINT32 *)(UINTN)FixedPcdGet64 (PcdFvBaseAddress)
    ));

  //
  // Milestone text. Until the console worked the only way to tell "died inside
  // MemoryPeim" from "died in the decompressor" was the colour of a rectangle;
  // now the screen can simply say which line it reached. Each message goes out
  // before the step it announces, so the last line printed names the step that
  // never came back.
  //
  DEBUG ((EFI_D_WARN, "MMU Ok\r\n"));

  // Create the Stacks HOB
  BuildStackHob (
    FixedPcdGet64 (PcdCPUCoresStackBase),
    FixedPcdGet32 (PcdCPUCorePrimaryStackSize)
    );
  DEBUG ((EFI_D_WARN, "StackHob Ok\r\n"));

  // TODO: Call CpuPei as a library
  BuildCpuHob (ArmGetPhysicalAddressBits (), PcdGet8 (PcdPrePiCpuIoSize));

  // Set the Boot Mode
  SetBootMode (BOOT_WITH_DEFAULT_SETTINGS);
  DEBUG ((EFI_D_WARN, "PlatformPeim in\r\n"));

  // Initialize Platform HOBs (CpuHob and FvHob)
  Status = PlatformPeim ();
  if (EFI_ERROR (Status)) {
    Show (RESULT_FAIL);
    DEBUG ((EFI_D_ERROR, "PlatformPeim() failed, status = %r\n", Status));
    return;
  }

  // SEC phase needs to run library constructors by hand.
  ProcessLibraryConstructorList ();
  DEBUG ((EFI_D_WARN, "Constructors Ok\r\n"));

  //
  // v71 — prove the reclaimed Kernel window before handing it to the allocator.
  //
  // v25 learned that writing one word somewhere proves nothing about the rest
  // of the range, and v42/v43 learned that XBL's map can declare RAM that takes
  // writes but does not read back. So walk every 4KB page of the window we just
  // switched from Reserv to Conv and verify a write/read round trip. This costs
  // ~7300 stores and runs with the MMU on, so the whole window is identity
  // mapped and cacheable; a page that is TZ/HYP-guarded shows up as a read-back
  // mismatch with its address printed, instead of as a mysterious allocation
  // failure 40MB later.
  //
  {
    EFI_MEMORY_REGION_DESCRIPTOR  KernelRegion = { 0 };
    UINT64                        Probe;
    UINT64                        ProbeEnd;
    UINT32                        Errors = 0;

    LocateMemoryRegionByName ("Kernel", &KernelRegion);
    Probe    = KernelRegion.Address;
    ProbeEnd = KernelRegion.Address + KernelRegion.Length;

    if (Probe != 0 && ProbeEnd > Probe) {
      DEBUG ((EFI_D_WARN, "Kernel window probe 0x%llx..0x%llx\r\n", Probe, ProbeEnd));

      for ( ; Probe < ProbeEnd; Probe += EFI_PAGE_SIZE) {
        volatile UINT32  *P   = (volatile UINT32 *)(UINTN)Probe;
        UINT32           Val = 0xA5A5C0DEu ^ (UINT32)(Probe >> 12);

        *P = Val;
        __asm__ __volatile__ ("dsb sy" : : : "memory");
        if (*P != Val) {
          DEBUG ((EFI_D_ERROR, "Kernel window BAD at 0x%llx (wrote 0x%x read 0x%x)\r\n", Probe, Val, *P));
          Errors++;
          if (Errors >= 8) {
            break;
          }
        }
      }

      if (Errors != 0) {
        DEBUG ((EFI_D_ERROR, "Kernel window failed %d page(s) -- do NOT use it\r\n", Errors));
      } else {
        DEBUG ((EFI_D_WARN, "Kernel window clean, %d MB reclaimed\r\n", (UINT32)((ProbeEnd - KernelRegion.Address) / 0x100000)));
      }
    } else {
      DEBUG ((EFI_D_WARN, "No Kernel region to probe\r\n"));
    }
  }

  // [已移除 Heap Walk 写内存循环，防止覆写多页 HOB 与 FreeMemoryTop 分配区]
  g_WalkStep = WALK_DONE_STEP;
  Show (WalkHue (g_WalkStep));    /* 深灰: 进入 FV 查找阶段 */

  // Decompress firmware volumes and load the DXE Core
  {
    EFI_PEI_FV_HANDLE    VolumeHandle;
    EFI_PEI_FILE_HANDLE  FvFile;

    DEBUG ((EFI_D_WARN, "FV search...\r\n"));

    //
    // The search that follows walks the HOB list looking for EFI_HOB_TYPE_FV
    // and dereferences each hit's FirmwareVolume->BaseAddress. If the list is
    // truncated or the FV HOB carries a wild base, the walk faults instead of
    // returning EFI_NOT_FOUND, and there is no way to tell which from a colour.
    // So print the list head and the first FV HOB before handing over.
    //
    {
      EFI_PEI_HOB_POINTERS  Hob;

      Hob.Raw = GetHobList ();
      DEBUG ((
        EFI_D_WARN,
        "HobList=0x%llx\r\n",
        (UINT64)(UINTN)Hob.Raw
        ));

      if (Hob.Raw != NULL) {
        Hob.Raw = GetNextHob (EFI_HOB_TYPE_FV, Hob.Raw);
        if (Hob.Raw != NULL) {
          EFI_FIRMWARE_VOLUME_HEADER  *FvHdr;
          EFI_FFS_FILE_HEADER         *Ffs;

          DEBUG ((
            EFI_D_WARN,
            "FvHob base=0x%llx len=0x%llx\r\n",
            Hob.FirmwareVolume->BaseAddress,
            (UINT64)Hob.FirmwareVolume->Length
            ));

          //
          // The image on disk parses cleanly, so if the runtime walk fails the
          // bytes in RAM differ from the bytes in the container. Print what the
          // CPU actually sees: signature, declared length, header length, the
          // first file's type and state, and the occupied size the walk would
          // advance by. A zero size is the one value that cannot make progress.
          //
          FvHdr = (EFI_FIRMWARE_VOLUME_HEADER *)(UINTN)Hob.FirmwareVolume->BaseAddress;
          DEBUG ((
            EFI_D_WARN,
            "sig=0x%x len=0x%llx hdrlen=0x%x\r\n",
            FvHdr->Signature,
            FvHdr->FvLength,
            FvHdr->HeaderLength
            ));

          Ffs = (EFI_FFS_FILE_HEADER *)((UINT8 *)FvHdr + FvHdr->HeaderLength);
          DEBUG ((
            EFI_D_WARN,
            "f0 type=0x%x attr=0x%x state=0x%x size=0x%x\r\n",
            Ffs->Type,
            Ffs->Attributes,
            Ffs->State,
            FFS_FILE_SIZE (Ffs)
            ));
        } else {
          DEBUG ((EFI_D_WARN, "No FV HOB at all\r\n"));
        }
      }
    }

    Status = FfsAnyFvFindFirstFile (EFI_FV_FILETYPE_FIRMWARE_VOLUME_IMAGE, &VolumeHandle, &FvFile);
    if (EFI_ERROR (Status)) {
      Show (RESULT_FAIL);
      DEBUG ((EFI_D_ERROR, "No firmware volume image file found, status = %r\n", Status));
      return;
    }

    DEBUG ((EFI_D_WARN, "FV found, decompressing\r\n"));

    //
    // v43 milestone: the FV image file was found and the HOB list still
    // walks. Magenta means everything from here to green happens inside
    // FfsProcessFvFile — the section scan and the LZMA decode — so a hang
    // on magenta pins the freeze to that code, never to the heap walk.
    //
    Show (RESULT_FVFOUND);

    Status = FfsProcessFvFile (FvFile, VolumeHandle);
    if (EFI_ERROR (Status)) {
      Show (RESULT_FAIL);
      DEBUG ((EFI_D_ERROR, "Failed to process the firmware volume file, status = %r\n", Status));
      return;
    }

    DEBUG ((EFI_D_WARN, "Decompress Ok\r\n"));
  }

  Show (RESULT_OK);   // reached: everything up to decompression worked

  DEBUG ((EFI_D_WARN, "Loading DXE Core\r\n"));

  // SP 已在 BootShim.S 中指向 0xA2040000，与 BuildStackHob 完全一致，无需二次 SwitchStack
  Status = LoadDxeCoreFromFv (NULL, 0);
  DEBUG ((EFI_D_ERROR, "Failed to load DXE Core from any FV, status = %r\n", Status));
}

VOID
SecEntry (VOID)
{
  //
  // Install the exception vectors first: until they exist a fault lands on
  // the bootloader's vectors, whose handler reboots the phone and takes every
  // diagnostic with it. SEC's own handler ends in CpuDeadLoop, so a fault
  // freezes the screen instead.
  //
  ArmWriteVBar ((UINTN)SecVectorTable);

  ArmDisableDataCache ();
  ArmInvalidateInstructionCache ();
  ArmEnableInstructionCache ();

  //
  // The two InvalidateDataCacheRange() calls from the upstream flow are
  // deliberately skipped: the data cache is already off, so every access
  // reaches memory and stale lines cannot be read back. They walk a range
  // issuing `dc ivac` per line at raw physical addresses with the MMU still
  // off, and any line outside the memory the bootloader left usable aborts
  // the boot. Dropping them is what first let SEC reach SecMain.
  //

  SecMain ();
}
