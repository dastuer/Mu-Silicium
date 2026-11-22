/**
  Copyright (c) 2011-2014, ARM Limited. All rights reserved.
  Copyright (c) 2014, Linaro Limited. All rights reserved.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Library/PcdLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/MemoryMapHelperLib.h>
#include <Library/PrintLib.h>
#include <Library/HobLib.h>

#include <Protocol/EFIKernelInterface.h>

#include "ShimLibraries/EFIShim.h"
#include "Include/FvList.h"

#include "PlatformPei.h"

//
// Shim Library Loader
//
EFI_SHIM_LIBRARY_LOADER
ShLibraryLoader = {
  0x00010001,
  ShimInstallLib,
  ShimLoadLib
};

UINTN*
CreateFvList (IN EFI_KERNEL_PROTOCOL *SchedulerProtocol)
{
  EFI_STATUS  Status;
  UINTN      *FvListAddr;

  // Allocate Memory
  DEBUG ((EFI_D_WARN, "FVList: alloc in\r\n"));
  FvListAddr = AllocateZeroPool (FV_LIST_STRUCTURE_SIZE * MAX_FV_ENTRIES);
  if (FvListAddr == NULL) {
    DEBUG ((EFI_D_ERROR, "%a: Failed to Allocate Memory for FV List!\n", __FUNCTION__));
    goto exit;
  }
  DEBUG ((EFI_D_WARN, "FVList: alloc ok 0x%llx\r\n", (UINT64)(UINTN)FvListAddr));

  // Go thru each FV Entry
  for (UINT8 i = 0; i < MAX_FV_ENTRIES; i++) {
    LockHandle *FvEntryHandle;
    CHAR8       FvEntryName[16];

    // Set FV Entry Name
    AsciiSPrint (FvEntryName, ARRAY_SIZE (FvEntryName), "FVLCK%u", i);

    // Init FV Entry Lock
    DEBUG ((EFI_D_WARN, "FVList: InitLock %u lock 0x%llx proto=0x%llx\r\n", i, (UINT64)(UINTN)SchedulerProtocol->Lock, (UINT64)(UINTN)SchedulerProtocol));
    DEBUG ((EFI_D_WARN, "FVList: call stub %u fn=0x%llx\r\n", i, (UINT64)(UINTN)SchedulerProtocol->Lock->InitLock));
    Status = SchedulerProtocol->Lock->InitLock (FvEntryName, &FvEntryHandle);
    DEBUG ((EFI_D_WARN, "FVList: stub ret %u\r\n", i));
    DEBUG ((EFI_D_WARN, "FVList: InitLock %u = %r\r\n", i, Status));
    if (EFI_ERROR (Status)) {
      DEBUG ((EFI_D_ERROR, "%a: Failed to Init FV Entry %u Lock! Status = %r\n", __FUNCTION__, i, Status));
      goto exit;
    }

    // Add FV Entry Lock Handle
    FV_LIST_LOCK_HANDLE (FvListAddr, i) = (UINT64)FvEntryHandle;
  }

  return FvListAddr;

exit:
  // Free Buffer
  if (FvListAddr != NULL) {
    FreePool (FvListAddr);
  }

  return NULL;
}

//
// v77 — Scheduler Interface with a LOCAL lock implementation.
//
// The scan in XblProtocols.c now finds the real EFI_KERNEL_PROTOCOL at
// 0x9FC37998, and handing that pointer straight to the drivers does not work.
// On device, the very first use faulted inside XBL's own lock library:
//
//   FVList: InitLock 0 lock 0x9FC37970
//   ELR 0x9FC07600  ESR 0x96000006  FAR 0x9FC379B0
//
// 0x9FC379B0 is the protocol struct + 0x18 -- an address our scan had read
// successfully a few microseconds earlier, one pointer at a time. So it is not
// a hole in our page tables: DFSC 0x06 (translation fault, level 2) on memory
// we can read means the fault happened under a DIFFERENT translation regime.
// XBL's lock code entered its own error path and died there; the runtime it
// expects no longer exists once ABL hands control to the payload.
//
// Calling into it again is therefore not a fixable bug, it is a dead end.
// But the interface itself still has to be published: 73 of the OPPO drivers
// reference gEfiSchedulerInterfaceHobGuid (ClockDxe, UFSDxe, PILDxe,
// DisplayDxe, DxeCore, ...), and EnvDxe asserts at AutoGen.c:625 without it.
//
// So: copy the real protocol into memory we own and replace exactly one member
// -- Lock -- with an implementation of ours. Everything else still points at
// XBL, which is fine as long as nobody has to call it; the FV list is the only
// consumer in the firmware core, and all it wants is eight named lock handles
// that are never contended. A stub that hands out opaque tokens satisfies it
// without ever executing a byte of the dead runtime.
//
STATIC
EFI_STATUS
EFIAPI
SchedulerStubInitLock (
  IN  CONST CHAR8   *LockStrID  OPTIONAL,
  OUT LockHandle   **LockHandlePtr
  )
{
  //
  // Handles are opaque to callers: they are only ever passed back to
  // Acquire/Release/Destroy, which are no-ops here. A static pool is enough and
  // avoids depending on the SEC heap from inside a lock primitive.
  //
  STATIC UINT64 HandlePool[32];
  STATIC UINTN  NextHandle = 0;

  if (LockHandlePtr == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  if (NextHandle >= ARRAY_SIZE (HandlePool)) {
    NextHandle = 0;
  }

  *LockHandlePtr = (LockHandle *)&HandlePool[NextHandle++];
  return EFI_SUCCESS;
}

STATIC
VOID
EFIAPI
SchedulerStubDestroyLock (
  IN LockHandle  *LockHandle
  )
{
  // Nothing to release: the handle is a token from a static pool.
}

STATIC
VOID
EFIAPI
SchedulerStubAcquireLock (
  IN LockHandle  *LockHandle
  )
{
  // Single-threaded during SEC/PEI; nothing to serialise.
}

STATIC
VOID
EFIAPI
SchedulerStubReleaseLock (
  IN LockHandle  *LockHandle
  )
{
}

STATIC LockIntf  mSchedulerStubLock = {
  SchedulerStubInitLock,
  SchedulerStubInitLock,      // InitRecursiveLock: same contract for our purposes
  SchedulerStubDestroyLock,
  SchedulerStubAcquireLock,
  SchedulerStubReleaseLock
};

STATIC
VOID
InstallSchedulerLockStub (
  IN OUT EFI_PHYSICAL_ADDRESS  *SchedulerInterfaceAddr
  )
{
  EFI_KERNEL_PROTOCOL  *Original;

  //
  // v79 — the copy lives in STATIC storage, not on any heap.
  //
  // v77 used AllocateCopyPool here and the device proved it wrong in a way
  // worth writing down. UFSDxe faulted at its gKernel->Lock->AcquireLock call:
  //
  //   offset +0xA724   ldr x8, [x8, #88]   ; gKernel->Lock      (+0x58)
  //   offset +0xA728   ldr x1, [x8, #24]   ; Lock->AcquireLock  (+0x18)
  //                    FAR = 0x1           ; so x8 was bogus
  //
  // Version (offset +0x00) read back fine, so the pointer was not dangling --
  // only the Lock field was garbage. AllocateCopyPool hands out SEC heap, and
  // SEC heap is exactly the region DXE Core adopts as free pool once it starts
  // (our DXE Heap descriptor). The copy was still intact when the HOB was built
  // and was pool memory -- therefore reusable, therefore reused -- by the time
  // UFSDxe loaded. A static object has no such lifetime: it is part of this
  // module's .data, which the loaded image owns until the image is unloaded.
  //
  if ((SchedulerInterfaceAddr == NULL) || (*SchedulerInterfaceAddr == 0)) {
    return;
  }

  Original = (EFI_KERNEL_PROTOCOL *)(UINTN)*SchedulerInterfaceAddr;

  //
  // v178 — runtime-init the stub pointers (see PlatformPeim for the full
  // story). The static initializer above holds LINK-TIME absolutes baked in
  // at GenFv's FD base; this module executes in place, so those values are
  // only correct when the FD link base equals its run base. When they
  // diverge (v177: linked 0x9FC00000, runs 0xA0082000) the pointer read
  // back as an address inside XBL's own image and the first stub call
  // executed it. Assignments from code are PC-relative and immune to any
  // base drift, so they are redone on every install.
  //
  mSchedulerStubLock.InitLock          = SchedulerStubInitLock;
  mSchedulerStubLock.InitRecursiveLock = SchedulerStubInitLock;
  mSchedulerStubLock.DestroyLock       = SchedulerStubDestroyLock;
  mSchedulerStubLock.AcquireLock       = SchedulerStubAcquireLock;
  mSchedulerStubLock.ReleaseLock       = SchedulerStubReleaseLock;

  //
  // Keep one static instance. Re-running PlatformPeim (it can be called more
  // than once across SEC and PEI) must not copy the copy and lose the real
  // function pointers of the ten interfaces we do not replace.
  //
  STATIC EFI_KERNEL_PROTOCOL  mSchedulerProtocolCopy;
  STATIC BOOLEAN              mCopyValid = FALSE;

  if (!mCopyValid) {
    CopyMem (&mSchedulerProtocolCopy, Original, sizeof (mSchedulerProtocolCopy));
    mSchedulerProtocolCopy.Lock = &mSchedulerStubLock;
    mCopyValid = TRUE;

    DEBUG ((
      EFI_D_WARN,
      "Sched: real Lock=0x%llx, static stub at 0x%llx ver=0x%llx\r\n",
      (UINT64)(UINTN)Original->Lock,
      (UINT64)(UINTN)&mSchedulerProtocolCopy,
      mSchedulerProtocolCopy.Version
      ));
  }

  *SchedulerInterfaceAddr = (EFI_PHYSICAL_ADDRESS)(UINTN)&mSchedulerProtocolCopy;
}

VOID
BuildXblHobs (
  IN EFI_PHYSICAL_ADDRESS SchedulerInterfaceAddr,
  IN EFI_PHYSICAL_ADDRESS DtbExtensionAddr)
{
  EFI_MEMORY_REGION_DESCRIPTOR InfoBlkRegion        = {0};
  UINTN                        ShimLibLoaderAddress = (UINTN)&ShLibraryLoader;
  BOOLEAN                      Prodmode             = FALSE;

  // Locate "Info Blk" Memory Region
  LocateMemoryRegionByName ("Info Blk", &InfoBlkRegion);
  LocateMemoryRegionByName ("Info_Blk", &InfoBlkRegion);

  // Verify Memory Region
  if (!InfoBlkRegion.Address) {
    DEBUG ((EFI_D_ERROR, "Failed to Locate \"Info Blk\" Memory Region!\n"));
  } else {
    // Build Info Blk HOB
    BuildGuidDataHob (&gEfiInfoBlkHobGuid, &InfoBlkRegion.Address, sizeof (InfoBlkRegion.Address));
  }

  // Build Shim HOB
  BuildGuidDataHob (&gEfiShimLibraryHobGuid, &ShimLibLoaderAddress, sizeof (ShimLibLoaderAddress));

  // Build Prodmode HOB
  BuildGuidDataHob (&gEfiProdmodeHobGuid, &Prodmode, sizeof (Prodmode));

  // Check Scheduler Address
  if (SchedulerInterfaceAddr) {
    //
    // v77 — swap in our own lock implementation before anybody can call it.
    // SchedulerProtocol below is then the copy, so CreateFvList's InitLock is
    // our stub rather than the dead XBL routine.
    //
    InstallSchedulerLockStub (&SchedulerInterfaceAddr);

    // Build Scheduler Interface HOB
    BuildGuidDataHob (&gEfiSchedulerInterfaceHobGuid, &SchedulerInterfaceAddr, sizeof (SchedulerInterfaceAddr));

    // Get Scheduler Interface Protocol
    EFI_KERNEL_PROTOCOL *SchedulerProtocol = (EFI_KERNEL_PROTOCOL *)SchedulerInterfaceAddr;

    // Create FV List
    UINTN *FvListAddr = CreateFvList (SchedulerProtocol);
    if (FvListAddr != NULL) {
      // Build FV List HOB
      BuildGuidDataHob (&gEfiFvListHobGuid, &FvListAddr, sizeof (FvListAddr));
    }
  }

  // Build DTB Extension HOB
  if (DtbExtensionAddr) {
    BuildGuidDataHob (&gEfiDtbExtensionHobGuid, &DtbExtensionAddr, sizeof (DtbExtensionAddr));
  }
}

EFI_STATUS
EFIAPI
PlatformPeim ()
{
  //
  // v178 — same class of bug as mSchedulerStubLock: the ShLibraryLoader
  // initializer in .data holds link-time absolutes (ShimInstallLib /
  // ShimLoadLib). This table is published via gEfiShimLibraryHobGuid and the
  // DXE shim drivers call through it, so re-initialise it from code — the
  // ADRP/ADD pairs resolve wherever the image actually executes.
  //
  ShLibraryLoader.LoaderVersion = 0x00010001;
  ShLibraryLoader.InstallLib    = ShimInstallLib;
  ShLibraryLoader.LoadLib       = ShimLoadLib;

  // Set Default Values
  EFI_PHYSICAL_ADDRESS SchedulerInterfaceAddr = 0;
  EFI_PHYSICAL_ADDRESS DtbExtensionAddr       = 0;

  //
  // v37 ROOT CAUSE — FixedPcdGet, NOT PcdGet.
  //
  // This is the PlatformPeiLib that is ACTUALLY linked: QcomPkg.dsc.inc line 25
  // maps PlatformPeiLib to QcomPkg/Library/PlatformPeiLib, overriding the
  // SiliciumNull version (SiliciumPkg.dsc.inc line 195) that the earlier fix
  // touched — so v34's edit to PlatformPeiLibNull never entered the build at
  // all, and the disassembly check that "proved" the fix had merely inspected
  // that dead copy.
  //
  // SEC links BasePcdLibNull ([LibraryClasses.common.SEC]
  // PcdLib|MdePkg/Library/BasePcdLibNull), whose LibPcdGet64() is literally
  // `ASSERT(FALSE); return 0;`. So from v24 through v36 this call evaluated to
  // BuildFvHob (0, 0) — an FV HOB claiming a zero-length volume at address 0.
  // FfsFindNextVolume handed that base to FindFileEx, whose first header read
  // went through a near-NULL pointer and took a data abort. That is the crash
  // the stage ladder has been reporting all along, and why the PCD declarations
  // added in v30 changed nothing: the declaration was correct, the read threw
  // the value away.
  //
  BuildFvHob (FixedPcdGet64 (PcdFvBaseAddress), FixedPcdGet32 (PcdFvSize));
  DEBUG ((EFI_D_WARN, "PlatformPeim: FvHob done\r\n"));

  // Get XBL HOB Addresses
  GetXblHobAddresses (&SchedulerInterfaceAddr, &DtbExtensionAddr);
  DEBUG ((EFI_D_WARN, "PlatformPeim: scan done sched=0x%llx\r\n", SchedulerInterfaceAddr));

  // Build XBL HOBs
  BuildXblHobs (SchedulerInterfaceAddr, DtbExtensionAddr);
  DEBUG ((EFI_D_WARN, "PlatformPeim: hobs done\r\n"));

  return EFI_SUCCESS;
}
