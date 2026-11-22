#include <Library/MemoryMapHelperLib.h>
#include <Library/AssemblyUtilsLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>

VOID
ParseAdrpInstruction (
  IN  UINT32                Instruction,
  IN  UINT64                InstructionLocation,
  OUT EFI_PHYSICAL_ADDRESS *BaseAddress,
  OUT UINT32               *Register)
{
  // Extract IMMHI & IMMLO
  UINT32 ImmHi = (Instruction >> 5)  & 0x7FFFF;
  UINT32 ImmLo = (Instruction >> 29) & 0x3;

  // Create IMM21
  INT32 Imm21 = (ImmHi << 2) | ImmLo;

  // Populate Remaining Bits
  if (Imm21 & 0x100000) { 
    Imm21 |= 0xFFE00000; 
  }

  // Pass Values
  *BaseAddress = (InstructionLocation & ~0xFFF) + ((INT64)Imm21 << 12);
  *Register    = Instruction & 0x1F;
}

VOID
ParseAddInstruction (
  IN  UINT32  Instruction,
  OUT UINT32 *AddressOffset,
  OUT UINT32 *SourceRegister,
  OUT UINT32 *TargetRegister)
{
  // Pass Values
  *AddressOffset  = (Instruction >> 10) & 0xFFF;
  *SourceRegister = (Instruction >> 5)  & 0x1F;
  *TargetRegister = Instruction         & 0x1F;
}

EFI_PHYSICAL_ADDRESS
ParseHobFunction (
  IN EFI_PHYSICAL_ADDRESS  FunctionStart,
  IN EFI_PHYSICAL_ADDRESS  FunctionEnd,
  IN EFI_GUID             *ProtocolGuid)
{
  EFI_PHYSICAL_ADDRESS ProtocolAddress  = 0;
  UINT64               AdrpRegValue[32] = {0};
  BOOLEAN              GuidMatched      = FALSE;

  //
  // v76 — FunctionEnd is new. This walk used to be unbounded: it stopped only
  // on a RET (0xD65F03C0), so a function that ended in a tail call, an
  // unconditional branch, or simply sat in the last bytes of the window walked
  // straight off the end of the mapped range and took a translation fault.
  // None of the XBL HOB helpers on this device do that (all 38 pattern hits end
  // in a RET within 52 bytes), but the bound costs nothing and removes a whole
  // class of silent hangs.
  //
  for (EFI_PHYSICAL_ADDRESS Current = FunctionStart; Current + ARM64_INSTRUCTION_LENGTH <= FunctionEnd; Current += ARM64_INSTRUCTION_LENGTH) {
    // Get Current Instruction
    UINT32 Instruction = ARM64_INSTRUCTION (Current);

    // Check for Return Instruction
    if (Instruction == 0xD65F03C0) {
      break;
    }

    // Check for ADRP Instruction
    if ((Instruction & 0x9F000000) == 0x90000000) {
      EFI_PHYSICAL_ADDRESS BaseAddress;
      UINT32               Register;

      // Parse ADRP Instruction
      ParseAdrpInstruction (Instruction, Current, &BaseAddress, &Register);

      // Save ADRP Value
      AdrpRegValue[Register] = BaseAddress;
    }

    // Check for ADD Instruction
    if ((Instruction & 0xFFC00000) == 0x91000000) {
      UINT32 AddressOffset;
      UINT32 SourceRegister;
      UINT32 TargetRegister;

      // Parse ADD Instruction
      ParseAddInstruction (Instruction, &AddressOffset, &SourceRegister, &TargetRegister);

      // Verify ADRP Instruction Value
      if (AdrpRegValue[TargetRegister] == 0) {
        continue;
      }

      // Append Address Offset
      AdrpRegValue[TargetRegister] += AddressOffset;

      //
      // v76 — the GUID compare reads 16 bytes. Without this bound, an ADRP+ADD
      // pair that computes an address near the window's end (or a wild one)
      // would fault inside CompareGuid, which is much harder to attribute than
      // a fault in the scan itself. Keep it in the same window the scan walks.
      //
      if ((AdrpRegValue[TargetRegister] < FunctionStart) ||
          (AdrpRegValue[TargetRegister] + sizeof (EFI_GUID) > FunctionEnd)) {
        continue;
      }

      // Compare Protocol GUIDs
      if (CompareGuid ((EFI_GUID *)AdrpRegValue[TargetRegister], ProtocolGuid) != 0) {
        GuidMatched = TRUE;
        continue;
      }

      // Set Protocol Address
      ProtocolAddress = AdrpRegValue[TargetRegister];
    }
  }

  // Return Protocol Address
  return GuidMatched == TRUE ? ProtocolAddress : 0;
}

