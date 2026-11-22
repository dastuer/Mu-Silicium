/**
  Copyright (C) DuoWoA authors. All rights reserved.
  Copyright (C) Microsoft Corporation. All rights reserved.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Library/PcdLib.h>
#include <Library/DebugLib.h>
#include <Library/AcpiTableUpdateLib.h>
#include <Library/DeviceBootManagerLib.h>
#include <Library/PlatformBootManagerLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/SecureBootHandlerLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/MsBootOptionsLib.h>
#include <Library/BootGraphicsLib.h>
#include <Library/BootGraphics.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootManagerLib.h>
#include <Library/DevicePathLib.h>
#include <Library/UefiLib.h>
#include <Library/IoLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DxeServicesLib.h>

#include <Protocol/BlockIo.h>
#include <Protocol/PartitionInfo.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/DiskInfo.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/FirmwareVolume2.h>
#include <Protocol/AcpiSystemDescriptionTable.h>
#include <Guid/FileSystemInfo.h>
#include <Guid/Acpi.h>
#include <IndustryStandard/Acpi.h>

#include <Configuration/BootDevices.h>

#include "BootManager.h"

//
// rm x2202 v107: hand the panel from FrameBufferSerialPortLib to
// GraphicsConsoleDxe.
//
// Declared here rather than in a header because the two sides communicate
// through a DRAM word, not through this symbol: FrameBufferSerialPortLib is
// linked statically into every module that uses it, so calling this writes the
// SAME address from whichever copy is linked in here. That is what makes the
// handshake work across modules without a PCD, a protocol, or a shared object.
//
// (v106 used a dynamic PCD for this and the phone never printed a line: SEC and
// PEI link BasePcdLibNull, whose LibPcdGetBool is ASSERT(FALSE).)
//
VOID
EFIAPI
FrameBufferSerialPortRelease (
  VOID
  );

//
// v170: defined in FrameBufferSerialPortLib. Copies the staged boot log into
// the ramoops pmsg zone so the next warm boot exposes it as
// pmsg-ramoops-0; also arms the live mirror for every later DEBUG line.
// Post-GCD context only (BdsEntry / AfterConsole).
//
VOID
EFIAPI
RamoopsFlushConsoleLog (
  VOID
  );

//
// v170b: the pmsg record is the crash-surviving copy, but reading it needs
// the pstore probe on the next Android boot. The logdump partition write is
// the belt-and-braces channel: rooted Android reads it with a plain dd, no
// pstore semantics involved. Must match the staging layout of
// FrameBufferSerialPortLib.c ("Log Buffer" 0xA20D0000, text at +0x10,
// Used at +0x08).
//
#define RAMOOPS_STAGE_BASE   0x00A20D0000ULL
#define RAMOOPS_STAGE_TEXT   0x18
#define RAMOOPS_LOG_MAGIC    "RMX2LOG"

STATIC
EFI_BLOCK_IO_PROTOCOL *
RamoopsFindLogdump (
  VOID
  )
{
  EFI_STATUS   Status;
  EFI_HANDLE   *Handles;
  UINTN        Count;
  UINTN        Index;

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiPartitionInfoProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status)) {
    return NULL;
  }

  for (Index = 0; Index < Count; Index++) {
    EFI_PARTITION_INFO_PROTOCOL  *Info;
    EFI_BLOCK_IO_PROTOCOL        *BlockIo;

    Status = gBS->HandleProtocol (Handles[Index], &gEfiPartitionInfoProtocolGuid, (VOID **)&Info);
    if (EFI_ERROR (Status) || (Info->Type != PARTITION_TYPE_GPT)) {
      continue;
    }

    if (StrnCmp (Info->Info.Gpt.PartitionName, L"logdump", 36) != 0) {
      continue;
    }

    Status = gBS->HandleProtocol (Handles[Index], &gEfiBlockIoProtocolGuid, (VOID **)&BlockIo);
    if (!EFI_ERROR (Status)) {
      return BlockIo;
    }
  }

  return NULL;
}

//
// Write "[magic][staging header][staging text]" over the first blocks of the
// logdump partition. The magic marks the write as OURS so a stale partition
// (boot died before the first flush) is recognisable.
//
STATIC
VOID
RamoopsWriteStageToLogdump (
  VOID
  )
{
  EFI_STATUS             Status;
  EFI_BLOCK_IO_PROTOCOL  *BlockIo;
  volatile UINT32        *StageHdr;
  UINTN                  Used;
  UINTN                  WriteSize;
  UINTN                  BlockSize;
  STATIC CHAR8           Out[0x8100];

  StageHdr = (volatile UINT32 *)RAMOOPS_STAGE_BASE;
  if (StageHdr[0] != SIGNATURE_32 ('R', 'M', 'X', '1')) {
    return;
  }

  Used = StageHdr[2];
  if (Used > sizeof (Out) - 0x200) {
    Used = sizeof (Out) - 0x200;
  }

  BlockIo = RamoopsFindLogdump ();
  if (BlockIo == NULL) {
    DEBUG ((EFI_D_ERROR, "[v170] logdump partition not found\n"));
    return;
  }

  BlockSize = BlockIo->Media->BlockSize;
  CopyMem (Out, RAMOOPS_LOG_MAGIC, 8);
  CopyMem (Out + 8, (CONST VOID *)(UINTN)StageHdr, 24);  // Magic/Flushed/Used/Reserved/BsPtr (v180)
  CopyMem (Out + 0x20, (VOID *)(UINTN)(RAMOOPS_STAGE_BASE + RAMOOPS_STAGE_TEXT), Used);

  WriteSize = ALIGN_VALUE (0x20 + Used, BlockSize);
  if (WriteSize > sizeof (Out)) {
    WriteSize = sizeof (Out);
  }

  Status = BlockIo->WriteBlocks (BlockIo, BlockIo->Media->MediaId, 0, WriteSize, Out);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "[v170] logdump write failed: %r\n", Status));
  } else {
    BlockIo->FlushBlocks (BlockIo);
    DEBUG ((EFI_D_ERROR, "[v170] logdump written: %d bytes\n", (UINT32)WriteSize));
  }
}

//
// v113: defined further down (near the boot-failure diagnostics), called from
// PlatformBootManagerAfterConsole so the keyboard exists before the menu does.
//
STATIC
VOID
BringUpUsbHost (
  VOID
  );

//
// v115: binds whatever button device appeared after BDS fixed the ConIn
// variable. Defined next to the probe, called from AfterConsole.
//
STATIC
VOID
BindButtonsToConsole (
  VOID
  );

//
// v121: loads and starts ButtonsDxe from the FV after ConIn is correct.
// v122: removed -- CoreStartImage unloads an image whose entry point returns
// an error, so a second start can only destroy the protocols the first one
// installed. Full reasoning is at the disabled call site in AfterConsole.
//

//
// rm x2202 v98: route the diagnostics through DEBUG() instead of Print().
//
// v97 removed GraphicsConsoleDxe to stop the panel being painted by two
// different renderers at two different sizes. That worked -- but it also took
// Print() down with it: Print() writes to gST->ConOut, ConOut still points at
// DisplayDevicePath (the GOP), and with GraphicsConsoleDxe gone nothing backs
// that handle with a text-out. The result was a boot that parked with only the
// DEBUG() lines on screen and every inventory/dump line missing.
//
// The fix is not to bring the GOP console back (that reintroduces the second
// font and colour) but to send these messages down the same pipe DEBUG() uses,
// which already reaches the panel through FrameBufferSerialPortLib. So: every
// Print (L"...") in this file becomes DbgPrintf (L"..."), which expands to a
// DEBUG() at ERROR level. ERROR is inside PcdDebugPrintErrorLevel (0x8007EE0F)
// so the lines show; and because both paths end in SerialPortWrite, the panel
// has exactly one font, one colour and one cursor.
//
#define DbgPrintf(...)  DEBUG ((EFI_D_ERROR, __VA_ARGS__))

//
// v118: ButtonsDxe's FILE_GUID, from Binaries/rmx2202/QcomPkg/Drivers/
// ButtonsDxe/ButtonsDxe.inf. Used only to look the FFS file up by name while
// investigating why the module never dispatches.
//
STATIC CONST EFI_GUID gButtonsDxeFileGuid = {
  0x5BD181DB, 0x0487, 0x4F1A, { 0xAE, 0x73, 0x82, 0x0E, 0x16, 0x56, 0x11, 0xB3 }
};

//
// Global Variables
//
STATIC UINTN XPos = 0;
STATIC UINTN YPos = 0;

//
// BDS Combo Message
//
STATIC CONST CHAR8 *ComboMessage = "[Volume Up] Boot Manager";

//
// ============================================================================
// v148-v168: the ClockDxe bring-up harness.
// ============================================================================
//
// Why this exists
// ---------------
// The UEFI-side USB host stack cannot start without gEfiClockProtocolGuid:
// UsbConfigDxe.InitUsbClocks hard-requires it. The only thing that publishes
// it here is OPPO's prebuilt ClockDxe.efi, and that binary wedges when it is
// dispatched normally. So this file took over starting it, one experiment per
// flash, and needed two things the normal dispatch path does not give it:
//
//   1. a way to see WHERE it stopped, after FrameBufferSerialPortRelease()
//      killed the serial path and DEBUG() stopped reaching the panel;
//   2. a way to self-arm for exactly one boot, so a wedge does not leave the
//      phone in a boot loop that has to be interrupted by hand.
//
// Both are below. Read PanelMark's comment before trusting any observation
// made with it -- the first three attempts at this were measuring nothing.
//

//
// The two names below are the whole handshake with the operator:
//
//   \CLOCKDXE.FLAG   drop this file on the USB disk (or the ESP) and the next
//                    boot arms the harness, consuming the flag.
//   \CLOCKDXE.STATE  "<tag>:1" = armed-but-not-yet-brain-dead-consumed,
//                    "<tag>:2" = already consumed, stays idle from now on.
//
// The tag is bumped every time the harness changes behaviour. A state file
// written by an older tag does not arm this build, so reflashing a new version
// does not require finding a way to delete the old state first.
//
#define CLOCKDXE_FLAG_PATH   L"\\CLOCKDXE.FLAG"
#define CLOCKDXE_STATE_PATH  L"\\CLOCKDXE.STATE"
#define BOOTLOG_PATH         L"\\BOOTLOG.TXT"
#define BOOTLOG_OLD_PATH     L"\\BOOTLOG.OLD"

//
// v168: bumped for the mmio_call_a/mmio_call_b patch set. Bump again whenever
// the harness's behaviour changes, so a stale state file cannot silently arm
// an experiment the operator did not ask for.
//
#define CLOCKDXE_STATE_TAG   "168"

//
// v166: this has to be a real GOP write, not DEBUG().
//
// Two rounds were lost to trusting the wrong channel. brk probes are useless
// after PlatformBootManagerAfterConsole runs, because CpuExceptionHandlerLib
// reports through SerialPortWrite() and FrameBufferSerialPortRelease() has
// already handed the framebuffer to ConOut. So every observation from here on
// goes through AsciiPrintXY, which writes into the framebuffer directly and
// needs nothing from the console stack.
//
// The Y coordinate is anchored to the BOTTOM of the panel. v163 anchored at
// the top and its marks vanished one by one as ConOut scrolled: row 0 is the
// first thing the boot manager overwrites. MassStorage's "USB DISK Mode" line
// (PrintUI: YPos = (ScreenHeight - EFI_GLYPH_HEIGHT) * 48 / 50) is
// bottom-anchored for exactly this reason; this copies it.
//
// HoldMs exists because a mark that appears for one frame is a mark nobody
// photographs. Every call stalls after drawing.
//
STATIC
VOID
PanelMark (
  IN UINTN        Row,
  IN CONST CHAR8  *Text,
  IN UINTN        HoldMs
  )
{
  EFI_STATUS                         Status;
  EFI_GRAPHICS_OUTPUT_PROTOCOL      *Gop;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL      Foreground;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL      Background;
  UINTN                              Y;

  Gop = NULL;

  Status = gBS->LocateProtocol (&gEfiGraphicsOutputProtocolGuid, NULL, (VOID **)&Gop);
  if (!EFI_ERROR (Status) && (Gop != NULL) && (Gop->Mode != NULL) && (Gop->Mode->Info != NULL)) {
    //
    // 22 pixels per row, starting 40 pixels above the bottom edge. Higher Row
    // numbers sit higher on the panel, so the list grows away from the bottom
    // line where MassStorage draws.
    //
    Y = (Gop->Mode->Info->VerticalResolution > 40)
          ? (Gop->Mode->Info->VerticalResolution - 40 - (Row * 22))
          : 0;

    //
    // Both colour arguments are BLT pixels, not text attributes. AsciiPrintXY
    // ignores the console attribute entirely -- passing &gST->ConOut->Mode->
    // Attribute here (as the first draft did) is a type error that happens to
    // compile as a pointer.
    //
    Foreground.Red = 0xFF; Foreground.Green = 0xFF; Foreground.Blue = 0xFF; Foreground.Reserved = 0;
    Background.Red = 0x00; Background.Green = 0x00; Background.Blue = 0x00; Background.Reserved = 0;

    AsciiPrintXY (0, Y, &Foreground, &Background, "%a", Text);
  }

  //
  // Mirror through ConOut as well. When ConOut is alive this is what gets read
  // off a photograph; when it is dead (or still the bare placeholder) the two
  // calls are no-ops and the AsciiPrintXY above is the only thing that ran.
  //
  if ((gST->ConOut != NULL) && (gST->ConOut->OutputString != NULL)) {
    CHAR16  Wide[96];

    UnicodeSPrint (Wide, sizeof (Wide), L"%a", Text);
    gST->ConOut->OutputString (gST->ConOut, Wide);
    gST->ConOut->OutputString (gST->ConOut, L"\r\n");
  }

  if (HoldMs != 0) {
    gBS->Stall (HoldMs * 1000);
  }
}

//
// Returns the root of the volume that carries \USBDISK.FLAG, falling back to
// the ESP. The USB disk is preferred because that is the volume the operator
// can edit from a PC without pulling the phone apart.
//
STATIC
EFI_FILE_PROTOCOL *
OpenPrimaryVolume (
  VOID
  )
{
  EFI_STATUS                       Status;
  EFI_HANDLE                      *Handles;
  UINTN                            Count;
  UINTN                            Index;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *Fs;
  EFI_FILE_PROTOCOL               *Root;
  EFI_FILE_PROTOCOL               *Fallback;

  Handles  = NULL;
  Count    = 0;
  Fallback = NULL;

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid,
                                    NULL, &Count, &Handles);
  if (EFI_ERROR (Status)) {
    return NULL;
  }

  for (Index = 0; Index < Count; Index++) {
    Fs = NULL;
    if (EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiSimpleFileSystemProtocolGuid,
                                        (VOID **)&Fs)) || (Fs == NULL)) {
      continue;
    }

    Root = NULL;
    if (EFI_ERROR (Fs->OpenVolume (Fs, &Root)) || (Root == NULL)) {
      continue;
    }

    if (Fallback == NULL) {
      Fallback = Root;
      continue;
    }

    //
    // A second volume: keep it only if it carries the disk-mode flag, which is
    // what makes it the USB disk rather than the internal ESP.
    //
    {
      EFI_FILE_PROTOCOL *Probe;
      Probe = NULL;
      if (!EFI_ERROR (Root->Open (Root, &Probe, L"\\USBDISK.FLAG", EFI_FILE_MODE_READ, 0))) {
        Probe->Close (Probe);
        FreePool (Handles);
        //
        // Close the fallback root we are not going to use, so a caller that
        // keeps this open does not leak two handles.
        //
        Fallback->Close (Fallback);
        return Root;
      }
    }

    Root->Close (Root);
  }

  FreePool (Handles);
  return Fallback;
}

//
// Reads a small file into a caller buffer. Returns EFI_NOT_FOUND when absent,
// which every caller treats as "no instruction from the operator".
//
STATIC
EFI_STATUS
ReadSmallFile (
  IN     EFI_FILE_PROTOCOL  *Root,
  IN     CONST CHAR16       *Path,
  OUT    CHAR8              *Buffer,
  IN OUT UINTN              *Size
  )
{
  EFI_STATUS         Status;
  EFI_FILE_PROTOCOL *File;
  UINTN              BufferSize;

  File = NULL;
  Status = Root->Open (Root, &File, (CHAR16 *)Path, EFI_FILE_MODE_READ, 0);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  BufferSize = *Size;
  Status = File->Read (File, &BufferSize, Buffer);
  File->Close (File);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  //
  // BufferSize is what the file system actually delivered; *Size is the
  // caller's capacity. Report the former, and leave room for a NUL because
  // every caller here treats the content as a string.
  //
  *Size = BufferSize;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
WriteSmallFile (
  IN EFI_FILE_PROTOCOL  *Root,
  IN CONST CHAR16       *Path,
  IN CONST CHAR8        *Text
  )
{
  EFI_STATUS         Status;
  EFI_FILE_PROTOCOL *File;
  UINTN              Size;

  File = NULL;
  Status = Root->Open (Root, &File, (CHAR16 *)Path,
                       EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, 0);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Size = AsciiStrLen (Text);
  Status = File->Write (File, &Size, (VOID *)Text);
  //
  // Flush before closing: a state file that only exists in the FAT cache is
  // not a state file, and the next boot is what reads it.
  //
  File->Flush (File);
  File->Close (File);
  return Status;
}

STATIC
VOID
DeleteFileIfPresent (
  IN EFI_FILE_PROTOCOL  *Root,
  IN CONST CHAR16       *Path
  )
{
  //
  // MU_BASECORE breaking change: EFI_FILE.Delete takes only This (the open
  // handle), not a path. Open the file, delete the handle, close it.
  //
  EFI_FILE_PROTOCOL  *File;

  if (EFI_ERROR (Root->Open (Root, &File, (CHAR16 *)Path, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0))) {
    return;
  }

  File->Delete (File);
  File->Close (File);
}

//
// The self-arming gate.
//
// One flash, one armed boot, then idle until the operator drops the flag
// again. Without this the phone wedges on every power cycle and the only way
// out is fastboot.
//
// The rule is deliberately narrow: arm ONLY when \CLOCKDXE.FLAG exists, and
// delete it before returning. The state file is written as
//
//     "<tag>:2"   this build already consumed its one armed boot
//
// and is read for one purpose only -- so an operator can tell, from a PC,
// whether the harness already had its run without having to guess from the
// panel. It gates nothing: a build that armed on state instead of the flag
// would re-arm from a stale file after an unclean power-off, which is the
// exact failure the flag exists to make impossible.
//
// If the flag cannot be deleted (read-only volume), do NOT arm: the next boot
// would find the same flag and arm again, forever.
//
STATIC
BOOLEAN
ClockDxeArmed (
  VOID
  )
{
  EFI_FILE_PROTOCOL *Root;
  CHAR8              Buffer[32];
  UINTN              Size;
  BOOLEAN            Found;

  Root  = OpenPrimaryVolume ();
  if (Root == NULL) {
    return FALSE;
  }

  Found = FALSE;
  Size  = sizeof (Buffer);
  if (!EFI_ERROR (ReadSmallFile (Root, CLOCKDXE_FLAG_PATH, Buffer, &Size))) {
    //
    // Consume the flag first. If this fails the volume is read-only, and
    // arming off a flag we cannot remove is the boot-loop case.
    //
    //
    // Consume the flag via the mu one-argument Delete: open the flag with
    // write access, delete the handle. A failure here means a read-only
    // volume, and arming a flag we cannot remove is the boot-loop case.
    //
    EFI_FILE_PROTOCOL  *Flag;
    if (!EFI_ERROR (Root->Open (Root, &Flag, CLOCKDXE_FLAG_PATH, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0))) {
      if (!EFI_ERROR (Flag->Delete (Flag))) {
        Found = TRUE;
      }

      Flag->Close (Flag);
    }
  }

  if (Found) {
    //
    // Best effort: record that this build has spent its run. A failure here
    // does not change the decision -- the flag is already gone.
    //
    WriteSmallFile (Root, CLOCKDXE_STATE_PATH, CLOCKDXE_STATE_TAG ":2");
  }

  Root->Close (Root);
  return Found;
}

//
// Called once per boot, before this boot appends its first line: keep the
// previous boot's log, because the interesting run is usually the one that
// Wedged and the log it wrote is the only record of it.
//
STATIC
VOID
BootLogRotate (
  VOID
  )
{
  EFI_FILE_PROTOCOL *Root;
  EFI_FILE_PROTOCOL *From;
  EFI_FILE_PROTOCOL *To;
  CHAR8             *Buffer;
  UINTN              Size;
  UINTN              Got;

  Root = OpenPrimaryVolume ();
  if (Root == NULL) {
    return;
  }

  From = NULL;
  if (EFI_ERROR (Root->Open (Root, &From, BOOTLOG_PATH, EFI_FILE_MODE_READ, 0))) {
    Root->Close (Root);
    return;
  }

  DeleteFileIfPresent (Root, BOOTLOG_OLD_PATH);
  To = NULL;
  if (EFI_ERROR (Root->Open (Root, &To, BOOTLOG_OLD_PATH,
                             EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, 0))) {
    From->Close (From);
    Root->Close (Root);
    return;
  }

  Buffer = AllocatePool (0x4000);
  if (Buffer != NULL) {
    for (;;) {
      Got  = 0x4000;
      if (EFI_ERROR (From->Read (From, &Got, Buffer)) || (Got == 0)) {
        break;
      }
      Size = Got;
      if (EFI_ERROR (To->Write (To, &Size, Buffer))) {
        break;
      }
    }
    FreePool (Buffer);
  }

  To->Flush (To);
  To->Close (To);
  From->Close (From);
  DeleteFileIfPresent (Root, BOOTLOG_PATH);
  Root->Close (Root);
}

//
// gEfiClockProtocolGuid, from Silicon/Qualcomm/QcomPkg/Include/Protocol/Clock.h
// (241AFAE6-885F-4F6C-A7EA-C28EAB79C3E5). Declared by value because this
// library does not otherwise depend on QcomPkg's protocol headers, and pulling
// them in for one GUID would drag the whole DAL type hierarchy along.
//
STATIC CONST EFI_GUID gClockProtocolGuid = {
  0x241AFAE6, 0x885F, 0x4F6C, { 0xA7, 0xEA, 0xC2, 0x8E, 0xAB, 0x79, 0xC3, 0xE5 }
};

//
// Set once per boot by ClockDxeArmed(); read by StartClockDxe().
//
STATIC BOOLEAN mClockDxeArmed = FALSE;

//
// ClockDxe's FILE_GUID, from its own .inf
// (Binaries/rmx2202/QcomPkg/Drivers/ClockDxe/ClockDxe.inf). Only used to find
// the FFS file by GUID once ClockDxe is built as a FREEFORM entry rather than
// a dispatched driver -- see the RAW.inc note.
//
STATIC CONST EFI_GUID gClockDxeFileGuid = {
  0x4DB5DEA6, 0x5302, 0x4D1A, { 0x8A, 0x82, 0x67, 0x7A, 0x68, 0x3B, 0x0D, 0x29 }
};

//
// Start ClockDxe by hand, with a mark before and after each step.
//
// Why not just dispatch it: the stock binary wedges inside
// Clock_DriverInit (0x5f78) and takes DXE dispatch with it, and from the BDS
// side that failure has no output at all (see PanelMark's comment). Starting
// it here means gBS->StartImage's return value is ours to print, which is the
// single most informative datum this whole harness produces:
//
//   "ret 0x00000000"  -> the driver entered and returned success, so
//                        gEfiClockProtocolGuid should now be installed;
//   "ret 0x8..."      -> it returned an error; the code names the failing
//                        phase (InitTarget returns -3, lookup failures -1);
//   no "ret" line     -> it never returned. The last visible mark says which
//                        step was in flight.
//
// The image is loaded from the FV rather than from a file, because ClockDxe is
// built as a FREEFORM FFS file to keep DXE dispatch from running it. A
// FREEFORM file is still readable through the FirmwareVolume2 protocol as long
// as it holds a real section stream, which GetSectionFromAnyFv handles.
//
STATIC
VOID
StartClockDxe (
  VOID
  )
{
  EFI_STATUS  Status;
  EFI_HANDLE  ImageHandle;
  VOID        *ImageBuffer;
  UINTN        ImageSize;
  CHAR8        Line[64];

  if (!mClockDxeArmed) {
    return;
  }

  PanelMark (1, "[bds] cx: enter", 2000);

  //
  // If something else already published the protocol, honour it: the whole
  // point is the protocol, not this driver.
  //
  {
    VOID  *Existing;
    Existing = NULL;
    if (!EFI_ERROR (gBS->LocateProtocol ((EFI_GUID *)(UINTN)&gClockProtocolGuid, NULL, &Existing)) &&
        (Existing != NULL)) {
      PanelMark (2, "[bds] cx: already published", 3000);
      return;
    }
  }

  ImageBuffer = NULL;
  ImageSize   = 0;
  Status = GetSectionFromAnyFv (&gClockDxeFileGuid, EFI_SECTION_PE32, 0,
                                &ImageBuffer, &ImageSize);
  if (EFI_ERROR (Status)) {
    AsciiSPrint (Line, sizeof (Line), "[bds] cx: no FV 0x%08x", (UINT32)Status);
    PanelMark (2, Line, 5000);
    return;
  }
  PanelMark (2, "[bds] cx: FV found", 3000);

  ImageHandle = NULL;
  Status = gBS->LoadImage (FALSE, gImageHandle, NULL, ImageBuffer, ImageSize, &ImageHandle);
  FreePool (ImageBuffer);
  if (EFI_ERROR (Status)) {
    AsciiSPrint (Line, sizeof (Line), "[bds] cx: load 0x%08x", (UINT32)Status);
    PanelMark (3, Line, 5000);
    return;
  }

  PanelMark (3, "[bds] cx: loaded", 3000);

  //
  // The hold before StartImage matters: if the driver wedges, the panel freezes
  // on whatever was drawn last, so this line has to already be on screen and
  // stay there for long enough to photograph. 10s is deliberate.
  //
  PanelMark (4, "[bds] cx: starting", 10000);

  Status = gBS->StartImage (ImageHandle, NULL, NULL);

  AsciiSPrint (Line, sizeof (Line), "[bds] cx: ret 0x%08x", (UINT32)Status);
  PanelMark (5, Line, 15000);
}


VOID
EFIAPI
PlatformBootManagerBeforeConsole ()
{
  // Signal End Of DXE
  EfiEventGroupSignal (&gEfiEndOfDxeEventGroupGuid);

  // Dispatch Deferred Images
  EfiBootManagerDispatchDeferredImages ();

  // Register Boot Options
  MsBootOptionsLibRegisterDefaultBootOptions ();

  //
  // Register Console Variables
  //
  // v102: KeypadDevicePath is NOT added to ConIn on this device. It is a
  // VENDOR path built from EFI_KEYPAD_DEVICE_GUID, and only KeypadDeviceDxe
  // installs a handle on it -- a driver this platform does not build (see the
  // v102 note in KeyCallback.c). Writing a path that matches no handle makes
  // EfiBootManagerConnectConsoleVariable(ConIn) fail later with EFI_NOT_FOUND,
  // which is the "[Bds] Connect ConIn failed - Not Found!!!" line at the end of
  // every boot. The actual keyboard here is OPPO's ButtonsDxe, whose handle is
  // found by the protocol scan in SetupKeypad instead, so the variable is left
  // alone and ConSplitter picks the device up from the protocol list.
  //
  // The USB keyboard path is still registered: it is a MSG_USB_CLASS_DP, which
  // is a real matching rule rather than a fake handle, and it costs nothing
  // when no USB keyboard is attached.
  //
  // v108: and the ACTUAL keyboard has to be registered too, by its real device
  // path rather than a made-up one.
  //
  // ConPlatformTextInDriverBindingStart() (ConPlatform.c) decides whether a
  // keyboard joins the console by asking ConPlatformUpdateDeviceVariable()
  // whether its device path is an instance in the ConIn variable:
  //
  //     Status = ConPlatformUpdateDeviceVariable (L"ConIn", DevicePath, Check);
  //     if (!EFI_ERROR (Status)) { IsInConInVariable = TRUE; }
  //     ...
  //     if (IsInConInVariable) { InstallMultipleProtocolInterfaces (ConsoleInDeviceGuid); }
  //     else                   { CloseProtocol (SimpleTextIn); }   // device dropped
  //
  // A device NOT listed in ConIn is closed, not merged. OPPO's ButtonsDxe
  // publishes SimpleTextIn on a real hardware path, so leaving only the USB
  // class path in the variable meant that handle was dropped and zero keys
  // ever reached ConSplitter -- which is why the menu drew but ignored every
  // press.
  //
  // The fix is to enumerate whatever SimpleTextIn devices already exist and
  // append each one's real device path. This is deliberately NOT
  // KeypadDevicePath: that is a VENDOR path with no handle behind it, and
  // registering it is what produced "Connect ConIn failed - Not Found".
  // These paths come from actual handles, so they always resolve.
  //
  {
    EFI_HANDLE  *InHandles;
    UINTN        InCount;
    UINTN        InIndex;

    InHandles = NULL;
    InCount   = 0;

    if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleTextInProtocolGuid, NULL, &InCount, &InHandles))) {
      for (InIndex = 0; InIndex < InCount; InIndex++) {
        EFI_DEVICE_PATH_PROTOCOL  *InPath;

        InPath = DevicePathFromHandle (InHandles[InIndex]);
        if (InPath == NULL) {
          continue;
        }

        //
        // Skip the serial text-out/in pseudo-device: it is ConOut's backend,
        // not a keyboard. Registering it would make it a ConIn candidate and
        // it never produces a keystroke.
        //
        EfiBootManagerUpdateConsoleVariable (ConIn, InPath, NULL);
        DbgPrintf ("[v108] ConIn += STI handle %p\n", InHandles[InIndex]);
      }

      FreePool (InHandles);
    } else {
      DbgPrintf ("[v108] no SimpleTextIn handles to register\n");
    }
  }

  EfiBootManagerUpdateConsoleVariable (ConIn,  (EFI_DEVICE_PATH_PROTOCOL *)&UsbKeyboardDevicePath, NULL);
  EfiBootManagerUpdateConsoleVariable (ConOut, (EFI_DEVICE_PATH_PROTOCOL *)&DisplayDevicePath, NULL);
  EfiBootManagerUpdateConsoleVariable (ErrOut, (EFI_DEVICE_PATH_PROTOCOL *)&DisplayDevicePath, NULL);

  //
  // v120: KeypadDevicePath goes BACK into ConIn, and the v102 note above was
  // wrong about why it should not.
  //
  // v119 forced ButtonsDxe to start and printed its own log lines:
  //
  //     >>> START .../ButtonsDxe/ButtonsDxe.dll
  //     ButtonsInit: VOL_DOWN(release)
  //     ButtonsInit: CONFIG0/1(release)(release)
  //
  // So the driver runs. Disassembling its InstallMultipleProtocolInterfaces
  // call site (file offset 0x1f7c) shows what it installs and on which paths:
  //
  //     SimpleTextIn      GUID 0xC068
  //     SimpleTextInEx    GUID 0xC078
  //     DevicePath        GUID 0xC0A8 -> node at 0xC17A:
  //        01 04 14 00                                   HARDWARE/VENDOR, 20 bytes
  //        0e 8a f5 d7 d2 be 5a 4b bb 43 8a b2 3d d0 e2 b0
  //        7f ff 04 00                                   END_ENTIRE
  //
  // That GUID is D7F58A0E-BED2-4B5A-BB43-8AB23DD0E2B0, i.e.
  // EFI_KEYPAD_DEVICE_GUID -- byte for byte what KeypadDevicePath in
  // Configuration/BootDevices.h already contains. The v102 reasoning ("only a
  // driver this platform does not build installs that path") was based on
  // ButtonsDxe never having been seen to run; v119 disproved that.
  //
  // Registering it matters because of the order things happen in. ConPlatform
  // evaluates console membership inside its DriverBindingStart and DROPS (via
  // CloseProtocol) any SimpleTextIn device whose path is not already in ConIn.
  // ButtonsDxe is dispatched long after BDS has fixed that variable, so unless
  // the path is present in advance its handle is thrown away the moment it
  // appears -- which also explains why LocateHandleBuffer(SimpleTextIn) keeps
  // returning two handles: the dropped one no longer carries STI at all.
  //
  EfiBootManagerUpdateConsoleVariable (ConIn, (EFI_DEVICE_PATH_PROTOCOL *)&KeypadDevicePath, NULL);
  DbgPrintf ("[v120] ConIn += KeypadDevicePath\n");

  // Execute Secondary Before Console
  DeviceBootManagerBeforeConsole (NULL, NULL);
}

VOID
PostGopSetup (OUT EFI_GRAPHICS_OUTPUT_PROTOCOL **GopProtocol)
{
  EFI_STATUS                    Status;
  EFI_GRAPHICS_OUTPUT_PROTOCOL *LocalGopProtocol;

  // Verify Parameters
  if (GopProtocol == NULL) {
    return;
  }

  // Locate GOP Protocol
  Status = gBS->HandleProtocol (gST->ConsoleOutHandle, &gEfiGraphicsOutputProtocolGuid, (VOID *)&LocalGopProtocol);
  if (EFI_ERROR (Status) && Status != EFI_UNSUPPORTED) {
    DEBUG ((EFI_D_ERROR, "%a: Failed to Locate GOP Protocol from Handle! Status = %r\n", __FUNCTION__, Status));
    return;
  }

  // Check Status
  if (Status == EFI_UNSUPPORTED) {
    // Locate GOP Protocol
    Status = gBS->LocateProtocol (&gEfiGraphicsOutputProtocolGuid, NULL, (VOID *)&LocalGopProtocol);
    if (EFI_ERROR (Status)) {
      DEBUG ((EFI_D_ERROR, "%a: Failed to Locate GOP Protocol! Status = %r\n", __FUNCTION__, Status));
      return;
    }

    // Install GOP Protocol
    Status = gBS->InstallProtocolInterface (&gST->ConsoleOutHandle, &gEfiGraphicsOutputProtocolGuid, EFI_NATIVE_INTERFACE, LocalGopProtocol);
    if (EFI_ERROR (Status)) {
      DEBUG ((EFI_D_ERROR, "%a: Failed to Install GOP Protocol onto \"ConsoleOutHandle\"! Status = %r\n", __FUNCTION__, Status));
    }
  }

  // Pass GOP Protocol
  *GopProtocol = LocalGopProtocol;
}

//
// rm x2202 v111: PMIC-chain probe.
//
// The button problem is now fully explained on paper and the explanation says
// the driver is not even present, so the next useful thing is not another
// console experiment -- it is proof of which link in the chain is missing.
//
// Decoded from the stock OPPO binaries (DXE_DEPEX, 17-byte PUSH encoding):
//
//   ButtonsDxe   = SimpleTextIn AND PlatformInfo AND PMIC-GPIO AND PMIC-SDAM
//   PmicDxeLa    = AE37B942 AND SPMI(FA5F306B)
//   SPMIDxe      = AE37B942 AND ClockProtocol AND AD9AEC18 AND 26BACCB3
//   ClockDxe     = AE37B942 AND ChipInfo
//
// ClockDxe has been #INF'd since v68 (v92 confirmed it hangs at entry), so on
// the current image SPMIDxe cannot dispatch, therefore PmicDxe cannot dispatch,
// therefore neither PMIC-GPIO nor PMIC-SDAM is published, therefore ButtonsDxe
// is never dispatched at all -- regardless of ConIn, ConSplitter or APRIORI
// ordering. Every console fix in v98..v110 was addressing a symptom.
//
// Locating each protocol directly separates "still not published" from "we
// guessed the dependency graph wrong". The 4BC5C6D7 / 9BA45B66 / AE37B942 /
// FA5F306B / AD9AEC18 GUIDs are used by value here because this tree has no
// headers for them (they are OPPO/Qualcomm internal protocol interfaces; only
// the prebuilt binaries know them).
//
STATIC CONST EFI_GUID mPmicChainGuids[] = {
  { 0x4BC5C6D7, 0x4CA4, 0x8835, { 0xD1, 0xBC, 0xD2, 0x9C, 0xC2, 0x02, 0x5D, 0x4A } },  // PMIC GPIO
  { 0x9BA45B66, 0xEFA4, 0x441C, { 0xA3, 0xE4, 0xED, 0x22, 0x24, 0x78, 0x6B, 0xE2 } },  // PMIC SDAM
  { 0xFA5F306B, 0xF47D, 0x4AC4, { 0xA4, 0x7D, 0x88, 0x2F, 0x82, 0x04, 0xEC, 0x30 } },  // SPMI
  { 0xAD9AEC18, 0x7BF0, 0x4809, { 0x9E, 0x96, 0x30, 0x12, 0x30, 0x9F, 0x3D, 0xF7 } },  // SPMI bus
  { 0xAE37B942, 0x457F, 0x4C91, { 0xA1, 0x96, 0xD9, 0x66, 0x9F, 0xD3, 0x47, 0xA3 } },  // Qcom common
  { 0x241AFAE6, 0x885F, 0x4F6C, { 0xA7, 0xEA, 0xC2, 0x8E, 0xAB, 0x79, 0xC3, 0xE5 } },  // Clock
  { 0xB0760469, 0x970C, 0x487A, { 0xA4, 0xB5, 0x28, 0xDB, 0x7B, 0x45, 0xCE, 0xF1 } },  // ChipInfo
  //
  // v116: everything ButtonsDxe's ButtonsInit() looks up, in the order it
  // looks it up. Without these the driver returns before it ever installs
  // SimpleTextIn, which is what the panel has been showing: only two STI
  // handles, and one of them is ConSplitter's own virtual ConIn.
  //
  { 0x97044B58, 0xFEA4, 0x4AD0, { 0x9D, 0x0B, 0xE4, 0x17, 0xD6, 0x0F, 0x11, 0xA1 } },  // PMIC PON
  { 0x157A5C45, 0x21B2, 0x43C5, { 0xBA, 0x7C, 0x82, 0x2F, 0xEE, 0x5F, 0xE5, 0x99 } },  // PlatformInfo
  { 0x926821BE, 0xFF62, 0x9943, { 0x42, 0xB9, 0x37, 0xAE, 0x7F, 0x45, 0x91, 0x4C } },  // TLMM / EFI_GPIO
};

STATIC CONST CHAR8 *mPmicChainNames[] = {
  "PMIC-GPIO", "PMIC-SDAM", "SPMI", "SPMI-bus", "QcomCommon", "Clock", "ChipInfo",
  "PMIC-PON", "PlatformInfo", "TLMM-GPIO"
};

STATIC
VOID
ProbePmicChain (
  VOID
  )
{
  UINTN       Index;
  VOID       *Interface;
  EFI_STATUS  Status;
  UINTN       Present;
  UINTN       Total;

  Present = 0;
  Total   = sizeof (mPmicChainGuids) / sizeof (mPmicChainGuids[0]);

  DbgPrintf ("[v111] ---- PMIC chain probe ----\n");
  for (Index = 0; Index < Total; Index++) {
    Interface = NULL;
    Status    = gBS->LocateProtocol ((EFI_GUID *)&mPmicChainGuids[Index], NULL, &Interface);
    if (!EFI_ERROR (Status)) {
      Present++;
    }

    DbgPrintf (
      "[v111]   %a %r if=%p\n",
      mPmicChainNames[Index],
      Status,
      Interface
      );
  }

  DbgPrintf ("[v111] %d/%d present\n", (UINT32)Present, (UINT32)Total);

  //
  // The SimpleTextIn census is the second half: it says whether a real button
  // device exists at all, independent of which protocol the menu happens to
  // hold. On a healthy boot this should list two handles -- the serial
  // pseudo-device and ButtonsDxe.
  //
  {
    EFI_HANDLE  *Handles;
    UINTN        Count;
    UINTN        I;

    Handles = NULL;
    Count   = 0;
    Status  = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleTextInProtocolGuid, NULL, &Count, &Handles);
    if (EFI_ERROR (Status)) {
      DbgPrintf ("[v111] SimpleTextIn: none (%r)\n", Status);
    } else {
      DbgPrintf ("[v111] SimpleTextIn handles: %d\n", (UINT32)Count);
      for (I = 0; I < Count; I++) {
        EFI_DEVICE_PATH_PROTOCOL  *Path;
        CHAR16                    *Text;
        CHAR8                      Ascii[160];
        BOOLEAN                    InConIn;

        Path = DevicePathFromHandle (Handles[I]);
        Text = (Path != NULL) ? ConvertDevicePathToText (Path, FALSE, FALSE) : NULL;
        if (Text != NULL) {
          UnicodeStrToAsciiStrS (Text, Ascii, sizeof (Ascii));
          FreePool (Text);
        } else {
          Ascii[0] = '\0';
        }

        //
        // v115: does this handle's path already appear in the ConIn variable?
        // That single bit is the difference between "present and usable" and
        // "present but the console will never poll it".
        //
        InConIn = FALSE;
        if (Path != NULL) {
          InConIn = !EFI_ERROR (EfiBootManagerUpdateConsoleVariable (ConIn, Path, NULL));
        }

        DbgPrintf (
          "[v111]   [%d] %p inConIn=%d %a\n",
          (UINT32)I,
          Handles[I],
          InConIn ? 1 : 0,
          Ascii
          );
      }

      FreePool (Handles);
    }
  }

  //
  // v116: which of the button stack's modules actually got LOADED?
  //
  // The protocol probe above answers "is the interface published". This one
  // answers the other half -- "was the driver even executed". They are not the
  // same question, and the panel has already shown a case where they diverge:
  // PMIC-GPIO and PMIC-SDAM are both Success, yet only two SimpleTextIn
  // handles exist and neither is a button device.
  //
  // ButtonsDxe's EfiEntry is:
  //
  //   1e94: bl 0x689c            ; ButtonsInit()
  //   1e98: tbnz x0, #0x3f, 1f8c ; on error -> return, never install STI
  //   ...
  //   1f7c: blr x8               ; InstallMultipleProtocolInterfaces
  //
  // So a failing ButtonsInit is completely silent in terms of STI: no handle
  // appears, and the only trace is a DEBUG() line from the driver's own
  // private DebugLib. Listing the loaded images says whether it ran at all.
  //
  {
    EFI_HANDLE  *Handles;
    UINTN        Count;
    UINTN        I;

    Handles = NULL;
    Count   = 0;
    Status  = gBS->LocateHandleBuffer (ByProtocol, &gEfiLoadedImageProtocolGuid, NULL, &Count, &Handles);
    if (!EFI_ERROR (Status)) {
      DbgPrintf ("[v116] loaded images: %d\n", (UINT32)Count);
      for (I = 0; I < Count; I++) {
        EFI_LOADED_IMAGE_PROTOCOL  *Image;
        CHAR16                     *Text;
        CHAR8                       Ascii[160];

        Image = NULL;
        if (EFI_ERROR (gBS->HandleProtocol (Handles[I], &gEfiLoadedImageProtocolGuid, (VOID **)&Image))) {
          continue;
        }

        if (Image->FilePath == NULL) {
          continue;
        }

        Text = ConvertDevicePathToText (Image->FilePath, FALSE, FALSE);
        if (Text == NULL) {
          continue;
        }

        UnicodeStrToAsciiStrS (Text, Ascii, sizeof (Ascii));
        FreePool (Text);

        if ((AsciiStrStr (Ascii, "Buttons") != NULL) ||
            (AsciiStrStr (Ascii, "TLMM") != NULL) ||
            (AsciiStrStr (Ascii, "Gpi") != NULL) ||
            (AsciiStrStr (Ascii, "Pmic") != NULL) ||
            (AsciiStrStr (Ascii, "SPMI") != NULL))
        {
          DbgPrintf ("[v116]   LOADED %a\n", Ascii);
        }
      }

      FreePool (Handles);
    }
  }

  //
  // v118: dispatch whatever the APRIORI list left behind.
  //
  // EfiBootManagerConnectAll starts DRIVERS on existing devices; it does not
  // run the DXE dispatcher. A module whose dependencies were unsatisfied when
  // its APRIORI slot came up stays in the pending queue, and nothing in BDS
  // ever revisits that queue. gDS->Dispatch() is the call that walks it again.
  //
  // This is the one operation not yet tried against ButtonsDxe, and it is the
  // mechanism that would explain the observed state exactly: all four depex
  // terms are present (v116 probe), the FFS file is in the FV at 0x003314B8,
  // and yet the module never produces a third SimpleTextIn handle.
  //
  {
    EFI_STATUS  DispatchStatus;

    DispatchStatus = gDS->Dispatch ();
    DbgPrintf ("[v118] gDS->Dispatch = %r\n", DispatchStatus);
  }

  //
  // v118: force ButtonsDxe to run, and report the status it returns.
  //
  // Everything the dispatcher is supposed to need is present (8/10 protocols,
  // including all four of ButtonsDxe's depex terms), the FFS file is in the
  // FV at 0x003314B8, and yet ConnectAll does not make a third SimpleTextIn
  // handle appear. That leaves two possibilities which no amount of protocol
  // probing can separate:
  //
  //   a) the module never gets as far as its entry point, or
  //   b) the entry point runs and returns an error before the
  //      InstallMultipleProtocolInterfaces at file offset 0x1f7c.
  //
  // ButtonsDxe's EfiEntry is
  //
  //   1e94: bl 0x689c            ; ButtonsInit()
  //   1e98: tbnz x0, #0x3f, 1f8c ; non-zero -> return that status, skip STI
  //   1f7c: blr x8               ; InstallMultipleProtocolInterfaces
  //
  // so a StartImage status other than EFI_SUCCESS names the failing stage.
  //
  {
    UINTN        NoHandles;
    EFI_HANDLE   *Buffer;
    EFI_HANDLE    FvHandle;
    UINTN        Index;
    EFI_STATUS   Status2;

    NoHandles = 0;
    Buffer    = NULL;
    FvHandle  = NULL;

    //
    // Walk every FV and let LoadImage resolve the FFS by its file GUID. The
    // device path that names a file inside a firmware volume is
    // MEDIA_FILEPATH on the FV's own device handle; the simpler equivalent is
    // LocateDevicePath on the FV handle plus gEfiFirmwareVolume2ProtocolGuid.
    //
    Status2 = gBS->LocateHandleBuffer (
                     ByProtocol,
                     &gEfiFirmwareVolume2ProtocolGuid,
                     NULL,
                     &NoHandles,
                     &Buffer
                     );
    DbgPrintf ("[v118] FirmwareVolume2 handles = %d (%r)\n", (UINT32)NoHandles, Status2);

    if (!EFI_ERROR (Status2) && (NoHandles > 0)) {
      for (Index = 0; Index < NoHandles; Index++) {
        EFI_FIRMWARE_VOLUME2_PROTOCOL  *Fv;
        EFI_GUID                        NameGuid;
        EFI_FV_FILETYPE                 FileType;
        EFI_FV_FILE_ATTRIBUTES          Attributes;
        UINTN                           Size;
        UINT32                          AuthenticationStatus;

        Fv = NULL;
        if (EFI_ERROR (gBS->HandleProtocol (Buffer[Index], &gEfiFirmwareVolume2ProtocolGuid, (VOID **)&Fv))) {
          continue;
        }

        NameGuid = gButtonsDxeFileGuid;
        Size     = 0;

        Status2 = Fv->ReadFile (
                        Fv,
                        &NameGuid,
                        NULL,
                        &Size,
                        &FileType,
                        &Attributes,
                        &AuthenticationStatus
                        );
        DbgPrintf ("[v118] FV[%d] ReadFile(Buttons) = %r size=%d\n", (UINT32)Index, Status2, (UINT32)Size);
        if (!EFI_ERROR (Status2)) {
          FvHandle = Buffer[Index];
          break;
        }
      }
    }

    if (Buffer != NULL) {
      FreePool (Buffer);
    }

    DbgPrintf ("[v118] ButtonsDxe FV handle = %p\n", FvHandle);

    //
    // v120: the forced LoadImage/StartImage from v119 is GONE.
    //
    // It answered its question (ButtonsInit succeeds and reads the volume key)
    // and then became actively harmful: starting the module a second time
    // makes its InstallMultipleProtocolInterfaces call return EFI_NOT_FOUND,
    // because that handle already carries SimpleTextIn from the first run.
    // The "start failed: Not Found" line in the v119 photo is that duplicate
    // install, not a real failure of the boot-time dispatch.
    //
    // ButtonsDxe's entry point also returns before installing anything when
    // ButtonsInit() fails, so the return value remains worth knowing -- but
    // the answer is already in: it does not fail. What was wrong is ConIn, and
    // that is fixed in PlatformBootManagerBeforeConsole now.
    //
    if (FvHandle != NULL) {
      DbgPrintf ("[v120] ButtonsDxe FFS is present; not starting it twice\n");
    }
  }
}

//
// rm x2202 v115: bind the button device to the console, after the fact.
//
// The v111 probe (photographed on device) finally settled what is and is not
// true about the PMIC chain:
//
//   [v111] PMIC-GPIO  Success   [v111] SPMI      Success
//   [v111] PMIC-SDAM  Success   [v111] SPMI-bus  Success
//   [v111] QcomCommon Success   [v111] ChipInfo  Success
//   [v111] Clock      Not Found   ->  6/7 present
//   [v111] SimpleTextIn handles: 2
//     [0] A1C28C18 VenHw(...)/Uart(115200,8,N,1)
//     [1] A1C25F98
//
// Two things follow, and both contradict what the depex reading predicted:
//
//   1. PmicDxe DID dispatch. PMIC-GPIO and PMIC-SDAM both exist, so its SPMI
//      dependency was satisfied and AE37B942 does have a publisher somewhere
//      in the vendor binaries -- it is not the missing link after all.
//   2. There is a SECOND SimpleTextInput handle, and it has no device path.
//      ButtonsDxe publishes STI on a handle it never gave a DevicePath to, and
//      that is exactly the shape of "the button driver is alive".
//
// So the keys are not blocked by a missing driver. They are blocked by
// ConPlatformDxe, which decides console membership ONCE, in
// ConPlatformTextInDriverBindingStart: if the handle's path is missing from
// the ConIn variable it calls CloseProtocol and drops the device, and if it is
// present it installs gEfiConsoleInDeviceGuid so ConSplitter will aggregate
// it. Every STI device that appears AFTER BDS has already fixed ConIn is
// dropped on the floor, and ButtonsDxe is dispatched late.
//
// The fix is to re-run that decision by hand once the device exists: append
// its path to ConIn, then ConnectController it so ConPlatform's Start runs
// again with the variable now agreeing. The menu app reads gST->ConIn, which
// is ConSplitter, so once the device is aggregated the arrow keys arrive.
//
STATIC
VOID
BindButtonsToConsole (
  VOID
  )
{
  EFI_STATUS                      Status;
  EFI_HANDLE                     *Handles;
  UINTN                           Count;
  UINTN                           I;
  UINTN                           Bound;
  EFI_SIMPLE_TEXT_INPUT_PROTOCOL *TextIn;

  Handles = NULL;
  Count   = 0;
  Bound   = 0;

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleTextInProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status) || (Count == 0)) {
    DbgPrintf ("[v115] no STI device to bind (%r)\n", Status);
    return;
  }

  for (I = 0; I < Count; I++) {
    EFI_DEVICE_PATH_PROTOCOL  *Path;
    BOOLEAN                    IsSerial;

    Path = DevicePathFromHandle (Handles[I]);

    //
    // Skip the serial pseudo-device: it is already the console, and adding it
    // again would only duplicate a device that never produces a keystroke.
    // Its path contains a UART node, which no physical key device has.
    //
    IsSerial = FALSE;
    if (Path != NULL) {
      EFI_DEVICE_PATH_PROTOCOL *Node;

      for (Node = Path; !IsDevicePathEnd (Node); Node = NextDevicePathNode (Node)) {
        if ((DevicePathType (Node) == MESSAGING_DEVICE_PATH) &&
            (DevicePathSubType (Node) == MSG_UART_DP))
        {
          IsSerial = TRUE;
          break;
        }
      }
    }

    if (IsSerial) {
      DbgPrintf ("[v115] [%d] %p serial console, skipped\n", (UINT32)I, Handles[I]);
      continue;
    }

    //
    // A handle with no device path at all cannot be put in ConIn -- there is
    // nothing to name. ButtonsDxe's handle is exactly this case, so it is
    // reported and, if it is the only input device, still connected below.
    //
    if (Path != NULL) {
      Status = EfiBootManagerUpdateConsoleVariable (ConIn, Path, NULL);
      DbgPrintf ("[v115] [%d] %p ConIn += path (%r)\n", (UINT32)I, Handles[I], Status);
    } else {
      DbgPrintf ("[v115] [%d] %p no device path\n", (UINT32)I, Handles[I]);
    }

    //
    // ConnectController re-invokes every driver binding that matches, which is
    // what makes ConPlatform look at this handle again. Without it the
    // variable change alone does nothing: ConPlatform only reads ConIn inside
    // Start, and Start has already run (and been torn down) for this device.
    //
    Status = gBS->ConnectController (Handles[I], NULL, NULL, TRUE);
    DbgPrintf ("[v115] [%d] ConnectController = %r\n", (UINT32)I, Status);

    Status = gBS->HandleProtocol (Handles[I], &gEfiSimpleTextInProtocolGuid, (VOID **)&TextIn);
    if (!EFI_ERROR (Status)) {
      Bound++;
    }
  }

  FreePool (Handles);

  DbgPrintf ("[v115] bound %d input device(s); gST->ConIn=%p\n", (UINT32)Bound, gST->ConIn);

  //
  // v117: report the handle set again after ConnectController has run.
  //
  // The population BEFORE ConnectController is printed by ProbePmicChain, and
  // the two lists together are the experiment: if the count grows here, the
  // button driver was merely waiting on a depex that ConnectAll satisfied and
  // the binding above is what finally reaches it. If it does not grow,
  // ButtonsDxe never ran and the fault is upstream of the console entirely.
  //
  Handles = NULL;
  Count   = 0;
  Status  = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleTextInProtocolGuid, NULL, &Count, &Handles);
  if (!EFI_ERROR (Status)) {
    DbgPrintf ("[v117] STI after connect: %d\n", (UINT32)Count);
    for (I = 0; I < Count; I++) {
      EFI_DEVICE_PATH_PROTOCOL  *Path;
      CHAR16                    *Text;
      CHAR8                      Ascii[160];

      Path = DevicePathFromHandle (Handles[I]);
      Text = (Path != NULL) ? ConvertDevicePathToText (Path, FALSE, FALSE) : NULL;
      if (Text != NULL) {
        UnicodeStrToAsciiStrS (Text, Ascii, sizeof (Ascii));
        FreePool (Text);
      } else {
        Ascii[0] = '\0';
      }

      DbgPrintf ("[v117]   [%d] %p %a\n", (UINT32)I, Handles[I], Ascii);
    }

    FreePool (Handles);
  }
}

//
// v135 — read ABL's patched DTB and print its /memory banks.
//
// The kernel section of the boot image is [gzip(BootShim+FV)] + [raw DTB
// appended]. The gzip stream decompresses to exactly 0x302000 bytes, so the
// DTB never lands after the FV at 0xA0382000 (v134's assumption); ABL keeps
// its /memory-patched copy at an address it only reports in x0. BootShim
// stores that x0 in a slot inside the FV's unused tail before SEC runs; this
// code reads it back, validates the FDT header, and prints the banks.
//
// If the slot is missing or the pointer is outside a mapped window, a bounded
// scan of the windows known to be readable looks for the magic instead. The
// scan deliberately skips 0xA58E0000..0xA5EE0000, 0x9FF00000..0xA0082000 and
// every TZ/QTEE window: v133's self-test took a synchronous external abort at
// 0xB9700000, so unproven spans are never touched by a probe anymore.
//
#define DTB_SLOT_ADDR   0x00A037FFE8ULL
#define DTB_SLOT_MAGIC  0x0001D7B0ULL

//
// Third column: 1 = include in the fallback scan, 0 = slot-only. Free DDR Top
// is slot-only because that span has never been proven writable on this device.
//
STATIC CONST UINT64 mDtbScanSegments[][3] = {
  {0x009B800000ULL, 0x009FF00000ULL, 1}, // XBL DXE heap, FVs, FD Reserved
  {0x00A0082000ULL, 0x00A58E0000ULL, 1}, // FD, Kernel window, DXE heap, Sched
  {0x00A5EE0000ULL, 0x00B9700000ULL, 1}, // Free DDR Low; v133 proved < 0xB9700000
  {0x00F0000000ULL, 0x0100000000ULL, 0}, // Free DDR Top
};

STATIC
UINT32
Be32 (
  IN CONST UINT8  *P
  )
{
  return ((UINT32)P[0] << 24) | ((UINT32)P[1] << 16) | ((UINT32)P[2] << 8) | (UINT32)P[3];
}

STATIC
UINT64
Be64 (
  IN CONST UINT8  *P
  )
{
  return ((UINT64)Be32 (P) << 32) | Be32 (P + 4);
}

//
// v181 — the v133-era mDtbScanSegments spans were proven writable PRE-MMU
// (under ABL's page tables, v6/v133 probes), but the DXE MMU is built from
// the DXE memory map, which covers NONE of "Free DDR Low" (0xA5520000 -
// 0xD0000000 has no descriptor). v180 proved it fatally: DumpDtbMemory read
// the ABL DTB at 0xAFBEE000 and took a translation fault (FAR 0xAFBEE004,
// PC in BdsDxe) two prints before the menu. So the v138 diagnostics no
// longer trust the static spans: DiagBootMemory caches the real
// GetMemoryMap result below, and every diagnostic read is gated on it.
//
STATIC EFI_MEMORY_DESCRIPTOR  *mV138Map      = NULL;
STATIC UINTN                  mV138MapCount  = 0;
STATIC UINTN                  mV138MapDescSz = 0;

//
// Return the end of the MEMORY-MAP descriptor that fully contains
// [Address, Address+4), or 0 when the address is not mapped. With no cached
// map (SEC/PEI or before the first GetMemoryMap) everything is skipped.
//
STATIC
UINT64
MappedWindowEnd (
  IN UINT64  Address
  )
{
  UINTN  Index;

  if (mV138Map == NULL) {
    return 0;
  }

  for (Index = 0; Index < mV138MapCount; Index++) {
    EFI_MEMORY_DESCRIPTOR  *Desc;
    UINT64                  Start;
    UINT64                  End;

    Desc  = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)mV138Map + Index * mV138MapDescSz);
    Start = Desc->PhysicalStart;
    End   = Start + (Desc->NumberOfPages << EFI_PAGE_SHIFT);

    if ((Address >= Start) && (Address + 4 <= End)) {
      return End;
    }
  }

  return 0;
}

//
// Return the end of the window that fully contains [Address, Address+0x40),
// or 0 when the header bytes are not safely readable. v181: window == the
// containing descriptor from the real DXE memory map, not the static spans.
//
STATIC
UINT64
DtbWindowEnd (
  IN UINT64  Address
  )
{
  return MappedWindowEnd (Address);
}

STATIC
BOOLEAN
DumpDtbMemory (
  IN CONST UINT8  *Fdt,
  IN UINT64        WindowEnd,
  IN BOOLEAN       Quiet
  )
{
  UINT32   TotalSize;
  UINT32   OffStruct;
  UINT32   OffStrings;
  UINT32   SizeStruct;
  UINT32   Version;
  UINT32   LastComp;
  UINT32   Limit;
  UINT32   Pos;
  UINT8    Depth;
  CHAR8    NodeName[64];
  BOOLEAN  InMemory;
  UINTN    Ac;
  UINTN    Sc;
  UINT64   Base[6];
  UINT64   Size[6];
  UINTN    Pairs;
  UINTN    TotalPairs;
  UINTN    Index;

  TotalSize  = Be32 (Fdt + 4);
  OffStruct  = Be32 (Fdt + 8);
  OffStrings = Be32 (Fdt + 12);
  Version    = Be32 (Fdt + 20);
  LastComp   = Be32 (Fdt + 24);
  SizeStruct = Be32 (Fdt + 36);

  //
  // Reject anything that does not look like a small, self-consistent FDT.
  // Version/last_comp_version are 17/16 for the DTBs this platform ships;
  // compressed-FV bytes can contain a plausible "D00DFEED 0007xxxx" by
  // accident (the v134 image did), and a false positive must not send the
  // parser outside the window that was validated by the caller.
  //
  if ((TotalSize < 0x1000) || (TotalSize > 0x400000) ||
      ((UINT64)(UINTN)Fdt + TotalSize > WindowEnd) ||
      (Version < 16) || (Version > 17) || (LastComp > 16) ||
      (OffStruct >= TotalSize) || (OffStrings >= TotalSize) ||
      (SizeStruct > TotalSize) || (OffStruct + SizeStruct > TotalSize)) {
    if (!Quiet) {
      DbgPrintf ("[v138] FDT @0x%lx: implausible header\n", (UINT64)(UINTN)Fdt);
    }

    return FALSE;
  }

  Pos        = OffStruct;
  Limit      = OffStruct + SizeStruct;
  Depth      = 0;
  NodeName[0] = '\0';
  InMemory   = FALSE;
  Ac         = 2;
  Sc         = 2;
  Pairs      = 0;
  TotalPairs = 0;

  while ((UINT64)Pos + 4 <= Limit) {
    UINT32  Token;

    Token = Be32 (Fdt + Pos);
    Pos  += 4;

    if (Token == 1) {
      CONST UINT8  *Name;
      UINTN         Len;

      Name = Fdt + Pos;
      Len  = 0;
      while (((UINT64)Pos + Len < Limit) && (Name[Len] != 0) && (Len < sizeof (NodeName) - 1)) {
        Len++;
      }

      CopyMem (NodeName, Name, Len);
      NodeName[Len] = '\0';
      Pos += (UINT32)((Len + 1 + 3) & ~3U);
      Depth++;

      InMemory = (BOOLEAN)((Depth == 2) && (AsciiStrnCmp (NodeName, "memory", 6) == 0));
    } else if (Token == 2) {
      if (Depth > 0) {
        Depth--;
      }

      InMemory = FALSE;
    } else if (Token == 3) {
      UINT32        Len;
      UINT32        NameOff;
      CONST CHAR8  *PropName;
      CONST UINT8  *Value;

      if ((UINT64)Pos + 8 > Limit) {
        break;
      }

      Len     = Be32 (Fdt + Pos);
      NameOff = Be32 (Fdt + Pos + 4);
      Pos    += 8;

      if ((UINT64)Pos + Len > Limit) {
        break;
      }

      Value = Fdt + Pos;
      Pos  += (Len + 3) & ~3U;

      if ((UINT64)OffStrings + NameOff >= TotalSize) {
        break;
      }

      PropName = (CONST CHAR8 *)(Fdt + OffStrings + NameOff);

      if (Depth == 1) {
        if ((AsciiStrCmp (PropName, "#address-cells") == 0) && (Len >= 4)) {
          Ac = Be32 (Value);
        } else if ((AsciiStrCmp (PropName, "#size-cells") == 0) && (Len >= 4)) {
          Sc = Be32 (Value);
        }
      }

      if (InMemory && (AsciiStrCmp (PropName, "reg") == 0) && (Ac >= 1) && (Ac <= 2) &&
          (Sc >= 1) && (Sc <= 2)) {
        UINTN  EntrySize;
        UINTN  Count;
        UINTN  I;

        EntrySize = (Ac + Sc) * 4;
        Count     = Len / EntrySize;

        for (I = 0; I < Count; I++) {
          CONST UINT8  *E;
          UINT64        B;
          UINT64        S;

          E = Value + I * EntrySize;
          B = (Ac == 2) ? Be64 (E) : Be32 (E);
          S = (Sc == 2) ? Be64 (E + Ac * 4) : Be32 (E + Ac * 4);

          if (Pairs < ARRAY_SIZE (Base)) {
            Base[Pairs] = B;
            Size[Pairs] = S;
            Pairs++;
          }

          TotalPairs++;
        }
      }
    } else if (Token == 4) {
      /* NOP */
    } else {
      break;
    }
  }

  if (TotalPairs == 0) {
    if (!Quiet) {
      DbgPrintf ("[v138] FDT @0x%lx size 0x%x: no /memory reg\n",
                 (UINT64)(UINTN)Fdt, TotalSize);
    }

    return FALSE;
  }

  DbgPrintf ("[v138] FDT @0x%lx n=%lu\n", (UINT64)(UINTN)Fdt, (UINT64)TotalPairs);
  for (Index = 0; Index < Pairs; Index++) {
    DbgPrintf ("[v138] mem 0x%lx+0x%lx\n", Base[Index], Size[Index]);
  }

  if (TotalPairs > Pairs) {
    DbgPrintf ("[v138] ... %lu more bank(s)\n", (UINT64)(TotalPairs - Pairs));
  }

  return TRUE;
}

