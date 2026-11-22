#include <Uefi.h>
#include <Library/BaseMemoryLib.h>
#include <Library/BaseLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/MemoryMapHelperLib.h>
#include <Library/SerialPortLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/BlockIo.h>
#include <Protocol/PartitionInfo.h>

#include "FrameBuffer.h"
#include "Font.h"

//
// v84: dirty-row tracking, defined below; AdvanceNewLine scrolls the window and
// must mark every row, so it needs the prototype up here.
//
STATIC
VOID
MarkDirtyRows (
  IN UINTN LowRow,
  IN UINTN HighRow
  );

inline
STATIC
UINT8*
DrawPixel (
  IN UINT8  *Pixels,
  IN UINT32  PixelColor,
  IN UINT32  FontScale)
{
  // Repeat Action
  for (UINT8 i = 0; i < FontScale; i++) {
    // Save Pixel Color
    UINT32 Color = PixelColor;

    // Go theu each Byte
    for (UINT8 j = 0; j < FB_BPP; j++) {
      // Update Pixel Color
      *Pixels++ = (UINT8)Color;

      // Shift Pixel Color
      Color >>= 8;
    }
  }

  return Pixels;
}

inline
STATIC
UINT8*
DrawRow (
  IN UINT8  *Pixels,
  IN UINT32  RowData,
  IN UINT32  FontScale,
  IN UINTN   Stride)
{
  // Repeat Action
  for (UINT8 i = 0; i < FontScale; i++) {
    // Save Row Data
    UINT32 Data = RowData;

    // Go thru each Pixel
    for (UINT8 j = 0; j < FONT_WIDTH; j++) {
      // Set Pixel Color
      UINT32 PixelColor = (Data & 1) ? 0xFFFFFFFF : 0x00000000;
      
      // Draw Pixel Color
      Pixels = DrawPixel (Pixels, PixelColor, FontScale);

      // Shift Row
      Data >>= 1;
    }

    // Append Stride
    Pixels += Stride;
  }
  
  return Pixels;
}

VOID
DrawGlyph (
  IN UINT8  *Pixels,
  IN UINT64  Glyph,
  IN UINT32  FontScale)
{
  // Calculate Stride
  UINTN Stride = (FB_WIDTH - (FONT_WIDTH * FontScale)) * FB_BPP;

  // Split Glyph
  UINT32 TopGlyph    = (UINT32)(Glyph >> 32);
  UINT32 BottomGlyph = (UINT32)Glyph;

  // Set Inital Row Data
  UINT32 RowData = TopGlyph;

  // Go thru each Row
  for (UINT8 Row = 0; Row < 12; Row++) {
    // Switch Row Data
    if (Row == 6) {
      RowData = BottomGlyph;
    }

    // Draw Row
    Pixels = DrawRow (Pixels, RowData, FontScale, Stride);

    // Shift to next Row
    RowData >>= FONT_WIDTH;
  }
}

