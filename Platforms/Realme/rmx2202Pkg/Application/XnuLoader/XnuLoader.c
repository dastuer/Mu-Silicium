/**
  XNU payload hand-off for rmx2202 — HakiOS (iOS) boot path.

  Reads the "XNUP" container that the boot blob carries right after the
  UEFI FD (no shim copy: OPPO's ABL decompresses the blob in place, so
  FD-end already holds the payload — see XnuLoader.h). If it carries a
  "loader.efi" entry, that is the resident XNU loader: it is started
  straight from memory with LoadImage/StartImage, so the loader can be
  iterated on the Mac without rebuilding this firmware.

  Diagnostics go to two places: the on-screen framebuffer console
  (DEBUG()) and the raw logdump partition, which Android reads back with
  `fastboot oem dump logdump` style tooling or adb from a recovery.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>

#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DevicePathLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>

#include <Protocol/BlockIo.h>
#include <Protocol/PartitionInfo.h>

#include "XnuLoader.h"

#define LOG_SIZE  SIZE_256KB

STATIC CHAR8  *mLog;
STATIC UINTN   mLogLen;

STATIC
VOID
EFIAPI
XnuLog (
  IN CONST CHAR8 *Format,
  ...)
{
  VA_LIST  Marker;
  CHAR8    Line[256];
  UINTN    LineLen;

  VA_START (Marker, Format);
  LineLen = AsciiVSPrint (Line, sizeof (Line), Format, Marker);
  VA_END (Marker);

  // On-screen: the firmware's framebuffer console shows DEBUG() output.
  DEBUG ((DEBUG_INFO, "%a", Line));

  // And the in-memory ring that lands on the logdump partition.
  if (mLog != NULL && mLogLen < LOG_SIZE - 512) {
    AsciiStrCpyS (mLog + mLogLen, LOG_SIZE - mLogLen, Line);
    mLogLen += LineLen;
  }
}

STATIC
EFI_BLOCK_IO_PROTOCOL *
FindPartition (
  IN CONST CHAR16 *Name)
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
    if (EFI_ERROR (Status) || Info->Type != PARTITION_TYPE_GPT) {
      continue;
    }

    if (StrnCmp (Info->Info.Gpt.PartitionName, Name, 36) != 0) {
      continue;
    }

    Status = gBS->HandleProtocol (Handles[Index], &gEfiBlockIoProtocolGuid, (VOID **)&BlockIo);
    if (!EFI_ERROR (Status)) {
      return BlockIo;
    }
  }

  return NULL;
}

STATIC
VOID
FlushLog (
  VOID
  )
{
  EFI_STATUS             Status;
  EFI_BLOCK_IO_PROTOCOL  *BlockIo;
  UINTN                  BlockSize;
  UINTN                  WriteSize;

  if (mLog == NULL || mLogLen == 0) {
    return;
  }

  BlockIo = FindPartition (XNU_LOG_PARTITION);
  if (BlockIo == NULL) {
    DEBUG ((DEBUG_INFO, "xnu: logdump partition not found\n"));
    return;
  }

  BlockSize = BlockIo->Media->BlockSize;
  WriteSize = ALIGN_VALUE (mLogLen + 1, BlockSize);

  Status = BlockIo->WriteBlocks (BlockIo, BlockIo->Media->MediaId, 0, WriteSize, mLog);
  if (!EFI_ERROR (Status)) {
    BlockIo->FlushBlocks (BlockIo);
  } else {
    DEBUG ((DEBUG_INFO, "xnu: logdump write failed: %r\n", Status));
  }
}

//
// The payload is a list of named blobs. If it carries "loader.efi", that is
// the resident XNU loader: start it straight from memory, so the loader can
// be iterated on without rebuilding this firmware. The boot-arg hand-off
// (usb=1: stay resident, serve fastboot over USB) travels inside the
// container itself; mkpayload.py writes it as an entry the loader reads.
//
STATIC
VOID
StartPayloadLoader (
  VOID
  )
{
  XNU_PAYLOAD_HEADER  *Header;
  UINT8               *Cursor;
  UINT8               *End;

  Header = (XNU_PAYLOAD_HEADER *)(UINTN)XNU_PAYLOAD_BASE;

  XnuLog ("[payload] base=%lx magic=%08x size=%x\n", (UINT64)XNU_PAYLOAD_BASE, Header->Magic, Header->Size);

  if (Header->Magic != XNU_PAYLOAD_MAGIC || Header->Size > XNU_PAYLOAD_MAX_SIZE) {
    XnuLog ("xnu: no valid XNUP container at %lx (magic %08x)\n", (UINT64)XNU_PAYLOAD_BASE, Header->Magic);
    return;
  }

  Cursor = (UINT8 *)(Header + 1);
  End    = Cursor + Header->Size;

  while (Cursor + sizeof (XNU_PAYLOAD_ENTRY) <= End) {
    XNU_PAYLOAD_ENTRY  *Entry;

    Entry = (XNU_PAYLOAD_ENTRY *)Cursor;

    if (Entry->Name[0] == 0) {
      break;
    }

    if (AsciiStrnCmp (Entry->Name, "loader.efi", sizeof (Entry->Name)) == 0) {
      EFI_HANDLE  Handle;
      EFI_STATUS  Status;

      XnuLog ("xnu: starting loader.efi (%d bytes)\n", Entry->Size);

      Status = gBS->LoadImage (FALSE, gImageHandle, NULL, Entry + 1, Entry->Size, &Handle);
      if (EFI_ERROR (Status)) {
        XnuLog ("xnu: LoadImage failed: %r\n", Status);
        return;
      }

      Status = gBS->StartImage (Handle, NULL, NULL);
      // A resident loader does not return; a plain one returns when done.
      XnuLog ("xnu: StartImage returned %r\n", Status);
      return;
    }

    Cursor += sizeof (XNU_PAYLOAD_ENTRY) + ALIGN_VALUE (Entry->Size, 16);
  }

  XnuLog ("xnu: no loader.efi entry in container\n");
}

VOID
XnuLoaderStartPayloadLoader (
  VOID
  )
{
  // The log buffer doubles as the logdump staging area.
  mLog = AllocateZeroPool (LOG_SIZE);

  XnuLog ("== XNU hand-off (rmx2202) ==\n");

  // Normally does not return.
  StartPayloadLoader ();

  FlushLog ();

  // Back to the firmware's own boot path (the caller's menu).
  DEBUG ((DEBUG_INFO, "xnu: hand-off failed, returning\n"));
}

//
// UEFI application entry: the "HakiOS (XNU)" boot option in the firmware
// menu points here. Returns to the caller (BDS) when the hand-off fails,
// so the menu keeps working.
//
EFI_STATUS
EFIAPI
XnuLoaderEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  XnuLoaderStartPayloadLoader ();

  // Never leave the firmware in a half state: if the loader did not start,
  // let BDS fall through to the next boot option / back to the menu.
  return EFI_SUCCESS;
}