STATIC
BOOLEAN
ScanForDtb (
  VOID
  )
{
  UINTN   Seg;
  UINTN   Index;
  UINT64  Address;

  if (mV138Map == NULL) {
    //
    // v181 — no memory map cached yet; every probe below would be an
    // unchecked read into possibly-unmapped DRAM. Nothing to scan safely.
    //
    DbgPrintf ("[v138] no memory map; FDT scan skipped\n");
    return FALSE;
  }

  for (Seg = 0; Seg < ARRAY_SIZE (mDtbScanSegments); Seg++) {
    if (mDtbScanSegments[Seg][2] == 0) {
      continue;
    }

    //
    // v181 — walk the MEMORY-MAP descriptors intersecting this segment and
    // probe only inside the covered spans. The static spans contain unmapped
    // holes (XBL gap 0x9F440000-0x9F800000, segment-1 tail 0xA5520000-
    // 0xA58E0000, all of Free DDR Low); one unchecked read there is a fatal
    // translation fault (v180: FAR 0xAFBEE004 in DumpDtbMemory).
    //
    for (Index = 0; Index < mV138MapCount; Index++) {
      EFI_MEMORY_DESCRIPTOR  *Desc;
      UINT64                  Lo;
      UINT64                  Hi;

      Desc = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)mV138Map + Index * mV138MapDescSz);
      Lo   = Desc->PhysicalStart;
      Hi   = Lo + (Desc->NumberOfPages << EFI_PAGE_SHIFT);

      if (Lo < mDtbScanSegments[Seg][0]) {
        Lo = mDtbScanSegments[Seg][0];
      }

      if (Hi > mDtbScanSegments[Seg][1]) {
        Hi = mDtbScanSegments[Seg][1];
      }

      if (Lo >= Hi) {
        continue;
      }

      for (Address = Lo; Address + 4 <= Hi; Address += 4) {
        CONST UINT8  *P;
        UINT64        WindowEnd;
        UINT64        TotalSize;

        P = (CONST UINT8 *)(UINTN)Address;
        if ((P[0] != 0xD0) || (P[1] != 0x0D) || (P[2] != 0xFE) || (P[3] != 0xED)) {
          continue;
        }

        WindowEnd = MappedWindowEnd (Address);
        if (WindowEnd == 0) {
          continue;
        }

        TotalSize = Be32 (P + 4);
        if ((TotalSize >= 0x1000) && (TotalSize <= 0x400000) &&
            (Address + TotalSize <= WindowEnd)) {
          if (DumpDtbMemory (P, WindowEnd, TRUE)) {
            DbgPrintf ("[v138] FDT found in scan window %lu\n", (UINT64)Seg);
            return TRUE;
          }
        }
      }
    }
  }

  DbgPrintf ("[v138] no FDT in scan windows\n");
  return FALSE;
}