VOID
AdvanceNewLine (
  IN EFI_PHYSICAL_ADDRESS       FbBase,
  IN UINT64                     FbLength,
  IN EFI_FRAME_BUFFER_POSITION *CurrentPosition,
  IN EFI_FRAME_BUFFER_POSITION  MaxPosition,
  IN UINT8                      FontScale)
{
  // Wait
  MicroSecondDelay (FB_DELAY_US);

  // Update Position
  CurrentPosition->XPos  = 0;
  CurrentPosition->YPos += 1;

  // Verify Y Position
  if (CurrentPosition->YPos >= MaxPosition.YPos) {
    //
    // v85: scroll in batches, not one line at a time.
    //
    // History, because this is the third attempt at the same problem:
    //
    //   upstream  : on full screen, ZeroMem the whole panel (10.4MB) once and
    //               put the cursor back at row 0. One 10.4MB clear per 47
    //               lines, i.e. ~0.22MB of work per line.
    //   v64/v65   : scroll exactly one line (CopyMem 9.3MB + clear one line)
    //               on EVERY newline past the bottom. That is 9.3MB per line,
    //               ~40x the upstream amortised cost, and it is why the log
    //               starts fast and then crawls: the first 47 lines never
    //               scroll, everything after that pays a full-window memmove.
    //   v85 (this): keep the scrolling behaviour -- the panel keeps its history
    //               instead of being wiped, which matters when reading a boot
    //               log -- but do it SCROLL_ROWS lines at a time. The cost per
    //               line drops by that factor while the visible behaviour is
    //               just a coarser jump.
    //
    // The text window starts at FB_TOP_OFFSET_PX, not at FbBase: the top of the
    // panel is the camera cutout and is intentionally left alone. Scrolling
    // from FbBase would drag that region up and shear every following line,
    // which is what the first attempt at this did.
    //
    //
    // v97: scroll a quarter screen instead of 5 rows.
    //
    // The cost of a scroll is one CopyMem of the whole text window (9.3MB on
    // this panel) no matter how many rows are shifted, so the amortised price
    // per line is WindowBytes/ShiftLines. At 5 rows that is ~1.9MB of memmove
    // per line, which is what makes a long boot log feel slow. A quarter of the
    // window cuts that by ~2.5x while still keeping a usable amount of history
    // on screen between jumps.
    //
    UINTN Rows        = (UINTN)MaxPosition.YPos;
    UINTN ScrollRows  = Rows / 4;

    if (ScrollRows < 5) {
      ScrollRows = 5;
    }

    UINTN LinePixels  = (UINTN)(FONT_HEIGHT - 4) * FontScale;
    UINTN LineBytes   = LinePixels * FB_WIDTH * FB_BPP;
    UINTN WindowBase  = (UINTN)FB_TOP_OFFSET_PX * FB_WIDTH * FB_BPP;
    UINTN WindowBytes = Rows * LineBytes;
    UINTN ShiftLines  = (Rows > ScrollRows) ? ScrollRows : 1;
    UINTN ShiftBytes  = ShiftLines * LineBytes;

    if ((LineBytes != 0) && (WindowBase + WindowBytes <= FbLength)) {
      UINT8 *Top    = (UINT8 *)(UINTN)FbBase + WindowBase;
      UINT8 *Bottom = Top + WindowBytes - ShiftBytes;

      CopyMem (Top, Top + ShiftBytes, WindowBytes - ShiftBytes);
      ZeroMem (Bottom, ShiftBytes);

      //
      // The scroll moved every row in the window: mark them all dirty, since
      // what is on the panel no longer matches what was drawn line by line.
      //
      MarkDirtyRows (0, Rows);
    }

    //
    // Continue at the top of the freed block, so the rows just blanked at the
    // bottom are refilled in order.
    //
    CurrentPosition->XPos = 0;
    CurrentPosition->YPos = (UINT32)(Rows - ShiftLines);
  }
}

UINT8
GetFontScale ()
{
  // Get Smaller Display Dimension
  UINT32 ShorterDimension = (FB_WIDTH < FB_HEIGHT) ? FB_WIDTH : FB_HEIGHT;

  // Return Calculated Font Scale
  UINT8 Scale = (ShorterDimension < 426) ? 1 : (UINT8)(ShorterDimension / 426);

  return Scale * FB_FONT_SCALE_MULT;
}

VOID
GetFbPositions (
  IN  EFI_PHYSICAL_ADDRESS        FbBase,
  IN  UINT64                      FbLength,
  IN  UINT8                       FontScale,
  OUT EFI_FRAME_BUFFER_POSITION **CurrentPosition,
  OUT EFI_FRAME_BUFFER_POSITION  *MaxPosition)
{
  EFI_FRAME_BUFFER_POSITION LocalMaxPosition;

  // Get Current Position
  *CurrentPosition = (EFI_FRAME_BUFFER_POSITION *)(FbBase + FbLength - sizeof (EFI_FRAME_BUFFER_POSITION));

  // Calculate Max Positions
  LocalMaxPosition.XPos = FB_WIDTH  / ((FONT_WIDTH  + 1) * FontScale);
  LocalMaxPosition.YPos = (FB_HEIGHT - FB_TOP_OFFSET_PX) / ((FONT_HEIGHT - 4) * FontScale);

  // Pass Max Position
  *MaxPosition = LocalMaxPosition;
}

STATIC
VOID
MarkDirtyRows (
  IN UINTN LowRow,
  IN UINTN HighRow
  );