VOID
GetXblHobAddresses (
  OUT EFI_PHYSICAL_ADDRESS *SchedulerInterfaceAddr,
  OUT EFI_PHYSICAL_ADDRESS *DtbExtensionAddr)
{
  EFI_MEMORY_REGION_DESCRIPTOR ReservedFd = {0};
  UINT32                       Hits        = 0;
  UINT32                       PatternHits = 0;

  DEBUG ((EFI_D_WARN, "XBL: enter\r\n"));

  // Locate Reserved FD Region
  LocateMemoryRegionByName ("FD Reserved", &ReservedFd);
  LocateMemoryRegionByName ("FD_Reserved", &ReservedFd);

  DEBUG ((EFI_D_WARN, "XBL: FD=0x%llx/0x%llx\r\n", ReservedFd.Address, ReservedFd.Length));

  // Verify Reserved FD Region
  if (ReservedFd.Address == 0 && ReservedFd.Length == 0) {
    return;
  }

  //
  // v74 diagnostic — prove the window is actually readable before scanning all
  // 3MB of it. If the very first load faults, the last line on screen is the
  // print above and the address never reaches the scan loop.
  //
  DEBUG ((EFI_D_WARN, "XBL: first word 0x%llx -> 0x%llx\r\n",
    ReservedFd.Address, *(volatile UINT64 *)ReservedFd.Address));
  DEBUG ((EFI_D_WARN, "XBL: last  word 0x%llx -> 0x%llx\r\n",
    ReservedFd.Address + ReservedFd.Length - 8,
    *(volatile UINT64 *)(ReservedFd.Address + ReservedFd.Length - 8)));

  // Go thru the Reserved FD Region
  for (EFI_PHYSICAL_ADDRESS Current = ReservedFd.Address; Current < ReservedFd.Address + ReservedFd.Length; Current += ARM64_INSTRUCTION_LENGTH) {
    //
    // v74 diagnostic — heartbeat every 256KB so a silent hang inside the scan
    // names the chunk it died in instead of just "somewhere in 3MB".
    //
    if (((Current - ReservedFd.Address) & 0x3FFFF) == 0) {
      DEBUG ((EFI_D_WARN, "XBL: scan 0x%llx\r\n", Current));
    }

    //
    // v76 ROOT CAUSE of the v72/v73/v74 hang — bounds check BEFORE the 8-byte
    // read, not after.
    //
    // This loop steps 4 bytes at a time but each probe reads 8 (a UINT64) and
    // then another 4 at Current+32. With only `Current < End` as the guard, the
    // last iterations read past the window: at Current = End-4 = 0x9FEFFFFC the
    // UINT64 load touches 0x9FF00004, and the page at 0x9FF00000 is NOT in our
    // memory map — "FD Reserved" ends there and the next descriptor starts at
    // 0xA0082000, leaving 584KB unmapped. That is precisely the fault v75
    // reported: DFSC 0x07 (translation fault, level 3), read, FAR 0x9FF00000,
    // ELR inside GetXblHobAddresses at the `ldr x8,[x20]` that loads the UINT64.
    //
    // So v72, v73 and v74 were never hanging in XBL code and never failing to
    // find the protocol -- they were faulting on our own out-of-bounds read one
    // iteration before returning. The scan itself works: v75 printed
    // `hob fn at 0x9FC26CB0` and `0x9FC26D68`, matching the offline analysis
    // exactly. The 8 bytes that must stay inside the window are the UINT64 at
    // Current and the UINT32 at Current+32, i.e. Current + 36 <= End.
    //
    if (Current + 0x24 > ReservedFd.Address + ReservedFd.Length) {
      break;
    }

    // Check for Basic HOB Registration Function
    if (*(UINT64 *)Current != 0xA9017BFDD10083FF) {
      continue;
    }

    Hits++;

    // Verify 8th Function Instruction
    if ((ARM64_INSTRUCTION (Current + ARM64_TOTAL_INSTRUCTION_LENGTH (8)) & 0xFFFFFFE0) != 0x52800100) {
      continue;
    }

    PatternHits++;
    DEBUG ((EFI_D_WARN, "XBL: hob fn at 0x%llx\r\n", Current));

    //
    // Get DTB Extension Protocol Address
    //
    // ParseHobFunction is kept for this one because on this XBL there is no
    // gEfiDtbExtensionHobGuid anywhere in the image (verified: 0 occurrences in
    // the whole 4.1MB xbl.img), so this call returns 0 and the DTB Extension
    // HOB is simply not built. Nothing depends on it on this device.
    //
    if (*DtbExtensionAddr == 0) {
      *DtbExtensionAddr = ParseHobFunction (Current, ReservedFd.Address + ReservedFd.Length, &gEfiDtbExtensionHobGuid);
    }
  }

  DEBUG ((EFI_D_WARN, "XBL: scan end, %u hits / %u hob fns\r\n", Hits, PatternHits));

  //
  // rm x2202 — Scheduler Interface, located by struct signature instead of by
  // ParseHobFunction.
  //
  // ParseHobFunction() looks for an ADRP+ADD pair whose computed address holds
  // the requested GUID, then hands back *that address* as the protocol. On
  // this XBL that is the GUID constant itself, not the protocol: the HOB
  // registration function is
  //
  //   adrp x8, 0x9fc37000 ; add x8, x8, #0x998   -> 0x9fc37998  (real protocol)
  //   adrp x0, 0x9fc37000 ; add x0, x0, #0x188   -> 0x9fc37188  (GUID const)
  //   add  x1, sp, #8 ; mov w2, #8 ; str x8, [sp,#8] ; bl <hob register>
  //
  // i.e. it registers GUID `x0` with *data* `x8`. ParseHobFunction stops at the
  // GUID match and returns 0x9fc37188. BuildXblHobs() then treats that as an
  // EFI_KERNEL_PROTOCOL*, reads Lock at +0x58 and calls InitLock out of a GUID
  // constant -- which is exactly the hang v72 showed, freezing right after
  // "MMU Ok" because PlatformPeim never returned.
  //
  // The protocol is instead found by its shape. EFI_KERNEL_PROTOCOL is
  //   { UINT64 Version; 10 pointers; LockIntf *Lock; }  = 0x60 bytes,
  // so scan 8-byte aligned for Major version 1 with a sane Minor followed by
  // eleven pointers that all land inside the XBL image. On this xbl.img the
  // signature matches exactly once, at 0x9FC37998:
  //   Version = 0x1000A (1.10), Lock = 0x9FC37970,
  // and the ten preceding members resolve to real XBL code.
  //
  DEBUG ((EFI_D_WARN, "XBL: pattern scan done\r\n"));

  if (*SchedulerInterfaceAddr == 0) {
    UINT64  ImageStart = ReservedFd.Address;
    UINT64  ImageEnd   = ReservedFd.Address + ReservedFd.Length;

    DEBUG ((EFI_D_WARN, "XBL: struct scan start\r\n"));

    for (UINT64 Candidate = ImageStart; Candidate + 0x60 <= ImageEnd; Candidate += sizeof (UINT64)) {
      UINT64  Version  = *(UINT64 *)Candidate;
      UINT64  Major    = Version >> 16;
      UINT64  Minor    = Version & 0xFFFF;
      BOOLEAN Plausible = TRUE;

      if ((Major != 1) || (Minor > 0x200)) {
        continue;
      }

      // Every interface pointer must point back into the XBL image.
      for (UINTN Member = 1; Member <= 11; Member++) {
        UINT64 Pointer = *(UINT64 *)(Candidate + Member * sizeof (UINT64));
        if ((Pointer < ImageStart) || (Pointer >= ImageEnd)) {
          Plausible = FALSE;
          break;
        }
      }

      if (Plausible) {
        *SchedulerInterfaceAddr = Candidate;
        DEBUG ((EFI_D_WARN, "XBL scheduler interface at 0x%llx (version 0x%llx)\r\n", Candidate, Version));
        break;
      }
    }

    if (*SchedulerInterfaceAddr == 0) {
      DEBUG ((EFI_D_WARN, "XBL scheduler interface not found in FD Reserved\r\n"));
    }
  }
}