//
// v135 — scan the whole GT XBL log region for DDR lines.
//
// The GT DT puts res_xbl_uefi_log_region at 0x80880000+0x14000. v134 scanned
// only the venus-style tail 0x80884000+0x10000 and found nothing, so this uses
// the GT window, whose head is now mapped in MemoryMapLib. The log is text; if
// no DDR line is present, the first printable runs of the head are printed so
// the format is visible.
//
STATIC
VOID
DumpXblLog (
  VOID
  )
{
  CONST CHAR8  *Log;
  UINTN         Size;
  UINTN         Pos;
  UINTN         Start;
  UINTN         Len;
  UINTN         Hits;
  UINTN         Head;
  CHAR8         Line[37];

  Log  = (CONST CHAR8 *)(UINTN)0x80880000;
  Size = 0x14000;
  Pos  = 0;
  Hits = 0;
  Head = 0;

  //
  // v181 — the map declares "XBL Log Buffer" at 0x80884000+0x10000; the GT
  // head at 0x80880000 is NOT covered by the DXE memory map and reading it
  // is a translation fault. Skip the dump unless the base is mapped.
  //
  if (MappedWindowEnd (0x80880000) == 0) {
    DbgPrintf ("[v138] XBL log 0x80880000 unmapped; skipped\n");
    return;
  }

  DbgPrintf ("[v138] XBL log 0x80880000+0x14000\n");

  while (Pos < Size) {
    while ((Pos < Size) && ((Log[Pos] < 0x20) || (Log[Pos] > 0x7E))) {
      Pos++;
    }

    Start = Pos;
    while ((Pos < Size) && (Log[Pos] >= 0x20) && (Log[Pos] <= 0x7E)) {
      Pos++;
    }

    Len = Pos - Start;
    if (Len < 6) {
      continue;
    }

    {
      BOOLEAN  Ddr;
      UINTN    I;

      Ddr = FALSE;
      for (I = 0; I + 3 <= Len; I++) {
        if (((Log[Start + I] | 0x20) == 'd') &&
            ((Log[Start + I + 1] | 0x20) == 'd') &&
            ((Log[Start + I + 2] | 0x20) == 'r')) {
          Ddr = TRUE;
          break;
        }
      }

      if (Ddr) {
        if (Len > sizeof (Line) - 1) {
          Len = sizeof (Line) - 1;
        }

        CopyMem (Line, &Log[Start], Len);
        Line[Len] = '\0';
        DbgPrintf ("[v138] D %a\n", Line);
        if (++Hits >= 8) {
          break;
        }
      } else if ((Head < 6) && (Start < 0x800)) {
        if (Len > sizeof (Line) - 1) {
          Len = sizeof (Line) - 1;
        }

        CopyMem (Line, &Log[Start], Len);
        Line[Len] = '\0';
        DbgPrintf ("[v138] L %a\n", Line);
        Head++;
      }
    }
  }

  if (Hits == 0) {
    DbgPrintf ("[v138] XBL: 0 DDR lines (L = head sample)\n");
  }
}