VOID
WriteFrameBuffer (
  IN EFI_PHYSICAL_ADDRESS FbBase,
  IN UINT64               FbLength,
  IN UINT8                Character)
{
  EFI_FRAME_BUFFER_POSITION *CurrentPosition;
  EFI_FRAME_BUFFER_POSITION  MaxPosition;
  UINT8                     *Pixels;

  // Set Glyph Font
  STATIC CONST UINT64 GlyphFont[] = GLYPH_FONT;

  // Set Glyph Font Scale
  UINT8 GlyphFontScale = GetFontScale ();

  // Get Frame Buffer Positions
  GetFbPositions (FbBase, FbLength, GlyphFontScale, &CurrentPosition, &MaxPosition);

  // Skip Invalid ACSII Characters
  if (Character >= 127) {
    return;
  }

  // Handle Control Characters
  if (Character < 32) {
    if (Character == '\n') {
      AdvanceNewLine (FbBase, FbLength, CurrentPosition, MaxPosition, GlyphFontScale);
    } else if (Character == '\r') {
      CurrentPosition->XPos = 0;
    }

    return;
  }

  // Skip leading Spaces
  if (CurrentPosition->XPos == 0 && Character == ' ') {
    return;
  }

  // Translate ACSII Character
  UINT64 Glyph = GlyphFont[Character - 32];

  // Calculate Glyph Dimension
  UINTN GlyphWidth  = (FONT_WIDTH  + 1) * GlyphFontScale;
  UINTN GlyphHeight = (FONT_HEIGHT - 4) * GlyphFontScale;

  // Set Glyph Pixels
  Pixels  = (VOID *)FbBase;
  Pixels += (UINTN)FB_TOP_OFFSET_PX * (FB_WIDTH * FB_BPP);
  Pixels += (UINTN)CurrentPosition->YPos * GlyphHeight * (FB_WIDTH * FB_BPP);
  Pixels += (UINTN)CurrentPosition->XPos * GlyphWidth  * FB_BPP;

  // Draw Glyph
  DrawGlyph (Pixels, Glyph, GlyphFontScale);

  //
  // v84: this glyph occupies one character row. Rows below are untouched, so
  // only this row has to be written back.
  //
  MarkDirtyRows (CurrentPosition->YPos, (UINTN)CurrentPosition->YPos + 1);

  // Increase X Position
  CurrentPosition->XPos++;

  // Check Max X Position
  if (CurrentPosition->XPos >= MaxPosition.XPos) {
    AdvanceNewLine (FbBase, FbLength, CurrentPosition, MaxPosition, GlyphFontScale);
  }
}

EFI_STATUS
GetFrameBufferMemory (
  OUT EFI_PHYSICAL_ADDRESS *Base,
  OUT UINT64               *Length)
{
  EFI_MEMORY_REGION_DESCRIPTOR FbRegion;

  // Locate "Display Reserved" Memory Region
  LocateMemoryRegionByName ("Display Reserved", &FbRegion);
  LocateMemoryRegionByName ("Display_Reserved", &FbRegion);
  if (!FbRegion.Address && !FbRegion.Length) {
    return EFI_NOT_FOUND;
  }

  // Pass Frame Buffer Memory
  *Base   = FbRegion.Address;
  *Length = FbRegion.Length;

  return EFI_SUCCESS;
}

//
// v84 — track the rows actually drawn so the cache maintenance covers the
// text window instead of the whole carveout.
//
// "Display Reserved" is 36MB (0x2400000) but the panel is 1080*2400*4 = 9.9MB,
// so every SerialPortWrite() used to write back and invalidate 3.6x more than
// it had touched. SerialPortWrite() is called once per DEBUG() line, so the
// whole boot paid that 36MB sweep per printed line -- the reason the log
// crawled and why the 5-minute BDS watchdog eventually fired mid-log.
//
// The range is kept in glyph rows, not bytes, because a glyph spans several
// scanlines. DirtyHighRow is exclusive.
//
STATIC BOOLEAN mDirtyValid    = FALSE;
STATIC UINTN   mDirtyLowRow   = 0;
STATIC UINTN   mDirtyHighRow  = 0;

STATIC
VOID
MarkDirtyRows (
  IN UINTN LowRow,
  IN UINTN HighRow
  )
{
  if (!mDirtyValid) {
    mDirtyLowRow  = LowRow;
    mDirtyHighRow = HighRow;
    mDirtyValid   = TRUE;
    return;
  }

  if (LowRow < mDirtyLowRow) {
    mDirtyLowRow = LowRow;
  }

  if (HighRow > mDirtyHighRow) {
    mDirtyHighRow = HighRow;
  }
}

//
// Flush only what was drawn since the last call. Scrolling CopyMems the whole
// window, so AdvanceNewLine marks every row; ordinary characters mark just
// their own row.
//
STATIC
VOID
FlushDirtyRows (
  IN EFI_PHYSICAL_ADDRESS FbBase,
  IN UINT64               FbLength
  )
{
  UINT8 GlyphFontScale;
  UINTN GlyphHeight;
  UINTN RowBytes;
  UINTN StartRow;
  UINTN EndRow;
  UINTN Start;
  UINTN Bytes;

  if (!mDirtyValid) {
    return;
  }

  GlyphFontScale = GetFontScale ();
  GlyphHeight    = (UINTN)(FONT_HEIGHT - 4) * GlyphFontScale;
  RowBytes       = (UINTN)FB_WIDTH * FB_BPP;

  StartRow = mDirtyLowRow;
  EndRow   = mDirtyHighRow;

  // First addressable row in the text window sits below the camera cutout.
  Start = ((UINTN)FB_TOP_OFFSET_PX + StartRow * GlyphHeight) * RowBytes;
  Bytes = (EndRow - StartRow) * GlyphHeight * RowBytes;

  if ((Start >= FbLength) || (Bytes == 0)) {
    mDirtyValid = FALSE;
    return;
  }

  if (Start + Bytes > FbLength) {
    Bytes = (UINTN)FbLength - Start;
  }

  WriteBackInvalidateDataCacheRange ((VOID *)(UINTN)(FbBase + Start), Bytes);

  mDirtyValid = FALSE;
}

