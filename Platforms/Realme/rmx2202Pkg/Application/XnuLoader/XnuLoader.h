/** @file
  XNU payload hand-off constants for the HakiOS (iOS) boot path.

  The OPPO ABL decompresses the boot-image kernel blob in place at
  PcdSystemMemoryBase + text_offset (v60 proof: the FD lands at
  0xA0082000 = 0xA0000000 + 0x80000 + 0x2000). The "XNUP" container
  appended after the FD in the blob therefore already sits in RAM at
  FD end — no BootShim copy needed (redwood's Xiaomi ABL is the one
  that copies to 0xF0000000; ours cannot, that window is unmapped by
  OPPO's kernel page tables and starts right where "TZ High Reserve"
  ends).

  The region is declared Reserv ("XNU Payload") in MemoryMapLib.c so
  the DXE allocator never hands these pages out while the firmware
  runs.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef _XNU_LOADER_H_
#define _XNU_LOADER_H_

//
// The XNUP container appended after the UEFI FD in the boot blob:
// FD base (0xA0082000) + FD size (0x300000).
//
#define XNU_PAYLOAD_BASE       0xA0382000ULL
#define XNU_PAYLOAD_MAX_SIZE   0x01800000ULL // v197: 24 MB, root.apfs rides next to the kernel
#define XNU_PAYLOAD_MAGIC      0x50554E58 // "XNUP"

typedef struct {
  UINT32  Magic;
  UINT32  Size;
} XNU_PAYLOAD_HEADER;

// The header is followed by entries; an empty name ends the list.
typedef struct {
  CHAR8   Name[16];
  UINT32  Size;
  UINT32  Reserved;
  // UINT8 Data[Size], padded to 16 bytes
} XNU_PAYLOAD_ENTRY;

// Raw GPT partition that receives the text log (read back from Android).
#define XNU_LOG_PARTITION  L"logdump"

#define XNU_MARKER_MAGIC  0x584E5521 // "XNU!"

VOID
XnuLoaderStartPayloadLoader (
  VOID
  );

#endif /* _XNU_LOADER_H_ */