//
// v139 — give the WinPE media partition a GPT type Windows recognises.
//
// v138 proved the UFS stack is fine inside WinPE (storufs bound to
// ACPI\QCOM24A5, diskpart lists Disk 0 as 115 GB). What Windows cannot see is
// the userdata partition itself: its type GUID is Android's, and Windows'
// partmgr only publishes volumes for partition types it knows. `diskpart
// list volume` on the panel showed three small volumes and no 8 GiB medium,
// the prep script reported MEDIA NOT FOUND, and Windows Setup had been saying
// "a media driver your computer needs is missing" for the same reason -- it
// could not see its own sources folder.
//
// UEFI's FAT driver ignores the type GUID, which is why bootmgr can load
// boot.wim from that same partition and we get as far as WinPE at all.
//
// The fix is one GUID: rewrite the userdata entry type to Basic Data
// (EBD0A0A2-B9E5-4433-87C0-68B6B72699C7) in both GPTs, with the entry-array
// and header CRCs recomputed. It is idempotent: once the GUID matches, this
// logs that and returns without touching the disk.
//
#define GPT_TYPE_BASIC_DATA \
  { 0xEBD0A0A2, 0xB9E5, 0x4433, { 0x87, 0xC0, 0x68, 0xB6, 0xB7, 0x26, 0x99, 0xC7 } }