//
// rm x2202 v107: the panel has two possible writers; this decides which.
//
// This library paints DEBUG() output straight into the framebuffer with its
// own glyph renderer. GraphicsConsoleDxe paints ConOut through GOP with the
// firmware font. Both draw on the same panel, so whenever both are active the
// log comes out in two sizes -- which is why v97 removed GraphicsConsoleDxe.
//
// That was the wrong trade. Removing it left gST->ConOut backed only by
// SimpleTextInOutSerial, and that "console" cannot position a cursor at all:
// its SetCursorPosition only assigns Mode->CursorColumn/Row, and ClearScreen
// just zeroes them. It is a sequential character stream, not a 2D surface.
// BootManagerMenuApp asks for a box at (col,row) and gets text appended to a
// log line, so the menu never appears -- it blocks in WaitForEvent after
// having drawn nothing legible.
//
// So both drivers stay, but they are serialised: this flag starts "active",
// and PlatformBootManagerAfterConsole clears it once ConOut is live.
//
// v106 tried to hold that flag in a dynamic PCD and the phone died on the
// Realme logo without printing a single line. Reason: this file links into
// SEC and PEI too, where PcdLib is BasePcdLibNull, whose LibPcdGetBool() is
//
//     BOOLEAN LibPcdGetBool (IN UINTN TokenNumber) { ASSERT (FALSE); return 0; }
//
// so the FIRST DEBUG() of the boot asserted and the watchdog reset the phone.
// A handshake meant for DXE must not be built on a library that is a
// deliberate trap outside DXE.
//
// The replacement is a word in DRAM that both sides reach with no library at
// all: the tail of "Display Reserved" (0xE4D00000 + 0x02400000), the same
// carveout GetFrameBufferMemory() already uses and the same place
// BootManagerLib keeps its boot counter. It is mapped from the first
// instruction, needs no allocator/protocol/PCD, and reads as zero on a fresh
// boot which is exactly the wanted initial state.
//
// Layout, kept clear of BootManagerLib's boot counter at -64/-60:
//
//   0xE50FFFC0  BOOTCNT magic   "RMX2"  (BootManagerLib)
//   0xE50FFFC4  BOOTCNT value           (BootManagerLib)
//   0xE50FFFD0  handover magic  "FBHO"  (this file)
//   0xE50FFFD4  handover state          (this file)  0 = framebuffer active
//
#define FB_HANDOVER_END    (0xE4D00000ULL + 0x02400000ULL)
#define FB_HANDOVER_MAGIC  0x4F484246U   /* "FBHO" */

//
// v170 - crash-surviving log mirror, layered on the restored v107 source
// without touching any v107 behaviour.
//
// Every DEBUG byte is appended to a header+text block at the FIXED physical
// address of the MemoryMapLib "Log Buffer" region (0xA20D0000). Every module
// links this library statically, so per-module statics would not be shared --
// a fixed address is. The v6 probes proved the whole 0xA2000000..0xA21FFFFF
// block writable even before our own MMU comes up, so appending is safe in
// SEC/PEI/DXE alike.
//
// After the first explicit flush (BdsEntry / AfterConsole, i.e. post-DXE-GCD
// contexts), SerialPortWrite also mirrors bytes straight into the ramoops
// pmsg zone, 0xE9A80000 (+0x200000 of the oplus ramoops@0xE9700000
// reservation). NOT the console zone: the OPPO kernel re-orders the zones
// relative to the DT (dmesg dprzs at base, console at 0xE9840000, pmsg at
// 0xE9A80000) and, verified empirically 2026-11-22, ZAPS the console record
// at probe while the pmsg record survives. Format = fs/pstore/ram_core.c
// struct persistent_ram_buffer: u32 sig, u32 start, u32 size, data[]. After
// the next warm reset the rooted kernel exposes the record as
// /sys/fs/pstore/pmsg-ramoops-0, so a boot loop's last words survive.
//
// Staging dirty lines are cache-cleaned per append once the MMU is up (a warm
// reset drops dirty cache content); the pmsg copy itself is Device memory
// (UNCACHED_UNBUFFERED via the TZ High Reserve entry) and reaches DRAM
// immediately.
//
#define RAMOOPS_STAGE_BASE    0x00A20D0000ULL
#define RAMOOPS_STAGE_SIZE    0x00008000
#define RAMOOPS_STAGE_TEXT    0x18
#define RAMOOPS_PMSG_BASE     0x00E9A80000ULL
#define RAMOOPS_PMSG_SIZE     0x00200000
#define RAMOOPS_BUF_HDR       0x0C
#define RAMOOPS_SIG           0x43445353
#define RAMOOPS_MAGIC         SIGNATURE_32 ('R', 'M', 'X', '1')