#define GPT_ENTRIES_MAX  1024
#define GPT_ENTRY_MAX    4096

STATIC
BOOLEAN
GptEntryIsUserdata (
  IN EFI_PARTITION_ENTRY  *Entry
  )
{
  STATIC CONST CHAR16  Name[] = L"userdata";
  UINTN                Index;

  for (Index = 0; Index < ARRAY_SIZE (Name) - 1; Index++) {
    if (Entry->PartitionName[Index] != Name[Index]) {
      return FALSE;
    }
  }

  return (BOOLEAN)(Entry->PartitionName[Index] == 0);
}

//
// Read and sanity-check one GPT header. Returns EFI_SUCCESS with the CRC
// field restored, so the caller can rewrite the header after editing.
//
STATIC
EFI_STATUS
GptReadHeader (
  IN  EFI_BLOCK_IO_PROTOCOL       *BlockIo,
  IN  EFI_LBA                      Lba,
  IN  BOOLEAN                      IsPrimary,
  OUT EFI_PARTITION_TABLE_HEADER  *Header
  )
{
  EFI_STATUS  Status;
  UINT32      Stored;
  UINTN       BlockSize;

  BlockSize = BlockIo->Media->BlockSize;
  Status    = BlockIo->ReadBlocks (BlockIo, BlockIo->Media->MediaId, Lba, BlockSize, Header);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if (Header->Header.Signature != EFI_PTAB_HEADER_ID) {
    return EFI_NOT_FOUND;
  }

  if ((Header->Header.HeaderSize < sizeof (EFI_PARTITION_TABLE_HEADER)) ||
      (Header->Header.HeaderSize > BlockSize) ||
      (Header->MyLBA != Lba) ||
      (Header->NumberOfPartitionEntries == 0) ||
      (Header->NumberOfPartitionEntries > GPT_ENTRIES_MAX) ||
      (Header->SizeOfPartitionEntry < sizeof (EFI_PARTITION_ENTRY)) ||
      (Header->SizeOfPartitionEntry > GPT_ENTRY_MAX))
  {
    return EFI_LOAD_ERROR;
  }

  Stored               = Header->Header.CRC32;
  Header->Header.CRC32 = 0;
  if (CalculateCrc32 (Header, Header->Header.HeaderSize) != Stored) {
    Header->Header.CRC32 = Stored;
    return EFI_CRC_ERROR;
  }

  Header->Header.CRC32 = Stored;

  if (!IsPrimary && (Header->MyLBA == 1)) {
    return EFI_LOAD_ERROR;
  }

  return EFI_SUCCESS;
}

//
// Point the userdata entry at Basic Data. Returns TRUE when the disk changed.
//
STATIC
BOOLEAN
GptSetUserdataBasicData (
  IN  EFI_BLOCK_IO_PROTOCOL       *BlockIo,
  IN  EFI_PARTITION_TABLE_HEADER  *Primary,
  OUT EFI_PARTITION_ENTRY        **EntriesOut,
  OUT UINTN                       *EntriesBytesOut,
  OUT UINT32                      *EntryIndexOut
  )
{
  EFI_PARTITION_TABLE_HEADER  *Backup;
  EFI_PARTITION_ENTRY         *Entries;
  EFI_PARTITION_ENTRY         *BackupEntries;
  EFI_PARTITION_ENTRY         *Entry;
  EFI_GUID                     BasicData = GPT_TYPE_BASIC_DATA;
  EFI_STATUS                   Status;
  UINTN                        BlockSize;
  UINTN                        EntriesBytes;
  UINTN                        ArrayBytes;
  UINT32                       Index;
  UINT32                       Crc;
  UINT32                       EntryIndex;

  *EntriesOut     = NULL;
  *EntriesBytesOut = 0;
  *EntryIndexOut  = 0;

  BlockSize    = BlockIo->Media->BlockSize;
  EntriesBytes = (UINTN)Primary->NumberOfPartitionEntries * Primary->SizeOfPartitionEntry;
  ArrayBytes   = ((EntriesBytes + BlockSize - 1) / BlockSize) * BlockSize;

  Entries = AllocatePool (ArrayBytes);
  if (Entries == NULL) {
    return FALSE;
  }

  ZeroMem (Entries, ArrayBytes);
  Status = BlockIo->ReadBlocks (BlockIo, BlockIo->Media->MediaId, Primary->PartitionEntryLBA, ArrayBytes, Entries);
  if (EFI_ERROR (Status)) {
    DbgPrintf ("[v139] entry array read failed %r\n", Status);
    FreePool (Entries);
    return FALSE;
  }

  if (CalculateCrc32 (Entries, EntriesBytes) != Primary->PartitionEntryArrayCRC32) {
    DbgPrintf ("[v139] entry array CRC mismatch, leaving GPT alone\n");
    FreePool (Entries);
    return FALSE;
  }

  EntryIndex = 0;
  Entry      = NULL;
  for (Index = 0; Index < Primary->NumberOfPartitionEntries; Index++) {
    EFI_PARTITION_ENTRY  *Candidate;

    Candidate = (EFI_PARTITION_ENTRY *)((UINT8 *)Entries + (UINTN)Index * Primary->SizeOfPartitionEntry);
    if (IsZeroGuid (&Candidate->PartitionTypeGUID)) {
      continue;
    }

    if (GptEntryIsUserdata (Candidate)) {
      Entry      = Candidate;
      EntryIndex = Index;
      break;
    }
  }

  if (Entry == NULL) {
    DbgPrintf ("[v139] no userdata entry\n");
    FreePool (Entries);
    return FALSE;
  }

  *EntriesOut      = Entries;
  *EntriesBytesOut = EntriesBytes;
  *EntryIndexOut   = EntryIndex;

  if (CompareGuid (&Entry->PartitionTypeGUID, &BasicData)) {
    DbgPrintf ("[v139] userdata already Basic Data\n");
    return FALSE;
  }

  DbgPrintf ("[v139] userdata LBA %lu..%lu -> Basic Data\n",
             (UINT64)Entry->StartingLBA, (UINT64)Entry->EndingLBA);
  CopyMem (&Entry->PartitionTypeGUID, &BasicData, sizeof (BasicData));

  Crc                       = CalculateCrc32 (Entries, EntriesBytes);
  Primary->PartitionEntryArrayCRC32 = Crc;
  Primary->Header.CRC32     = 0;
  Primary->Header.CRC32     = CalculateCrc32 (Primary, Primary->Header.HeaderSize);

  Status = BlockIo->WriteBlocks (BlockIo, BlockIo->Media->MediaId, 1, BlockSize, Primary);
  if (EFI_ERROR (Status)) {
    DbgPrintf ("[v139] primary header write failed %r\n", Status);
    return FALSE;
  }

  Status = BlockIo->WriteBlocks (BlockIo, BlockIo->Media->MediaId, Primary->PartitionEntryLBA, ArrayBytes, Entries);
  if (EFI_ERROR (Status)) {
    DbgPrintf ("[v139] primary entry write failed %r\n", Status);
    return FALSE;
  }

  //
  // Backup header + identical entry array, so a GPT-aware installer that
  // prefers the backup table sees the same layout.
  //
  Backup = AllocatePool (BlockSize);
  if (Backup == NULL) {
    BlockIo->FlushBlocks (BlockIo);
    return TRUE;
  }

  Status = GptReadHeader (BlockIo, Primary->AlternateLBA, FALSE, Backup);
  if (EFI_ERROR (Status)) {
    DbgPrintf ("[v139] backup header unreadable %r\n", Status);
    FreePool (Backup);
    BlockIo->FlushBlocks (BlockIo);
    return TRUE;
  }

  BackupEntries = AllocatePool (ArrayBytes);
  if (BackupEntries == NULL) {
    FreePool (Backup);
    BlockIo->FlushBlocks (BlockIo);
    return TRUE;
  }

  ZeroMem (BackupEntries, ArrayBytes);
  CopyMem (BackupEntries, Entries, EntriesBytes);
  Status = BlockIo->WriteBlocks (BlockIo, BlockIo->Media->MediaId, Backup->PartitionEntryLBA, ArrayBytes, BackupEntries);
  if (!EFI_ERROR (Status)) {
    Backup->PartitionEntryArrayCRC32 = Crc;
    Backup->Header.CRC32             = 0;
    Backup->Header.CRC32             = CalculateCrc32 (Backup, Backup->Header.HeaderSize);
    Status = BlockIo->WriteBlocks (BlockIo, BlockIo->Media->MediaId, Primary->AlternateLBA, BlockSize, Backup);
  }

  if (EFI_ERROR (Status)) {
    DbgPrintf ("[v139] backup write failed %r\n", Status);
  }

  FreePool (BackupEntries);
  FreePool (Backup);
  BlockIo->FlushBlocks (BlockIo);
  return TRUE;
}

STATIC
VOID
RetagUserdataPartition (
  VOID
  )
{
  EFI_STATUS                  Status;
  EFI_HANDLE                 *Handles;
  UINTN                       Count;
  UINTN                       Index;
  EFI_BLOCK_IO_PROTOCOL      *BlockIo;
  EFI_PARTITION_TABLE_HEADER *Header;
  EFI_PARTITION_ENTRY        *Entries;
  UINTN                       EntriesBytes;
  UINT32                      EntryIndex;
  BOOLEAN                     Changed;

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status)) {
    DbgPrintf ("[v139] no BlockIo handles\n");
    return;
  }

  Header = AllocatePool (4096);
  if (Header == NULL) {
    FreePool (Handles);
    return;
  }

  Changed = FALSE;

  for (Index = 0; Index < Count; Index++) {
    Status = gBS->HandleProtocol (Handles[Index], &gEfiBlockIoProtocolGuid, (VOID **)&BlockIo);
    if (EFI_ERROR (Status) || (BlockIo == NULL) || (BlockIo->Media == NULL)) {
      continue;
    }

    if (!BlockIo->Media->MediaPresent || (BlockIo->Media->BlockSize == 0) ||
        (BlockIo->Media->BlockSize > 4096) || BlockIo->Media->ReadOnly)
    {
      continue;
    }

    Status = GptReadHeader (BlockIo, 1, TRUE, Header);
    if (EFI_ERROR (Status)) {
      continue;
    }

    Entries    = NULL;
    Changed    = GptSetUserdataBasicData (BlockIo, Header, &Entries, &EntriesBytes, &EntryIndex);
    if (Entries != NULL) {
      FreePool (Entries);
    }

    break;
  }

  FreePool (Header);
  FreePool (Handles);

  if (!Changed) {
    DbgPrintf ("[v139] GPT unchanged\n");
  }
}

//
// v138 — enumerate the installed ACPI tables through the SDT protocol.
//
// v137 walked the RSDP/XSDT by hand and printed "no DSDT", which cannot be
// true: WinPE runs Windows Setup, and Windows refuses to boot without a DSDT.
// The manual walk evidently missed the table (Project Mu's AcpiTableDxe can
// seed its XSDT from an AcpiSiliconHob and copies that HOB's table signature,
// so the signature test was too strict). The SDT protocol lists every table
// the firmware actually installed, which is exactly what Windows will see.
//
// UFS0._STA returns 0x0F only when \_SB.STOR == 1; the AML ships the sentinel
// 0xABCABCAB and UpdateAcpiTables() replaces it at BDS entry. If no installed
// DSDT has STOR=1, Windows sees no UFS0 node and storufs's drvload fails with
// 0x80070103 before Setup can enumerate any disk.
//
STATIC
VOID
DumpAcpiDsdt (
  VOID
  )
{
  EFI_ACPI_SDT_PROTOCOL    *Sdt;
  EFI_ACPI_SDT_HEADER      *Table;
  EFI_ACPI_TABLE_VERSION    Version;
  UINTN                     TableKey;
  UINTN                     Index;
  UINTN                     Found;
  EFI_STATUS                Status;
  UINT8                    *Aml;
  UINTN                     Len;
  UINTN                     Off;
  UINT32                    Stor;
  BOOLEAN                   HasUfs;

  Status = gBS->LocateProtocol (&gEfiAcpiSdtProtocolGuid, NULL, (VOID **)&Sdt);
  if (EFI_ERROR (Status)) {
    DbgPrintf ("[v138] no ACPI SDT protocol (%r)\n", Status);
    return;
  }

  Found = 0;
  for (Index = 0; Index < 256; Index++) {
    Status = Sdt->GetAcpiTable (Index, &Table, &Version, &TableKey);
    if (EFI_ERROR (Status)) {
      break;
    }

    if (Table->Signature != SIGNATURE_32 ('D', 'S', 'D', 'T')) {
      continue;
    }

    Len  = Table->Length;
    Aml  = (UINT8 *)Table;
    Stor = 0;
    for (Off = 0; Off + 13 <= Len; Off++) {
      if ((Aml[Off] == 0x08) &&
          (Aml[Off + 1] == 'S') && (Aml[Off + 2] == 'T') &&
          (Aml[Off + 3] == 'O') && (Aml[Off + 4] == 'R') &&
          (Aml[Off + 5] == 0x0C)) {
        Stor = *(UINT32 *)(Aml + Off + 6);
        break;
      }
    }

    HasUfs = FALSE;
    for (Off = 0; Off + 8 <= Len; Off++) {
      if (CompareMem (Aml + Off, "QCOM24A5", 8) == 0) {
        HasUfs = TRUE;
        break;
      }
    }

    DbgPrintf ("[v138] D%lu len=0x%x STOR=0x%x UFS=%d\n",
               (UINT64)Found, (UINT32)Len, Stor, HasUfs ? 1 : 0);
    if (++Found >= 3) {
      break;
    }
  }

  if (Found == 0) {
    DbgPrintf ("[v138] no DSDT in %lu ACPI tables\n", (UINT64)Index);
  }
}

STATIC
VOID
DiagBootMemory (
  VOID
  )
{
  EFI_STATUS             Status;
  EFI_MEMORY_DESCRIPTOR  *Map;
  UINTN                  Size;
  UINTN                  MapKey;
  UINTN                  DescSize;
  UINT32                 DescVer;
  UINTN                  Count;
  UINTN                  Index;
  UINT64                 CurrentEl;
  UINT64                 Slot;
  UINT64                 Magic;
  UINT64                 WindowEnd;
  BOOLEAN                Found;
  UINT8                  ProbeBuffer[64];

  __asm__ __volatile__ ("mrs %0, CurrentEL" : "=r" (CurrentEl));
  DbgPrintf ("[v138] CurrentEL=%d\n", (UINT32)(CurrentEl >> 2));

  Magic = *(volatile UINT64 *)(UINTN)DTB_SLOT_ADDR;
  Slot  = *(volatile UINT64 *)(UINTN)(DTB_SLOT_ADDR + 8);
  DbgPrintf ("[v138] slot m=0x%lx x0=0x%lx\n", Magic, Slot);

  DumpAcpiDsdt ();

  RetagUserdataPartition ();

  Size   = sizeof (ProbeBuffer);
  Status = gBS->GetMemoryMap (&Size, (EFI_MEMORY_DESCRIPTOR *)ProbeBuffer, &MapKey, &DescSize, &DescVer);
  if (Status != EFI_BUFFER_TOO_SMALL) {
    DbgPrintf ("[v138] GetMemoryMap probe = %r\n", Status);
    return;
  }

  Size += 8 * DescSize;
  Map   = AllocatePool (Size);
  if (Map == NULL) {
    DbgPrintf ("[v138] no pool for the memory map\n");
    return;
  }

  Status = gBS->GetMemoryMap (&Size, Map, &MapKey, &DescSize, &DescVer);
  if (EFI_ERROR (Status)) {
    DbgPrintf ("[v138] GetMemoryMap = %r\n", Status);
    FreePool (Map);
    return;
  }

  Count = Size / DescSize;

  //
  // v181 — cache the map for the diagnostic readers (MappedWindowEnd /
  // DtbWindowEnd / ScanForDtb / DumpXblLog). Not freed: it is a few pages of
  // pool that the diagnostic path keeps as its safety net for this boot.
  //
  mV138Map      = Map;
  mV138MapCount = Count;
  mV138MapDescSz = DescSize;

  {
    UINT64  ConvTotal;
    UINT64  Largest;
    UINT64  LargestBase;

    ConvTotal   = 0;
    Largest     = 0;
    LargestBase = 0;

    for (Index = 0; Index < Count; Index++) {
      EFI_MEMORY_DESCRIPTOR  *Desc;
      UINT64                  Len;

      Desc = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)Map + Index * DescSize);
      if (Desc->Type != EfiConventionalMemory) {
        continue;
      }

      Len        = Desc->NumberOfPages << EFI_PAGE_SHIFT;
      ConvTotal += Len;
      if (Len > Largest) {
        Largest     = Len;
        LargestBase = Desc->PhysicalStart;
      }
    }

    DbgPrintf ("[v138] Conv total %lu MB, largest %lu MB at 0x%lx\n",
               ConvTotal >> 20, Largest >> 20, LargestBase);
  }

  //
  // v181 — Map is NOT freed here: it is cached in mV138Map as the safety net
  // for every v138 diagnostic read below (DTB parse, FDT scan, XBL log).
  //

  //
  // Prefer the pointer ABL actually passed. Only dereference it when the
  // whole FDT (header + totalsize) lies inside a window this map declares.
  //
  Found = FALSE;
  if (Magic == DTB_SLOT_MAGIC) {
    WindowEnd = DtbWindowEnd (Slot);
    if (WindowEnd != 0) {
      Found = DumpDtbMemory ((CONST UINT8 *)(UINTN)Slot, WindowEnd, FALSE);
    } else {
      DbgPrintf ("[v138] x0 not in a mapped window; skipped\n");
    }
  } else {
    DbgPrintf ("[v138] no BootShim slot; scanning\n");
  }

  if (!Found) {
    ScanForDtb ();
  }

  DumpXblLog ();
}