typedef struct {
  UINT32 Magic;
  UINT32 Flushed;
  UINT32 Used;
  UINT32 Reserved;
  //
  // v180 — boot services pointer for the logdump writer, stored at a FIXED
  // address so every module's serial-lib instance (DxeCore, ArmCpuDxe's
  // exception handler, ...) shares one value. DxeCore installs it right
  // before dispatch (see DxeMain.c); SEC/PEI leave it zero. Text starts
  // after this field.
  //
  UINT64 BsPtr;
} RAMOOPS_STAGE_HDR;

STATIC
BOOLEAN
RamoopsMmuEnabled (
  VOID
  )
{
  UINT64  Sctlr;
  UINT64  CurrentEl;

  __asm__ __volatile__ ("mrs %0, CurrentEL" : "=r" (CurrentEl));
  if ((CurrentEl >> 2) == 2) {
    __asm__ __volatile__ ("mrs %0, sctlr_el2" : "=r" (Sctlr));
  } else {
    __asm__ __volatile__ ("mrs %0, sctlr_el1" : "=r" (Sctlr));
  }

  return (Sctlr & 1) != 0;
}

VOID
EFIAPI
RamoopsBootResetStaging (
  VOID
  )
{
  volatile RAMOOPS_STAGE_HDR  *Hdr;

  Hdr = (volatile RAMOOPS_STAGE_HDR *)RAMOOPS_STAGE_BASE;
  Hdr->Magic    = 0;
  Hdr->Flushed  = 0;
  Hdr->Used     = 0;
  Hdr->BsPtr    = 0;
}

STATIC
VOID
RamoopsStageAppend (
  IN CONST UINT8 *Buffer,
  IN UINTN        NumberOfBytes)
{
  volatile RAMOOPS_STAGE_HDR  *Hdr;
  UINT8                       *Text;
  UINTN                        Cap;
  UINTN                        CleanFrom;
  UINTN                        CleanLen;

  Hdr  = (volatile RAMOOPS_STAGE_HDR *)RAMOOPS_STAGE_BASE;
  Text = (UINT8 *)RAMOOPS_STAGE_BASE + RAMOOPS_STAGE_TEXT;
  Cap  = RAMOOPS_STAGE_SIZE - RAMOOPS_STAGE_TEXT;

  if (Hdr->Magic != RAMOOPS_MAGIC) {
    Hdr->Magic    = RAMOOPS_MAGIC;
    Hdr->Flushed  = 0;
    Hdr->Used     = 0;
    Hdr->Reserved = 0;
  }

  if (NumberOfBytes > Cap) {
    Buffer       += NumberOfBytes - Cap;
    NumberOfBytes = Cap;
  }

  CleanFrom = 0;
  CleanLen  = 0;

  if (Hdr->Used + NumberOfBytes > Cap) {
    UINTN Keep = Hdr->Used / 2;

    CopyMem (Text, Text + (Hdr->Used - Keep), Keep);
    Hdr->Used  = Keep;
    CleanFrom  = RAMOOPS_STAGE_BASE;
    CleanLen   = Keep + RAMOOPS_STAGE_TEXT;
  }

  CopyMem (Text + Hdr->Used, (VOID *)(UINTN)Buffer, NumberOfBytes);
  Hdr->Used += NumberOfBytes;

  if (RamoopsMmuEnabled ()) {
    if (CleanLen != 0) {
      WriteBackDataCacheRange ((VOID *)(UINTN)CleanFrom, CleanLen);
    }

    WriteBackDataCacheRange ((VOID *)RAMOOPS_STAGE_BASE, RAMOOPS_STAGE_TEXT);
    WriteBackDataCacheRange (
      (VOID *)(UINTN)(RAMOOPS_STAGE_BASE + RAMOOPS_STAGE_TEXT + Hdr->Used - NumberOfBytes),
      NumberOfBytes);
  }
}