VOID
EFIAPI
PlatformBootManagerAfterConsole ()
{
  EFI_STATUS                    Status      = EFI_SUCCESS;
  EFI_GRAPHICS_OUTPUT_PROTOCOL *GopProtocol = NULL;

  //
  // v105: first thing in the function, before anything can block.
  //
  // v104 put its ConOut dump at the END of this function and not one of its
  // lines appeared on the panel, even though BdsDxe.efi on disk demonstrably
  // contains the string. That means the dump was never REACHED, so something
  // between here and there does not return -- not that ConOut is dead (DEBUG()
  // does not go through ConOut at all).
  //
  // Reporting on entry, and again after each step, localises the stall
  // instead of leaving it to the next guess.
  //
  DbgPrintf ("[v105] AfterConsole entered\n");

  //
  // v148: rotate the previous boot's log before this boot writes anything.
  //
  // The run worth reading is almost always the one that wedged, so its log has
  // to survive into the next boot. Doing it here (rather than after the run)
  // also means the rotation itself cannot be what fails when the harness
  // wedges the machine.
  //
  BootLogRotate ();

  //
  // v166: the harness state machine. mClockDxeArmed is resolved ONCE, before
  // any of the diagnostic work below, because the armed/idle banner is the
  // first thing the operator needs to see and because several steps further
  // down change behaviour based on it.
  //
  mClockDxeArmed = ClockDxeArmed ();
  PanelMark (0, mClockDxeArmed ? "[bds] clockdxe ARMED" : "[bds] clockdxe idle", 1500);

  // v111: report the PMIC dispatch chain before anything else touches it.
  ProbePmicChain ();

  //
  // v113: bring the USB host stack up HERE, not in UnableToBoot.
  //
  // This is the functional change of the round: a keyboard has to be
  // enumerated and bound to UsbKbDxe *before* BDS builds the boot menu, or the
  // menu is just as unresponsive as it was with no button driver at all.
  // UnableToBoot runs only after every boot option has already failed, which
  // is far too late to be useful for menu input.
  //
  BringUpUsbHost ();

  //
  // v115: attach the button device (and any USB keyboard that just appeared)
  // to the console. This has to come after both the probe and the USB
  // bring-up, because that is when every input device exists.
  //
  BindButtonsToConsole ();

  //
  // v121: last resort -- run the button driver ourselves so its handle is
  // ours to keep. See the function comment for why a re-run is not a repeat
  // of v119.
  //
  // v122: DISABLED. The v121 photo shows why it cannot work:
  //
  //     [v121] FV[1] StartImage = Not Found handle=A1294218
  //     [v121] FV[1] ConnectController = Invalid Parameter
  //
  // CoreStartImage does this when an entry point returns an error:
  //
  //     if (EFI_ERROR (Image->Status) || Type == EFI_IMAGE_SUBSYSTEM_EFI_APPLICATION) {
  //       CoreUnloadAndCloseImage (Image, TRUE);     // handle and protocols destroyed
  //     }
  //
  // so a second start is guaranteed to fail (its InstallMultipleProtocolInterfaces
  // hits a handle that already carries the protocols from the first run) and
  // the unload then takes the protocols with it. Starting it again can only
  // make things worse, never better.
  //
  // The v120 boot, which did NOT start the image a second time, is the correct
  // experiment: ConIn is right, the driver runs at its natural APRIORI slot,
  // and everything is decided by ConPlatform.
  //

  //
  // Report the input population one last time, after every attempt above.
  //
  {
    EFI_HANDLE  *StiHandles;
    UINTN        StiCount;
    UINTN        StiIndex;

    StiHandles = NULL;
    StiCount   = 0;
    if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleTextInProtocolGuid, NULL, &StiCount, &StiHandles))) {
      DbgPrintf ("[v121] final STI count: %d\n", (UINT32)StiCount);
      for (StiIndex = 0; StiIndex < StiCount; StiIndex++) {
        EFI_DEVICE_PATH_PROTOCOL  *StiPath;
        CHAR16                    *StiText;
        CHAR8                      StiAscii[160];

        StiPath = DevicePathFromHandle (StiHandles[StiIndex]);
        StiText = (StiPath != NULL) ? ConvertDevicePathToText (StiPath, FALSE, FALSE) : NULL;
        if (StiText != NULL) {
          UnicodeStrToAsciiStrS (StiText, StiAscii, sizeof (StiAscii));
          FreePool (StiText);
        } else {
          StiAscii[0] = '\0';
        }

        DbgPrintf ("[v121]   [%d] %p %a\n", (UINT32)StiIndex, StiHandles[StiIndex], StiAscii);
      }

      FreePool (StiHandles);
    }

    //
    // v122: the decisive count.
    //
    // ConPlatformTextInDriverBindingStart installs gEfiConsoleInDeviceGuid on
    // a device ONLY when that device's path is already in the ConIn variable;
    // otherwise it calls CloseProtocol(SimpleTextIn) and the device is gone.
    // So counting ConsoleInDeviceGuid handles answers "does ConSplitter have
    // anything to poll" directly -- unlike the SimpleTextIn count, which also
    // counts devices that were rejected.
    //
    {
      EFI_HANDLE  *InDevHandles;
      UINTN        InDevCount;

      InDevHandles = NULL;
      InDevCount   = 0;
      if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiConsoleInDeviceGuid, NULL, &InDevCount, &InDevHandles))) {
        DbgPrintf ("[v122] ConsoleInDevice handles: %d\n", (UINT32)InDevCount);
        for (StiIndex = 0; StiIndex < InDevCount; StiIndex++) {
          EFI_DEVICE_PATH_PROTOCOL  *Path;
          CHAR16                    *Text;
          CHAR8                      Ascii[160];

          Path = DevicePathFromHandle (InDevHandles[StiIndex]);
          Text = (Path != NULL) ? ConvertDevicePathToText (Path, FALSE, FALSE) : NULL;
          if (Text != NULL) {
            UnicodeStrToAsciiStrS (Text, Ascii, sizeof (Ascii));
            FreePool (Text);
          } else {
            Ascii[0] = '\0';
          }

          DbgPrintf ("[v122]   [%d] %p %a\n", (UINT32)StiIndex, InDevHandles[StiIndex], Ascii);
        }

        FreePool (InDevHandles);
      } else {
        DbgPrintf ("[v122] ConsoleInDevice handles: none (%r)\n", EFI_NOT_FOUND);
      }
    }
  }

  //
  // v124: the 20s diagnostic hold is gone.
  //
  // v117 moved it here (the end of AfterConsole) so one photo captured every
  // probe line plus the USB/button results. With input working that purpose
  // is served, and the hold only delayed the menu by 20 seconds.
  //

  // Post Setup GOP
  PostGopSetup (&GopProtocol);
  DbgPrintf ("[v105] PostGopSetup done, gop=%p\n", GopProtocol);

  // Display Boot Logo
  Status = DisplayBootGraphic (BG_SYSTEM_LOGO);
  DbgPrintf ("[v105] DisplayBootGraphic = %r\n", Status);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "%a: Failed to Display Boot Logo! Status = %r\n", __FUNCTION__, Status));
  }

  //
  // v133: DRAM self-test of the v130 spans, printed where one photo of the boot
  // screen captures it (see the function comment).
  //
  DiagBootMemory ();

  // Register Key Callback
  Status = RegisterKeyCallback ((EFI_DEVICE_PATH_PROTOCOL *)&KeypadDevicePath);
  DbgPrintf ("[v105] RegisterKeyCallback = %r\n", Status);
  if (!EFI_ERROR (Status) && GopProtocol != NULL) {
    // Set Screen Resolution
    UINT32 ScreenWidth  = GopProtocol->Mode->Info->HorizontalResolution;
    UINT32 ScreenHeight = GopProtocol->Mode->Info->VerticalResolution;

    // Set Combo Message Position
    XPos = (ScreenWidth - AsciiStrLen (ComboMessage) * EFI_GLYPH_WIDTH) / 2;
    YPos = ScreenHeight * 48 / 50;
  }

  //
  // v104: report what ConOut actually is, instead of guessing again.
  //
  // Three rounds of theory have failed to explain why BootManagerMenuApp runs
  // (>>> START, and it calls ReadKeyStroke, which is what triggers the
  // "[Bds] Connect ConIn failed" line) but paints nothing. The candidates are:
  //
  //   a) gST->ConOut is ConSplitter's virtual handle with zero TextOut
  //      instances registered, so OutputString/ClearScreen are no-ops;
  //   b) gST->ConOut is a real TextOut but its mode is 80x25, so the menu's
  //      box/coordinates land off-screen or get rejected by its own bounds
  //      check in PrintAt (which does not check QueryMode's status);
  //   c) QueryMode fails and leaves the caller's width/rows uninitialised.
  //
  // Printing the pointer, the mode count, and the QueryMode result separates
  // all three at once. This goes through DEBUG(), so it reaches the panel even
  // when ConOut is dead -- which is the whole reason it is trustworthy here.
  //
  {
    UINTN  Cols;
    UINTN  Rows;
    UINTN  Mode;
    EFI_STATUS  QStatus;

    Cols = 0;
    Rows = 0;
    Mode = (gST->ConOut != NULL && gST->ConOut->Mode != NULL) ? gST->ConOut->Mode->Mode : 0xFFFF;

    if (gST->ConOut != NULL) {
      QStatus = gST->ConOut->QueryMode (gST->ConOut, Mode, &Cols, &Rows);
    } else {
      QStatus = EFI_NOT_READY;
    }

    DbgPrintf ("[v104] ConOut=%p Mode=%d MaxMode=%d Query=%r -> %dx%d\n",
               gST->ConOut,
               (UINT32)Mode,
               (UINT32)((gST->ConOut != NULL && gST->ConOut->Mode != NULL) ? gST->ConOut->Mode->MaxMode : 0),
               QStatus,
               (UINT32)Cols,
               (UINT32)Rows);

    DbgPrintf ("[v104] ConIn=%p cursor=[%d,%d] attr=0x%x\n",
               gST->ConIn,
               (INT32)((gST->ConOut != NULL && gST->ConOut->Mode != NULL) ? gST->ConOut->Mode->CursorColumn : -1),
               (INT32)((gST->ConOut != NULL && gST->ConOut->Mode != NULL) ? gST->ConOut->Mode->CursorRow : -1),
               (UINT32)((gST->ConOut != NULL && gST->ConOut->Mode != NULL) ? gST->ConOut->Mode->Attribute : 0));
  }

  //
  // v166: bring ClockDxe up HERE, immediately before the panel is handed over.
  //
  // Two constraints fix this position:
  //
  //  - after PostGopSetup, because PanelMark needs a live GOP and this is the
  //    first point where one is guaranteed;
  //  - before FrameBufferSerialPortRelease, so that if the driver wedges, the
  //    marks it left behind are already on the panel and DEBUG() still works
  //    for anything that does return.
  //
  // v167 note on ordering: an earlier round flushed the boot log before
  // StartImage. That made every wedge look like it happened earlier than it
  // did, because the FAT write is what hangs on some volumes. Removed.
  //
  StartClockDxe ();

  //
  // v106: hand the panel over to GraphicsConsoleDxe.
  //
  // Up to here the visible log has come from FrameBufferSerialPortLib painting
  // DEBUG() straight into the framebuffer. ConOut is now fully live (the v104
  // probe above confirmed a real TextOut with a working QueryMode), so from
  // this point the console owns the panel and this library must stop drawing --
  // otherwise both renderers paint and the log comes out in two fonts again.
  //
  // This has to happen AFTER the probe, because the probe is DEBUG() output and
  // the whole point is that it is still visible.
  //
  FrameBufferSerialPortRelease ();
  DEBUG ((EFI_D_ERROR, "[v106] framebuffer released, ConOut owns the panel\n"));

  // Execute Secondary After Console
  DeviceBootManagerAfterConsole ();

  // v170: console path is up -- everything logged so far goes to ramoops, and
  // every later DEBUG line mirrors live.
  RamoopsFlushConsoleLog ();
  RamoopsWriteStageToLogdump ();
}

VOID
EFIAPI
PlatformBootManagerOnDemandConInConnect ()
{
  // Execute Secondary On Demand
  DeviceBootManagerOnDemandConInConnect ();
}

VOID
EFIAPI
PlatformBootManagerProcessBootCompletion (OUT EFI_BOOT_MANAGER_LOAD_OPTION *BootOption)
{
  return;
}

VOID
EFIAPI
PlatformBootManagerPriorityBoot (IN OUT UINT16 **BootNext)
{
  EFI_STATUS                   Status;
  EFI_BOOT_MANAGER_LOAD_OPTION LoadOption;
  BOOLEAN                      BootManagerFlag;

  // Unregister Key Callback
  UnregisterKeyCallback ();

  // Get Boot Manager Flag
  BootManagerFlag = EnterBootManager ();
  if (BootManagerFlag == FALSE) {
    return;
  }

  // Get Boot Manager Load Option
  Status = MsBootOptionsLibGetBootManagerMenu (&LoadOption, NULL);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "%a: Failed to get Boot Manager Load Option! Status = %r", __FUNCTION__, Status));
    return;
  }

  // Execute Boot Manager Load Option
  EfiBootManagerBoot           (&LoadOption);
  EfiBootManagerFreeLoadOption (&LoadOption);
}

VOID
EFIAPI
PlatformBootManagerWaitCallback (IN UINT16 TimeoutRemain)
{
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL Color;

  // Verify Combo Message Position
  if (XPos == 0 && YPos == 0) {
    return;
  }

  // Get Timeout Time
  UINT16 Timeout = PcdGet16 (PcdPlatformBootTimeOut);

  // Check Remaining Timeout
  if (TimeoutRemain == Timeout || TimeoutRemain == 0) {
    // Set Draw Color
    UINT8 DrawColor = (TimeoutRemain == Timeout) ? 0xFF : 0x00;

    // Set GOP Draw Color
    Color.Red = Color.Green = Color.Blue = DrawColor;

    // Print Combo Message
    AsciiPrintXY (XPos, YPos, &Color, NULL, ComboMessage);
  }
}

//
// rm x2202 v94: start the USB host stack, then let it settle.
//
// PcdConInConnectOnDemand = TRUE means BDS never calls
// EfiBootManagerConnectAllDefaultConsoles, so on v93 none of the USB drivers
// were ever connected and a plugged-in stick was invisible. XhciPciEmulation
// publishes its PciRootBridgeIo only after UsbInitDxe has published the USB
// Config protocol, and the controller then needs real time to finish port
// enumeration before UsbBus/UsbMassStorage can bind. Two passes with a stall
// in between is the cheap way to cover both: the first ConnectAll starts the
// controller, the stall gives it time, the second pass picks up whatever
// appeared (bus, mass storage, then BlockIo on top of it).
//
//
// rm x2202 v113: USB HID input is the only input path left.
//
// The PMIC chain cannot be reached on this device. ButtonsDxe needs
// PMIC-GPIO + PMIC-SDAM, both published by PmicDxe, which needs the SPMI
// protocol plus AE37B942; that GUID appears in 20 drivers' depex files and is
// published by none of them -- not even by ScmDxeLA/TzDxeLA/ShmBridgeDxeLA.
// v111's runtime probe was built to answer this directly.
//
// So the boot menu needs a keyboard, not a button driver. Everything required
// for that is already in the build (XhciDxe, UsbBusDxe, UsbKbDxe), and v94's
// bring-up experiment was only ever abandoned because ConnectAll starved the
// heap -- a problem v101 fixed by cutting FatPkg's per-volume cache from
// 4608KB to 640KB. With that fixed the original objection no longer holds.
//
// The function is kept as a single ConnectAll pass plus a settle stall rather
// than the v94 two-pass version: the second pass was only there to catch
// devices that appeared late, and it is also what multiplied the FAT cache
// allocations across every newly found volume.
//
STATIC
VOID
BringUpUsbHost (
  VOID
  )
{
  DbgPrintf ("[v113] USB host bring-up\n");
  EfiBootManagerConnectAll ();

  //
  // xHCI resets its ports and enumerates attached devices asynchronously; the
  // stall is what lets UsbBusDxe/UsbKbDxe bind before BDS builds the menu.
  //
  gBS->Stall (3000000);
  DbgPrintf ("[v113] USB host bring-up done\n");
}

//
// rm x2202 v95: report what the DXE allocator actually has left.
//
// v94 tried to start the USB stack and produced, instead of a USB device:
//
//     AllocatePoolPages: failed to allocate 1153 pages
//
// 1153 pages is 4.5MB. The memory map hands the allocator two Conventional
// windows -- "DXE Heap" 52MB and "Kernel" 28.5MB -- so ~80MB should be
// available and a 4.5MB request should be trivial. It is not, which means the
// number that matters is not total Conventional memory but the largest
// CONTIGUOUS free run, and something upstream of my reasoning has eaten it.
//
// Rather than guess again (the last two rounds both guessed wrong), print the
// real UEFI memory map and let the panel say where the memory went. Entries
// are summarised by type; the top few Conventional runs are printed with
// their sizes so a fragmentation story is immediately visible or refuted.
//
STATIC CONST CHAR8 *
MemoryTypeName (
  IN EFI_MEMORY_TYPE Type
  )
{
  switch (Type) {
    case EfiReservedMemoryType:      return "Reserved";
    case EfiLoaderCode:              return "LoaderCode";
    case EfiLoaderData:              return "LoaderData";
    case EfiBootServicesCode:        return "BsCode";
    case EfiBootServicesData:        return "BsData";
    case EfiRuntimeServicesCode:     return "RtCode";
    case EfiRuntimeServicesData:     return "RtData";
    case EfiConventionalMemory:      return "Conv";
    case EfiUnusableMemory:          return "Unusable";
    case EfiACPIReclaimMemory:       return "ACPIRecl";
    case EfiACPIMemoryNVS:           return "ACPI_NVS";
    case EfiMemoryMappedIO:          return "MMIO";
    case EfiMemoryMappedIOPortSpace: return "MMIO_Port";
    case EfiPalCode:                 return "PalCode";
    case EfiPersistentMemory:        return "Persistent";
    default:                         return "Other";
  }
}