VOID
EFIAPI
RamoopsFlushConsoleLog (
  VOID
  )
{
  volatile RAMOOPS_STAGE_HDR  *Hdr;
  volatile UINT32             *Buf;
  UINT8                       *Text;
  UINTN                        Used;

  Hdr  = (volatile RAMOOPS_STAGE_HDR *)RAMOOPS_STAGE_BASE;
  Text = (UINT8 *)RAMOOPS_STAGE_BASE + RAMOOPS_STAGE_TEXT;
  Buf  = (volatile UINT32 *)RAMOOPS_PMSG_BASE;

  if (Hdr->Magic != RAMOOPS_MAGIC) {
    return;
  }

  Used = (Hdr->Used < (RAMOOPS_PMSG_SIZE - RAMOOPS_BUF_HDR)) ?
         Hdr->Used : (RAMOOPS_PMSG_SIZE - RAMOOPS_BUF_HDR);

  Buf[0] = RAMOOPS_SIG;
  Buf[1] = 0;
  Buf[2] = (UINT32)Used;

  CopyMem ((VOID *)(UINTN)(RAMOOPS_PMSG_BASE + RAMOOPS_BUF_HDR), Text, Used);
  Hdr->Flushed = 1;
}

//
// v180 — DXE crash forensics through the logdump partition (eMMC).
//
// The pmsg channel died in practice: the OPPO ramoops probe resets every
// zone (verified 2026-11-22 — a marker written through Android's own
// /dev/pmsg0 did not survive a warm reboot to fastboot and back). An eMMC
// partition write survives ANY reset including a cold one, and rooted
// Android reads it with a plain dd — no pstore semantics involved.
//
// DxeCore hands us its boot services table via RamoopsEnableLogdumpFlush
// right before dispatch (see DxeMain.c); the pointer lives in the staging
// header at a fixed address so every instance — including the ArmCpuDxe
// exception handler — can drive the writer. Layout written to logdump LBA 0:
//   [8s "RMX2LOG\0"][24s staging header][staging text]
// (BootManager.c keeps its own BDS-time writer with the same layout.)
//
#define RAMOOPS_LOGDUMP_PERIOD  0x1000

STATIC BOOLEAN  mInLogdump = FALSE;
STATIC UINTN    mLogdumpMark = 0;

VOID
EFIAPI
RamoopsEnableLogdumpFlush (
  IN CONST VOID  *BootServices
  )
{
  volatile RAMOOPS_STAGE_HDR  *Hdr;

  Hdr = (volatile RAMOOPS_STAGE_HDR *)RAMOOPS_STAGE_BASE;
  if (Hdr->Magic != RAMOOPS_MAGIC) {
    return;
  }

  Hdr->BsPtr = (UINT64)(UINTN)BootServices;
  if (RamoopsMmuEnabled ()) {
    WriteBackDataCacheRange ((VOID *)(UINTN)RAMOOPS_STAGE_BASE, RAMOOPS_STAGE_TEXT);
  }
}

STATIC
VOID
RamoopsWriteStageToLogdump (
  VOID
  )
{
  EFI_STATUS                  Status;
  EFI_BLOCK_IO_PROTOCOL       *BlockIo;
  EFI_HANDLE                  *Handles;
  UINTN                       Count;
  UINTN                       Index;
  volatile RAMOOPS_STAGE_HDR  *Hdr;
  volatile UINT32             *StageHdr;
  UINTN                       Used;
  UINTN                       WriteSize;
  UINTN                       BlockSize;
  STATIC CHAR8                Out[0x8100];
  STATIC EFI_GUID             BlockIoGuid  =
    { 0x964E5B21, 0x6459, 0x11D2, { 0x8E, 0x39, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B } };
  STATIC EFI_GUID             PartInfoGuid =
    { 0x8CF2F62C, 0xBC9B, 0x4821, { 0x80, 0x8D, 0xEC, 0x9E, 0xC4, 0x21, 0xA1, 0xA0 } };

  if (mInLogdump) {
    return;
  }

  Hdr      = (volatile RAMOOPS_STAGE_HDR *)RAMOOPS_STAGE_BASE;
  StageHdr = (volatile UINT32 *)RAMOOPS_STAGE_BASE;
  if ((Hdr->Magic != RAMOOPS_MAGIC) || (Hdr->BsPtr == 0)) {
    return;
  }

  Used = StageHdr[2];
  if (Used > sizeof (Out) - 0x200) {
    Used = sizeof (Out) - 0x200;
  }

  mInLogdump = TRUE;

  BlockIo = NULL;
  Status  = ((EFI_BOOT_SERVICES *)(UINTN)Hdr->BsPtr)->LocateHandleBuffer (
              ByProtocol, &PartInfoGuid, NULL, &Count, &Handles);
  if (!EFI_ERROR (Status)) {
    for (Index = 0; Index < Count; Index++) {
      EFI_PARTITION_INFO_PROTOCOL  *Info;

      Status = ((EFI_BOOT_SERVICES *)(UINTN)Hdr->BsPtr)->HandleProtocol (
                 Handles[Index], &PartInfoGuid, (VOID **)&Info);
      if (EFI_ERROR (Status) || (Info->Type != PARTITION_TYPE_GPT)) {
        continue;
      }

      if (StrnCmp (Info->Info.Gpt.PartitionName, L"logdump", 36) != 0) {
        continue;
      }

      ((EFI_BOOT_SERVICES *)(UINTN)Hdr->BsPtr)->HandleProtocol (
        Handles[Index], &BlockIoGuid, (VOID **)&BlockIo);
      break;
    }

    ((EFI_BOOT_SERVICES *)(UINTN)Hdr->BsPtr)->FreePool (Handles);
  }

  if (BlockIo == NULL) {
    mInLogdump = FALSE;
    return;
  }

  BlockSize = BlockIo->Media->BlockSize;
  CopyMem (Out, "RMX2LOG", 8);
  CopyMem (Out + 8, (CONST VOID *)(UINTN)StageHdr, RAMOOPS_STAGE_TEXT);
  CopyMem (Out + 8 + RAMOOPS_STAGE_TEXT, (CONST VOID *)(UINTN)(RAMOOPS_STAGE_BASE + RAMOOPS_STAGE_TEXT), Used);

  WriteSize = ALIGN_VALUE (8 + RAMOOPS_STAGE_TEXT + Used, BlockSize);
  if (WriteSize > sizeof (Out)) {
    WriteSize = sizeof (Out);
  }

  // v191 — write at LBA 64 (32 KB in), NOT LBA 0: the HakiOS loader writes
  // ITS log (loader banner + the kernel's panic log) at LBA 0 in its own raw
  // format, and every earlier reboot of ours used to erase it with this very
  // write before we could pull it. The loader's log is the whole point of a
  // crashed XNU run; keep LBA 0 for it and park our log at LBA 64. Forensics
  // reads both: dd sde58 LBA0 (loader/kernel) and +32 KB (this UEFI log).
  Status = BlockIo->WriteBlocks (BlockIo, BlockIo->Media->MediaId, 64, WriteSize, Out);
  if (!EFI_ERROR (Status)) {
    BlockIo->FlushBlocks (BlockIo);
  }

  mInLogdump = FALSE;
}

//
// v180 — exported for the UefiCpuPkg exception handler (see
// CpuExceptionHandlerLib.c): the last chance to publish the staging window
// — pre-crash log plus the exception dump itself — before the deadloop.
//
VOID
EFIAPI
RamoopsFlushLogdump (
  VOID
  )
{
  RamoopsFlushConsoleLog ();
  RamoopsWriteStageToLogdump ();
}

//
// v179 — incremental crash-proof flush. The v170 design only copied staging
// into pmsg at BdsEntry/AfterConsole; the v178 run proved DXE can die long
// before that (ArmCpuDxe exception at 0xA18C9F28), and pmsg then still held
// the previous boot's stale content. Copy the whole staging window into pmsg
// every RAMOOPS_FLUSH_PERIOD bytes of new output — the exception dump itself
// flows through SerialPortWrite, so the register dump and the last DEBUG
// lines land in pmsg too. The copy is a full overwrite of the same record
// (sig/start/size at RAMOOPS_BUF_HDR-0x0C), identical to the BDS-time flush,
// so the pstore read path sees one coherent record either way.
//
// The staging window wraps once RAMOOPS_STAGE_SIZE is exhausted (StageAppend
// keeps the tail and resets Used), which is detected here by Used shrinking.
//
#define RAMOOPS_FLUSH_PERIOD  0x800

STATIC UINTN  mPeriodicFlushMark = 0;

VOID
EFIAPI
RamoopsPeriodicFlush (
  VOID
  )
{
  volatile RAMOOPS_STAGE_HDR  *Hdr;
  UINTN                        Used;

  Hdr = (volatile RAMOOPS_STAGE_HDR *)RAMOOPS_STAGE_BASE;
  if (Hdr->Magic != RAMOOPS_MAGIC) {
    return;
  }

  Used = Hdr->Used;
  if (Used < mPeriodicFlushMark) {
    //
    // Staging wrapped and kept only the tail: restart both periods so the
    // next threshold flush republishes the whole current window.
    //
    mPeriodicFlushMark = 0;
    mLogdumpMark       = 0;
  }

  if (Used < mPeriodicFlushMark + RAMOOPS_FLUSH_PERIOD) {
    return;
  }

  RamoopsFlushConsoleLog ();
  mPeriodicFlushMark = Used;

  //
  // v180 — eMMC copy every 4 KB of new output, so a DXE-phase crash never
  // loses more than the last few lines. BootManager.c's BDS-time writer
  // republishes the same layout once BDS is reached.
  //
  if (Used >= mLogdumpMark + RAMOOPS_LOGDUMP_PERIOD) {
    mLogdumpMark = Used;
    RamoopsWriteStageToLogdump ();
  }
}