STATIC
VOID
DumpMemoryMap (
  VOID
  )
{
  EFI_STATUS             Status;
  EFI_MEMORY_DESCRIPTOR  *Map;
  UINTN                  MapSize;
  UINTN                  MapKey;
  UINTN                  DescriptorSize;
  UINT32                 DescriptorVersion;
  UINTN                  EntryCount;
  UINTN                  Index;
  UINT64                 ConvTotal;
  UINT64                 LargestConv;
  UINTN                  LargestConvBase;

  MapSize = 0;
  Status  = gBS->GetMemoryMap (&MapSize, NULL, &MapKey, &DescriptorSize, &DescriptorVersion);
  if (Status != EFI_BUFFER_TOO_SMALL || MapSize == 0) {
    DbgPrintf ("MemMap   : unavailable (%r)\n", Status);
    return;
  }

  //
  // GetMemoryMap may need more room than the probe reported because our own
  // AllocatePool adds an entry; over-allocate generously and retry once.
  //
  MapSize += 8 * 1024;
  Map      = AllocatePool (MapSize);
  if (Map == NULL) {
    DbgPrintf ("MemMap   : AllocatePool(%d) failed\n", (UINT32)MapSize);
    return;
  }

  Status = gBS->GetMemoryMap (&MapSize, Map, &MapKey, &DescriptorSize, &DescriptorVersion);
  if (EFI_ERROR (Status)) {
    DbgPrintf ("MemMap   : GetMemoryMap failed (%r)\n", Status);
    FreePool (Map);
    return;
  }

  EntryCount = MapSize / DescriptorSize;
  ConvTotal  = 0;
  LargestConv = 0;
  LargestConvBase = 0;

  DbgPrintf ("\n=== UEFI memory map (%d entries) ===\n", (UINT32)EntryCount);
  for (Index = 0; Index < EntryCount; Index++) {
    EFI_MEMORY_DESCRIPTOR *Desc;

    Desc = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)Map + Index * DescriptorSize);
    if (Desc->Type == EfiConventionalMemory) {
      ConvTotal += Desc->NumberOfPages;
      if (Desc->NumberOfPages > LargestConv) {
        LargestConv     = Desc->NumberOfPages;
        LargestConvBase = (UINTN)Desc->PhysicalStart;
      }
    }
  }

  DbgPrintf ("Conv total : %d MB in %d-page largest run\n",
         (UINT32)(EFI_PAGES_TO_SIZE (ConvTotal) / (1024 * 1024)),
         (UINT32)LargestConv);
  if (LargestConv != 0) {
    DbgPrintf ("Largest run: 0x%lx (%d MB)\n",
           (UINT64)LargestConvBase,
           (UINT32)(EFI_PAGES_TO_SIZE (LargestConv) / (1024 * 1024)));
  }

  //
  // Per-type totals: shows at a glance what the ~80MB of DRAM went to, which
  // is the question a single failed 4.5MB allocation really asks.
  //
  DbgPrintf ("\n--- memory by type ---\n");
  for (Index = 0; Index < EntryCount; Index++) {
    EFI_MEMORY_DESCRIPTOR *Desc;
    UINT64                TypeTotal;
    UINTN                 Scan;

    Desc = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)Map + Index * DescriptorSize);

    //
    // Only report the first occurrence of each type.
    //
    for (Scan = 0; Scan < Index; Scan++) {
      EFI_MEMORY_DESCRIPTOR *Prev;
      Prev = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)Map + Scan * DescriptorSize);
      if (Prev->Type == Desc->Type) {
        break;
      }
    }
    if (Scan != Index) {
      continue;
    }

    TypeTotal = 0;
    for (Scan = 0; Scan < EntryCount; Scan++) {
      EFI_MEMORY_DESCRIPTOR *Any;
      Any = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)Map + Scan * DescriptorSize);
      if (Any->Type == Desc->Type) {
        TypeTotal += Any->NumberOfPages;
      }
    }

    DbgPrintf ("  %-11a %d MB\n", MemoryTypeName (Desc->Type),
           (UINT32)(EFI_PAGES_TO_SIZE (TypeTotal) / (1024 * 1024)));
  }

  //
  // Print every Conventional run: that is what FindFreePages has to work with,
  // and a handful of small ones is the fragmentation case.
  //
  for (Index = 0; Index < EntryCount; Index++) {
    EFI_MEMORY_DESCRIPTOR *Desc;

    Desc = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)Map + Index * DescriptorSize);
    if (Desc->Type != EfiConventionalMemory) {
      continue;
    }
    DbgPrintf ("  Conv 0x%011lx +%d page(s) (%d KB)\n",
           (UINT64)Desc->PhysicalStart,
           (UINT32)Desc->NumberOfPages,
           (UINT32)(EFI_PAGES_TO_SIZE (Desc->NumberOfPages) / 1024));
  }

  FreePool (Map);
}

//
// rm x2202 v96: identify WHICH partition each HD() volume is.
//
// v93 listed the FAT volumes as HD(1), HD(9), HD(24), HD(33) and showed BDS
// trying to open \EFI\BOOT\BOOTAA64.EFI on two of them. None of those numbers
// says which Android partition they are, and the next step destroys data --
// so the HARDDRIVE_DEVICE_PATH node is read directly instead of guessed from.
// It carries the GPT partition number, the starting LBA and the size, and
// FileSystemInfo gives the volume label. Together those pin each volume to a
// specific block range on the UFS, which is what the Android partition table
// (device-facts/partitions.txt) can be matched against.
//
STATIC CONST CHAR8 *
PartitionTypeName (
  IN UINT8 Type
  )
{
  switch (Type) {
    case 0x01: return "MBR_FAT12";
    case 0x04: return "MBR_FAT16<32M";
    case 0x06: return "MBR_FAT16";
    case 0x0B: return "MBR_FAT32";
    case 0x0C: return "MBR_FAT32LBA";
    case 0x0E: return "MBR_FAT16LBA";
    case 0xEF: return "MBR_EFI";
    case 0xEE: return "MBR_GPT";
    default:   return "MBR_other";
  }
}

STATIC
VOID
DumpPartitionDetail (
  VOID
  )
{
  EFI_STATUS                       Status;
  EFI_HANDLE                       *Handles;
  UINTN                            HandleCount;
  UINTN                            Index;
  VOID                             *Instance;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Fs;

  DbgPrintf ("\n=== volume -> partition mapping ===\n");

  Handles = NULL;
  Status  = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &HandleCount, &Handles);
  if (EFI_ERROR (Status)) {
    DbgPrintf ("volumes  : none (%r)\n", Status);
    return;
  }

  for (Index = 0; Index < HandleCount; Index++) {
    EFI_DEVICE_PATH_PROTOCOL  *Node;
    HARDDRIVE_DEVICE_PATH     *Hd;
    EFI_FILE_PROTOCOL         *Root;
    CHAR16                     Label[32];

    Status = gBS->HandleProtocol (Handles[Index], &gEfiSimpleFileSystemProtocolGuid, &Instance);
    if (EFI_ERROR (Status)) {
      continue;
    }
    Fs = (EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *)Instance;

    //
    // Walk to the last HARDDRIVE_DEVICE_PATH node: that is the partition this
    // volume lives on.
    //
    Hd   = NULL;
    Node = DevicePathFromHandle (Handles[Index]);
    while (Node != NULL && !IsDevicePathEnd (Node)) {
      if ((DevicePathType (Node) == MEDIA_DEVICE_PATH) &&
          (DevicePathSubType (Node) == MEDIA_HARDDRIVE_DP))
      {
        Hd = (HARDDRIVE_DEVICE_PATH *)Node;
      }
      Node = NextDevicePathNode (Node);
    }

    if (Hd == NULL) {
      DbgPrintf ("[%d] <not a harddrive node>\n", (UINT32)Index);
      continue;
    }

    //
    // Volume label, when the filesystem driver exposes one. Absent is fine:
    // the HD() numbers and the LBA range are what identify the partition.
    //
    Label[0] = L'\0';
    Root     = NULL;
    if (!EFI_ERROR (Fs->OpenVolume (Fs, &Root)) && (Root != NULL)) {
      EFI_FILE_SYSTEM_INFO  *Info;
      UINTN                  InfoSize;

      Info = AllocatePool (sizeof (EFI_FILE_SYSTEM_INFO) + 512);
      if (Info != NULL) {
        InfoSize = sizeof (EFI_FILE_SYSTEM_INFO) + 512;
        if (!EFI_ERROR (Root->GetInfo (Root, &gEfiFileSystemInfoGuid, &InfoSize, Info))) {
          StrnCpyS (Label, ARRAY_SIZE (Label), Info->VolumeLabel, ARRAY_SIZE (Label) - 1);
        }
        FreePool (Info);
      }
      Root->Close (Root);
    }

    //
    // These go through DEBUG(), whose formatter is ASCII: a CHAR16* handed to
    // %s would print as mojibake. The volume label is the only wide string
    // here, and it is short, so it is narrowed into a scratch buffer.
    //
    {
      CHAR8  NarrowLabel[32];
      UINTN  LabelIdx;

      for (LabelIdx = 0; (LabelIdx < ARRAY_SIZE (NarrowLabel) - 1) && (Label[LabelIdx] != L'\0'); LabelIdx++) {
        NarrowLabel[LabelIdx] = (CHAR8)((Label[LabelIdx] < 0x80) ? Label[LabelIdx] : '?');
      }

      NarrowLabel[LabelIdx] = '\0';

      DbgPrintf ("[%d] HD(%d) startLBA=0x%lx size=%d MB  sig=%08x  label=\"%a\"  mbrType=%d(%a)\n",
                 (UINT32)Index,
                 (UINT32)Hd->PartitionNumber,
                 (UINT64)Hd->PartitionStart,
                 (UINT32)(DivU64x32 (((UINT64)Hd->PartitionSize << 9), 1024 * 1024)),
                 Hd->Signature[0] | (Hd->Signature[1] << 8) | (Hd->Signature[2] << 16) | (Hd->Signature[3] << 24),
                 NarrowLabel,
                 (UINT32)Hd->MBRType,
                 PartitionTypeName (Hd->MBRType)
                 );
    }
  }

  FreePool (Handles);
  DbgPrintf ("=== end mapping ===\n");
}

//
// rm x2202 v99: read the GPT itself.
//
// The v96 dump above answers "which partition is HD(n)?" but only for volumes
// that mounted, because it has to start from a SimpleFileSystem handle. That
// silently excludes the one partition we actually care about: userdata is
// f2fs, EnhancedFat refuses it, so no volume is ever published for it and it
// can never appear in that list no matter how long the loop runs.
//
// v98's photo confirmed the shape of the gap -- the sweep stopped at HD(57)
// LOGFS, 1MB, and nothing anywhere near 113.9GB showed up. So instead of
// asking the filesystem drivers what exists, ask the block device. The GPT is
// on LBA 1 of the whole-disk handle and lists every partition on the disk,
// mounted or not.
//
// Read-only: ReadBlocks() is called with the caller's buffer, nothing is
// written back, and the handles are released.
//
STATIC
VOID
DumpGpt (
  VOID
  )
{
  EFI_STATUS                  Status;
  EFI_HANDLE                  *Handles;
  UINTN                       HandleCount;
  UINTN                       Index;
  VOID                        *Instance;
  EFI_PARTITION_TABLE_HEADER  *GptHeader;
  EFI_PARTITION_ENTRY         *Entries;
  UINT64                       EntriesBytes;
  UINTN                        EntryIndex;

  DbgPrintf ("\n=== raw GPT (all partitions, mounted or not) ===\n");

  Handles = NULL;
  Status  = gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &HandleCount, &Handles);
  if (EFI_ERROR (Status)) {
    DbgPrintf ("BlockIo : none (%r)\n", Status);
    return;
  }

  for (Index = 0; Index < HandleCount; Index++) {
    EFI_BLOCK_IO_PROTOCOL     *BlockIo;
    EFI_DEVICE_PATH_PROTOCOL  *Node;
    BOOLEAN                    IsWholeDisk;

    Status = gBS->HandleProtocol (Handles[Index], &gEfiBlockIoProtocolGuid, &Instance);
    if (EFI_ERROR (Status)) {
      continue;
    }
    BlockIo = (EFI_BLOCK_IO_PROTOCOL *)Instance;

    //
    // A partition handle carries a HARDDRIVE_DEVICE_PATH; the whole disk does
    // not. PartitionDxe publishes one BlockIo per partition ON TOP of the
    // parent's, so without this check the GPT would be read N times, once
    // through each partition's view of the same bytes.
    //
    IsWholeDisk = TRUE;
    Node        = DevicePathFromHandle (Handles[Index]);
    while (Node != NULL && !IsDevicePathEnd (Node)) {
      if ((DevicePathType (Node) == MEDIA_DEVICE_PATH) &&
          (DevicePathSubType (Node) == MEDIA_HARDDRIVE_DP))
      {
        IsWholeDisk = FALSE;
        break;
      }
      Node = NextDevicePathNode (Node);
    }

    if (!IsWholeDisk) {
      continue;
    }

    if ((BlockIo->Media == NULL) || !BlockIo->Media->MediaPresent ||
        (BlockIo->Media->BlockSize < 512) || (BlockIo->Media->LastBlock < 2))
    {
      continue;
    }

    DbgPrintf ("-- disk [%d] blocks=%lx size=%d MB --\n",
               (UINT32)Index,
               (UINT64)BlockIo->Media->LastBlock,
               (UINT32)DivU64x32 ((BlockIo->Media->LastBlock + 1) * BlockIo->Media->BlockSize, 1024 * 1024));

    GptHeader = AllocatePool (BlockIo->Media->BlockSize);
    if (GptHeader == NULL) {
      DbgPrintf ("   <no memory for GPT header>\n");
      continue;
    }

    Status = BlockIo->ReadBlocks (
                       BlockIo,
                       BlockIo->Media->MediaId,
                       1,
                       BlockIo->Media->BlockSize,
                       GptHeader
                       );
    if (EFI_ERROR (Status) || (GptHeader->Header.Signature != EFI_PTAB_HEADER_ID)) {
      DbgPrintf ("   no GPT here (sig=%lx status=%r)\n", GptHeader->Header.Signature, Status);
      FreePool (GptHeader);
      continue;
    }

    DbgPrintf ("   gpt: entries@LBA 0x%lx count=%d esize=%d blkSize=%d\n",
               (UINT64)GptHeader->PartitionEntryLBA,
               (UINT32)GptHeader->NumberOfPartitionEntries,
               (UINT32)GptHeader->SizeOfPartitionEntry,
               (UINT32)BlockIo->Media->BlockSize);

    //
    // v100: BufferSize is in BYTES, not blocks. v99 divided the byte count by
    // the block size and handed the block COUNT to ReadBlocks, so a 4096-byte
    // entry array became BufferSize = 8 -- not a multiple of any real block
    // size -- and every disk answered EFI_BAD_BUFFER_SIZE. The GPT header read
    // survived only because its block count happened to be 1.
    //
    // Also note the buffer has to be the rounded-up size: ReadBlocks transfers
    // whole blocks, so a 4096-byte allocation read with a 512-byte block size
    // is exact, but with a 64KB block size the transfer would run past the end
    // of the pool allocation.
    //
    EntriesBytes = (UINT64)GptHeader->NumberOfPartitionEntries * GptHeader->SizeOfPartitionEntry;
    EntriesBytes = ALIGN_VALUE (EntriesBytes, (UINT64)BlockIo->Media->BlockSize);

    if ((EntriesBytes == 0) || (EntriesBytes > (64 * 1024 * 1024))) {
      DbgPrintf ("   <implausible entry array, stopping>\n");
      FreePool (GptHeader);
      continue;
    }

    Entries = AllocatePool ((UINTN)EntriesBytes);
    if (Entries == NULL) {
      DbgPrintf ("   <no memory for %d entry bytes>\n", (UINT32)EntriesBytes);
      FreePool (GptHeader);
      continue;
    }

    Status = BlockIo->ReadBlocks (
                       BlockIo,
                       BlockIo->Media->MediaId,
                       GptHeader->PartitionEntryLBA,
                       (UINTN)EntriesBytes,
                       Entries
                       );
    if (EFI_ERROR (Status)) {
      DbgPrintf ("   entry read failed (%d bytes at LBA 0x%lx) (%r)\n",
                 (UINT32)EntriesBytes, (UINT64)GptHeader->PartitionEntryLBA, Status);
      FreePool (Entries);
      FreePool (GptHeader);
      continue;
    }

    for (EntryIndex = 0; EntryIndex < GptHeader->NumberOfPartitionEntries; EntryIndex++) {
      EFI_PARTITION_ENTRY  *Entry;
      CHAR8                 Name[37];
      UINTN                 NameIdx;

      Entry = (EFI_PARTITION_ENTRY *)((UINT8 *)Entries + (EntryIndex * GptHeader->SizeOfPartitionEntry));

      // Unused entries have an all-zero type GUID.
      if ((Entry->PartitionTypeGUID.Data1 == 0) &&
          (Entry->PartitionTypeGUID.Data2 == 0) &&
          (Entry->PartitionTypeGUID.Data3 == 0))
      {
        continue;
      }

      for (NameIdx = 0; (NameIdx < ARRAY_SIZE (Name) - 1) && (Entry->PartitionName[NameIdx] != L'\0'); NameIdx++) {
        Name[NameIdx] = (CHAR8)((Entry->PartitionName[NameIdx] < 0x80) ? Entry->PartitionName[NameIdx] : '?');
      }
      Name[NameIdx] = '\0';

      DbgPrintf ("   p%-3d LBA 0x%08lx-0x%08lx  %8d MB  \"%a\"\n",
                 (UINT32)(EntryIndex + 1),
                 (UINT64)Entry->StartingLBA,
                 (UINT64)Entry->EndingLBA,
                 (UINT32)DivU64x32 (((UINT64)Entry->EndingLBA - Entry->StartingLBA + 1) * BlockIo->Media->BlockSize, 1024 * 1024),
                 Name
                 );
    }

    FreePool (Entries);
    FreePool (GptHeader);
  }

  FreePool (Handles);
  DbgPrintf ("=== end gpt ===\n");
}