//
// v179 note: RamoopsMirrorLive (incremental post-BDS streaming) is gone —
// RamoopsPeriodicFlush full-copies the staging window every 2 KB, which
// covers everything the live mirror did, both before and after BDS.
//

STATIC
BOOLEAN
FrameBufferConsoleActive (
  VOID
  )
{
  volatile UINT32  *Magic;
  volatile UINT32  *State;

  Magic = (volatile UINT32 *)(UINTN)(FB_HANDOVER_END - 0x30);
  State = (volatile UINT32 *)(UINTN)(FB_HANDOVER_END - 0x2C);

  if (*Magic != FB_HANDOVER_MAGIC) {
    return TRUE;
  }

  return (*State == 0);
}

/**
  rm x2202 v107: hand the panel over to GraphicsConsoleDxe.

  Called by the platform boot manager once the console stack is live. Writes
  the state word through to DRAM so the value is coherent for every reader and
  survives a warm reset. Idempotent.
**/
VOID
EFIAPI
FrameBufferSerialPortRelease (
  VOID
  )
{
  volatile UINT32  *Magic;
  volatile UINT32  *State;

  Magic = (volatile UINT32 *)(UINTN)(FB_HANDOVER_END - 0x30);
  State = (volatile UINT32 *)(UINTN)(FB_HANDOVER_END - 0x2C);

  *State = 1;
  *Magic = FB_HANDOVER_MAGIC;

  WriteBackDataCacheRange ((VOID *)Magic, 8);
}

UINTN
EFIAPI
SerialPortWrite (
  IN UINT8 *Buffer,
  IN UINTN  NumberOfBytes)
{
  EFI_STATUS           Status;
  EFI_PHYSICAL_ADDRESS FbBase;
  UINT64               FbLength;

  // v170: survive the crash -- stage everything. v179: flush periodically
  // instead of waiting for BDS, so a DXE-phase crash (before BDS ever runs)
  // still leaves the full log, register dump included, in pmsg.
  RamoopsStageAppend (Buffer, NumberOfBytes);
  RamoopsPeriodicFlush ();

  //
  // v107: after the handover, stay silent. The same text still reaches the
  // panel one layer up through ConOut; painting it here as well is exactly
  // what produced the two-font log.
  //
  if (!FrameBufferConsoleActive ()) {
    return NumberOfBytes;
  }

  // Get Frame Buffer Memory
  Status = GetFrameBufferMemory (&FbBase, &FbLength);
  if (EFI_ERROR (Status)) {
    return 0;
  }

  // Get Interrupts State
  BOOLEAN InterruptState = ArmGetInterruptState ();

  // Disable Interrupts
  if (InterruptState) {
    ArmDisableInterrupts ();
  }

  // Write Debug Message to Frame Buffer
  for (UINTN i = 0; i < NumberOfBytes; i++) {
    WriteFrameBuffer (FbBase, FbLength, *Buffer++);
  }

  // Enable Interrupts
  if (InterruptState) {
    ArmEnableInterrupts ();
  }

  //
  // v84: flush only the rows this call actually drew. The old code swept the
  // whole 36MB carveout on every line.
  //
  FlushDirtyRows (FbBase, FbLength);

  return NumberOfBytes;
}

UINTN
EFIAPI
SerialPortRead (
  OUT UINT8 *Buffer,
  IN  UINTN  NumberOfBytes)
{
  return 0;
}

BOOLEAN
EFIAPI
SerialPortPoll ()
{
  return FALSE;
}

EFI_STATUS
EFIAPI
SerialPortSetControl (IN UINT32 Control)
{
  return EFI_UNSUPPORTED;
}

EFI_STATUS
EFIAPI
SerialPortGetControl (OUT UINT32 *Control)
{
  return EFI_UNSUPPORTED;
}

EFI_STATUS
EFIAPI
SerialPortSetAttributes (
  IN OUT UINT64             *BaudRate,
  IN OUT UINT32             *ReceiveFifoDepth,
  IN OUT UINT32             *Timeout,
  IN OUT EFI_PARITY_TYPE    *Parity,
  IN OUT UINT8              *DataBits,
  IN OUT EFI_STOP_BITS_TYPE *StopBits)
{
  return EFI_UNSUPPORTED;
}

EFI_STATUS
EFIAPI
SerialPortInitialize ()
{
  return EFI_SUCCESS;
}