//
// rm x2202 v83: dump what BDS can actually see before parking.
//
// Up to v82 the only output at this point is "no boot target", which is not
// enough to tell the two very different failures apart:
//
//   a) UFSDxe never produced a BlockIo  -> the storage controller is dead
//      (clock, PHY or the UFS driver itself) and no amount of FAT work helps;
//   b) BlockIo exists but no SimpleFileSystem -> the controller is fine and
//      the disk simply has no FAT partition BDS can mount.
//
// Listing every BlockIo / SimpleFileSystem / DiskInfo handle answers that on
// the next boot instead of guessing. This is read-only: it opens protocols,
// prints, and frees the buffers it allocates.
//
#if 1  // v91: back on — SdccDxe no longer stalls BDS, so this dump now runs
STATIC VOID
DumpBootDevices (
  VOID
  )
{
  EFI_STATUS  Status;
  EFI_HANDLE  *Handles;
  UINTN       HandleCount;
  UINTN       Index;
  VOID        *Instance;
  CHAR16      *PathText;

  DbgPrintf ("\n=== BDS device inventory ===\n");

  //
  // 1. BlockIo: does any block device exist at all, and how big is it?
  //
  Handles = NULL;
  Status  = gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &HandleCount, &Handles);
  if (EFI_ERROR (Status)) {
    DbgPrintf ("BlockIo  : none (Status = %r)\n", Status);
    Handles = NULL;
  } else {
    DbgPrintf ("BlockIo  : %d handle(s)\n", (UINT32)HandleCount);
    for (Index = 0; Index < HandleCount && Index < 12; Index++) {
      EFI_BLOCK_IO_PROTOCOL  *BlockIo;

      Status = gBS->HandleProtocol (Handles[Index], &gEfiBlockIoProtocolGuid, &Instance);
      if (EFI_ERROR (Status)) {
        continue;
      }

      BlockIo  = (EFI_BLOCK_IO_PROTOCOL *)Instance;
      PathText = ConvertDevicePathToText (DevicePathFromHandle (Handles[Index]), FALSE, FALSE);
      //
      // v99: this was the last surviving Print() and it printed NOTHING --
      // the inventory went straight from the "BlockIo : 120 handle(s)" line to
      // the FileSys section. Same cause as v98 (no text-out behind ConOut), so
      // it goes down the same pipe, with the path narrowed to ASCII.
      //
      if (PathText != NULL) {
        CHAR8  AsciiPath[256];

        UnicodeStrToAsciiStrS (PathText, AsciiPath, sizeof (AsciiPath));
        DbgPrintf (
          "  [%d] LastBlock=0x%lx BlockSize=%d Present=%d  %a\n",
          (UINT32)Index,
          BlockIo->Media != NULL ? (UINT64)BlockIo->Media->LastBlock : 0ULL,
          BlockIo->Media != NULL ? (UINT32)BlockIo->Media->BlockSize : 0U,
          (BlockIo->Media != NULL && BlockIo->Media->MediaPresent) ? 1 : 0,
          AsciiPath
          );
        FreePool (PathText);
      } else {
        DbgPrintf (
          "  [%d] LastBlock=0x%lx BlockSize=%d Present=%d  <no device path>\n",
          (UINT32)Index,
          BlockIo->Media != NULL ? (UINT64)BlockIo->Media->LastBlock : 0ULL,
          BlockIo->Media != NULL ? (UINT32)BlockIo->Media->BlockSize : 0U,
          (BlockIo->Media != NULL && BlockIo->Media->MediaPresent) ? 1 : 0
          );
      }
    }
  }

  if (Handles != NULL) {
    FreePool (Handles);
  }

  //
  // 2. SimpleFileSystem: a mountable FAT volume is what BDS actually needs.
  //
  Handles = NULL;
  Status  = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &HandleCount, &Handles);
  if (EFI_ERROR (Status)) {
    DbgPrintf ("FileSys  : none (Status = %r)\n", Status);
    Handles = NULL;
  } else {
    DbgPrintf ("FileSys  : %d handle(s)\n", (UINT32)HandleCount);
    for (Index = 0; Index < HandleCount && Index < 12; Index++) {
      PathText = ConvertDevicePathToText (DevicePathFromHandle (Handles[Index]), FALSE, FALSE);
      //
      // ASCII formatter: convert the device path to ASCII directly rather than
      // hand a CHAR16* to %s.
      //
      if (PathText != NULL) {
        CHAR8  AsciiPath[256];

        UnicodeStrToAsciiStrS (PathText, AsciiPath, sizeof (AsciiPath));
        DbgPrintf ("  [%d] %a\n", (UINT32)Index, AsciiPath);
        FreePool (PathText);
      } else {
        DbgPrintf ("  [%d] <no device path>\n", (UINT32)Index);
      }
    }
  }

  if (Handles != NULL) {
    FreePool (Handles);
  }

  //
  // 3. DiskInfo: tell UFS and USB apart. Only UFS matters for the safe plan
  //    (USB needs the xHCI stack and is expected to be empty right now).
  //
  Handles = NULL;
  Status  = gBS->LocateHandleBuffer (ByProtocol, &gEfiDiskInfoProtocolGuid, NULL, &HandleCount, &Handles);
  if (EFI_ERROR (Status)) {
    DbgPrintf ("DiskInfo : none (Status = %r)\n", Status);
    Handles = NULL;
  } else {
    DbgPrintf ("DiskInfo : %d handle(s)\n", (UINT32)HandleCount);
    for (Index = 0; Index < HandleCount && Index < 12; Index++) {
      EFI_DISK_INFO_PROTOCOL  *DiskInfo;
      CONST CHAR8             *Kind;

      Status = gBS->HandleProtocol (Handles[Index], &gEfiDiskInfoProtocolGuid, &Instance);
      if (EFI_ERROR (Status)) {
        continue;
      }

      DiskInfo = (EFI_DISK_INFO_PROTOCOL *)Instance;
      if (CompareGuid (&DiskInfo->Interface, &gEfiDiskInfoUfsInterfaceGuid)) {
        Kind = "UFS";
      } else if (CompareGuid (&DiskInfo->Interface, &gEfiDiskInfoUsbInterfaceGuid)) {
        Kind = "USB";
      } else if (CompareGuid (&DiskInfo->Interface, &gEfiDiskInfoSdMmcInterfaceGuid)) {
        Kind = "SD/MMC";
      } else if (CompareGuid (&DiskInfo->Interface, &gEfiDiskInfoNvmeInterfaceGuid)) {
        Kind = "NVMe";
      } else {
        Kind = "other";
      }

      DbgPrintf ("  [%d] %a\n", (UINT32)Index, Kind);
    }
  }

  if (Handles != NULL) {
    FreePool (Handles);
  }

  //
  // 4. Existing boot options: empty here means BDS found no \EFI\BOOT\BOOTAA64.EFI.
  //
  {
    EFI_BOOT_MANAGER_LOAD_OPTION  *LoadOptions;
    UINTN                         OptionCount;

    OptionCount = 0;
    LoadOptions = EfiBootManagerGetLoadOptions (&OptionCount, LoadOptionTypeBoot);
    if (LoadOptions == NULL) {
      DbgPrintf ("BootOpts : 0 (no LoadOptions)\n");
    } else {
      DbgPrintf ("BootOpts : %d\n", (UINT32)OptionCount);
      EfiBootManagerFreeLoadOptions (LoadOptions, OptionCount);
    }
  }

  DbgPrintf ("=== end inventory ===\n");
}
#endif  // v91: DumpBootDevices enabled again

#if 0  // v88: DisarmApssWatchdog disabled
//
// rm x2202 v86: APSS watchdog.
//
// The stock DT gives the base address outright:
//
//     wdog: qcom,wdt@17c10000 {
//         compatible = "qcom,msm-watchdog";
//         reg = <0x17c10000 0x1000>;
//         interrupts = <GIC_SPI 0 IRQ_TYPE_LEVEL_HIGH>;
//     };
//
// and our memory map already covers it: "APSS_HM" 0x17800000 + 0xD99000 is an
// AddDev/MMAP_IO window, so 0x17C10000 is mapped uncached and reachable.
//
// Register layout from Linux drivers/soc/qcom/watchdog.c (qcom-wdt.c):
//   0x04 WDT0_RST         write 1 to clear expired-status latch
//   0x08 WDT0_EN          write 0 to disable, 1 to enable
//   0x0C WDT0_PET         write 1 to pet/feed
//   0x10 WDT0_BARK_TIME   bark (pre-timeout) period in 64 ticks
//   0x14 WDT0_BITE_TIME   bite (reset) period in 64 ticks
//
// v86 used completely wrong offsets (0x00/0x04/0x08/0x0C/0x10), so it never
// touched WDT_EN at all.  The write to offset 0x00 (not a valid register) and
// the read from offset 0x00 (potentially unmapped MMIO) may themselves have
// caused a fault and a ResetWarm reboot -- which is why v86 did not park.
//
#define WDT_BASE            0x17C10000ULL
#define WDT_RST             0x04
#define WDT_EN              0x08

STATIC
VOID
DisarmApssWatchdog (
  VOID
  )
{
  //
  // Write 0 to WDT_EN to disable the hardware watchdog entirely: no bark
  // interrupt, no bite reset.  This is what qcom_wdt_stop() does in Linux.
  //
  MmioWrite32 ((UINTN)(WDT_BASE + WDT_EN), 0);

  //
  // Also clear the expired-status latch (WDT_RST = 1) so a stale bark doesn't
  // re-trigger after the timer is already off.
  //
  MmioWrite32 ((UINTN)(WDT_BASE + WDT_RST), 1);

  //
  // Read back WDT_EN to confirm the write landed.  If this faults, the device
  // reboots before any output -- which would prove the MMIO is unmapped.
  // If we see "WDT_EN=0" on screen the disarm succeeded.
  //
  DEBUG ((DEBUG_ERROR, "APSS WDT disarmed, WDT_EN=%d\n",
    (INT32)MmioRead32 ((UINTN)(WDT_BASE + WDT_EN))));
}
#endif  // v88: DisarmApssWatchdog disabled

//
// rm x2202 v90: persistent boot counter.
//
// UEFI variables are no good here: PcdEmuVariableNvModeEnable is TRUE, so
// variables live in RAM and are rebuilt from an empty store after every reset.
//
// DRAM, however, does survive the reset. That is not an assumption -- the
// whole corpse-mode design and BootShim's KEEP_PANEL rest on it: the panel
// still shows the previous run's text after the phone reboots.
//
// So the counter goes at the tail of the framebuffer region, past anything the
// console draws. One number then settles the question a photograph cannot:
//
//   increments between reboots -> the firmware really is being reset, and the
//                                 park either never runs or is followed by a
//                                 reset we have not identified yet;
//   stays at 1                 -> DRAM was cleared (cold boot) or the park is
//                                 genuinely holding.
//
#define BOOTCNT_BASE   0xE4D00000ULL
#define BOOTCNT_LEN    0x02400000ULL
#define BOOTCNT_MAGIC  0x524D5832U   /* "RMX2" */

STATIC
UINT32
BumpBootCount (
  VOID
  )
{
  volatile UINT32  *Magic;
  volatile UINT32  *Count;

  Magic = (volatile UINT32 *)(UINTN)(BOOTCNT_BASE + BOOTCNT_LEN - 64);
  Count = (volatile UINT32 *)(UINTN)(BOOTCNT_BASE + BOOTCNT_LEN - 60);

  if (*Magic != BOOTCNT_MAGIC) {
    //
    // First run on this power cycle (or DRAM was cleared): start at 1.
    //
    *Count = 1;
    *Magic = BOOTCNT_MAGIC;
  } else {
    *Count = *Count + 1;
  }

  //
  // These words are past the rows the console draws, so nothing else writes
  // them back. Push them to DRAM explicitly or the counter dies with the cache
  // on reset and every boot looks like boot 1. Eight bytes covers both words;
  // the cache-line-rounded range stays inside the region.
  //
  WriteBackDataCacheRange ((VOID *)Magic, 8);

  return *Count;
}

VOID
EFIAPI
PlatformBootManagerUnableToBoot ()
{
  EFI_STATUS  Status;
  UINT32      BootCount;

  BootCount = BumpBootCount ();

  DEBUG ((
    EFI_D_ERROR,
    "\n################ BOOT #%d ################\n",
    BootCount
    ));

  DEBUG ((EFI_D_ERROR, "[v90] entered PlatformBootManagerUnableToBoot\n"));

  // Execute Secondary Unable To Boot
  DeviceBootManagerUnableToBoot ();

  DEBUG ((EFI_D_ERROR, "[v90] DeviceBootManagerUnableToBoot returned\n"));

  // Display No Boot OS Logo
  Status = DisplayBootGraphic (BG_NO_BOOT_OS);
  DEBUG ((EFI_D_ERROR, "[v90] DisplayBootGraphic = %r\n", Status));
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "%a: Failed to Display No Boot OS Logo! Status = %r\n", __FUNCTION__, Status));
    DbgPrintf ("No Operating System Found! Please make sure that an OS is Installed.\n");
  }

  DEBUG ((EFI_D_ERROR, "BDS reached: no boot target. Parking.\r\n"));
  DbgPrintf ("No Operating System Found - parked for inspection.\n");

  //
  // v94: bring the USB host stack up BEFORE the dump.
  //
  // v93 proved the UFS side is fine (2 BlockIo handles, 5 FAT volumes, 121 GB)
  // and that the only reason BDS cannot boot is that no partition carries
  // \EFI\BOOT\BOOTAA64.EFI. The obvious next medium is a USB stick, and the
  // drivers for it are already in the FV:
  //
  //   UsbInitDxe            publishes the USB Config protocol
  //   XhciPciEmulationDxe    flips the controller into host mode (needs it)
  //   XhciDxe / UsbBusDxe / UsbMassStorageDxe
  //
  // None of that ever ran on v93 because the platform sets
  // PcdConInConnectOnDemand = TRUE, and with on-demand ConIn BDS deliberately
  // skips EfiBootManagerConnectAllDefaultConsoles. The only thing that would
  // have signalled gUsbControllerInitGuid is
  // BdsDxeOnConnectConInCallBack, which fires when an OS loader reads a
  // keystroke -- a point this device never reaches. So the stick was never
  // enumerated, which is why plugging one in changed nothing.
  //
  // ConnectAll alone is not enough on this platform: the xHCI emulation driver
  // only starts when the USB Config protocol exists, and the controller needs
  // time to finish enumeration after the mode switch. Hence the explicit
  // signal, the connect, and a stall before the dump reads the handle list.
  //
  // v97: USB host bring-up DISABLED. It worked -- BlockIo went from 2 to 120
  // handles -- and that is exactly why it has to go: the xHCI stack allocated
  // its way through the remaining pool and then tripped the core's own
  // consistency check,
  //
  //     CoreMemoryMapSanityCheck: Memory Map entry type does not match
  //     special memory type bin. Bin Type 6, Type 4, Start 0xA4693000
  //     ASSERT [DxeCore] Page.c(1803)
  //
  // and before that it was already starving itself:
  //     AllocatePoolPages: failed to allocate 1153 pages   (x8)
  //     Conv total ... in 84-page largest run
  //
  // Nor did it buy anything. The 120 new BlockIo handles produced no new
  // SimpleFileSystem volume, so no boot target appeared. The device is going
  // to boot off its own UFS instead, which is the route that does not need
  // xHCI at all. Re-enable only if USB boot is ever wanted, and then only
  // after the heap has real headroom.
  //
  //
  // v113: re-enabled. The heap starvation that forced v97's revert was fixed
  // in v101 (FatPkg cache 4608KB -> 640KB per volume); see the function's own
  // comment for why USB HID is now the primary input path rather than a
  // convenience.
  //
  BringUpUsbHost ();

  //
  // v95: the USB bring-up above failed in v94 with
  //     AllocatePoolPages: failed to allocate 1153 pages
  // which is 4.5MB out of ~80MB of Conventional memory. Print the real map
  // first so the next round has facts instead of another theory.
  //
  DumpMemoryMap ();

  //
  // v91: say what BDS can actually see before parking. With SdccDxe out of the
  // build this is the first version where the dump gets to run at all, and it
  // separates "UFS produced no BlockIo" (storage controller dead) from
  // "BlockIo exists but no FAT volume" (controller fine, disk unmountable).
  //
  DumpBootDevices ();

  //
  // v96: name the partitions behind the HD() numbers. The next step writes to
  // one of them, so which one is which cannot stay a guess.
  //
  DumpPartitionDetail ();

  //
  // v99: the sweep above can only see mounted FAT volumes, so it can never show
  // userdata (f2fs). Read the GPT off the block device instead -- that is the
  // only source that lists every partition on the UFS.
  //
  DumpGpt ();

  //
  // Keep the software watchdog off. The hardware watchdog is deliberately not
  // touched: writing an unmapped register would fault and reboot, which is the
  // confusion this build exists to remove.
  //
  gBS->SetWatchdogTimer (0, 0, 0, NULL);

  //
  // Unmistakable marker. If this is the last thing on the panel, the park was
  // reached and the reset (if any) happened afterwards.
  //
  DEBUG ((
    EFI_D_ERROR,
    "\n#### PARKING NOW (BOOT #%d) ####\n\n",
    BootCount
    ));

  for (;;) {
    CpuDeadLoop ();
  }
}

VOID
EFIAPI
PlatformBootManagerBdsEntry ()
{
  EFI_STATUS Status;

  // v170: first post-GCD flush point. If the boot dies anywhere from here on,
  // the log is in ramoops; deaths before this line leave it empty, which
  // brackets the failure to SEC/PEI/early-DXE.
  RamoopsFlushConsoleLog ();
  RamoopsWriteStageToLogdump ();

  // Setup Secure Boot
  Status = SetupSecureBoot ();
  ASSERT_EFI_ERROR (Status);

  // Update ACPI Tables
  UpdateAcpiTables ();

  // Execute Secondary BDS Entry
  DeviceBootManagerBdsEntry ();
}
