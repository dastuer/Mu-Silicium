#include <Library/MemoryMapLib.h>

//
// realme GT 5G (RMX2202) memory map — seeded from OPPO's own uefiplat.cfg
// (XBL runtime map) plus kernel-DT safety regions, then hand-corrected.
//
// WARNING: this file is NOT reproducible from scripts/gen-memorymap.py.
// The generator emits 40 regions; this file has 45, because the DXE heap and
// stack were re-placed by on-device walks (v44/v60/v72/v82), the FD moved to
// its real load address, and the XBL heaps were added. Regenerating would
// silently undo all of it. Treat this file as the source of truth and only
// use the generator to get a fresh dump of OPPO's own [MemoryMap] section.
//
// Key fixes vs the raw uefiplat.cfg: Kernel 0xA0000000+256MB,
// Guest VM 0xD0000000+136MB, Axon DMA, CPU Vectors, OPPO FD layout,
// TZApps 118M, XBL DBI/Display regions.
//
STATIC
EFI_MEMORY_REGION_DESCRIPTOR
gMemoryDescriptor[] = {
  // Name, Address, Length, HobOption, ResourceType, ResourceAttribute, MemoryType, ArmAttribute

  // ---- DDR carveouts & UEFI regions (OPPO uefiplat.cfg) ----
  {"Axon DMA",0x0080600000, 0x0000100000, AddMem, SYS_MEM, SYS_MEM_CAP, Reserv, WRITE_BACK_XN},
  {"BOOT",0x0080700000, 0x0000100000, AddMem, MEM_RES, SYS_MEM_CAP, BsData, WRITE_BACK_XN},
  {"AOP CMD DB",0x0080860000, 0x0000020000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  {"XBL Log Buffer",0x0080884000, 0x0000010000, AddMem, SYS_MEM, SYS_MEM_CAP, Reserv, WRITE_BACK_XN},
  {"SMEM",0x0080900000, 0x0000200000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  {"PIL Reserved",0x0085200000, 0x0016600000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  // v12: v11 moved the stack to 0xA5CD0000 (+93MB into the kernel window) and
  // the boot STILL died before the first SEC paint — ABL's kernel-boot page
  // tables evidently don't reach that far (cf. 0xE1000000 write-abort, v4:
  // ABL maps only what it needs; v6 probes proved only 0x82000000/0xA2000000).
  // Rule: EVERYTHING written before our own MMU comes up (stack clear,
  // PaintStage frames, vectors, page tables, HOBs at the heap base) must sit
  // inside the same 2MB block as a probe-proven address: 0xA2000000..0xA21FFFFF.
  {"UEFI Stack",0x00a2000000, 0x0000040000, AddMem, SYS_MEM, SYS_MEM_CAP, BsData, WRITE_BACK_XN},
  {"CPU Vectors",0x00a2040000, 0x0000001000, AddMem, SYS_MEM, SYS_MEM_CAP, BsData, WRITE_BACK},
  {"MMU PageTables",0x00a2041000, 0x0000003000, AddMem, SYS_MEM, SYS_MEM_CAP, BsData, WRITE_BACK_XN},
  {"SEC Heap",0x00a2044000, 0x000008c000, AddMem, SYS_MEM, SYS_MEM_CAP, BsData, WRITE_BACK_XN},
  {"Log Buffer",0x00a20d0000, 0x0000008000, AddMem, SYS_MEM, SYS_MEM_CAP, RtData, WRITE_BACK_XN},
  {"Info Blk",0x00a20d8000, 0x0000008000, AddMem, SYS_MEM, SYS_MEM_CAP, RtData, WRITE_BACK_XN},
  // v44 — DXE Heap sized by the v42/v43 on-device walk, not by XBL's map.
  // The walk touches every 4KB page of the heap (write + read-back) and the
  // panel's colour names the step in flight. Both v42 and v43 froze on the
  // same solid dark grey with no stripes (no exception, no milestone): that
  // is the read-back mismatch deadloop of step 14 — pages [0xA5AE0000,
  // 0xA5EE0000) take writes but do not read back. Steps 0..13 passed their
  // full read-back, so [0xA20E0000, 0xA5AE0000) = 56MB is PROVEN RAM; the
  // top 4MB is not, whatever XBL's uefiplat.cfg claims about it.
  // Heap keeps 52MB (ends 0xA54E0000) and Sched Heap moves to 0xA54E0000,
  // so every byte the allocator can ever hand out sits inside the proven
  // 56MB block with 4MB of margin below the bad page.
  {"DXE Heap",0x00a20e0000, 0x0003400000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv, WRITE_BACK_XN},
  {"Sched Heap",0x00a54e0000, 0x0000400000, AddMem, SYS_MEM, SYS_MEM_CAP, BsData, WRITE_BACK_XN},
  // v182 — "Free DDR Low": real DDR directly above the 4MB bad hole
  // ([0xA5AE0000, 0xA5EE0000) takes writes but does not read back — v42/v43
  // walk). The v133 FDT-scan probes covered [0xA5EE0000, 0xB9700000) end to
  // end pre-MMU, and ABL parks its DTB at 0xAFBEE000 inside the same span,
  // so this is genuine RAM. DXE ran its pool dry in v181 (AllocatePoolPages:
  // failed to allocate 88 pages -> BG_NO_BOOT_OS never painted -> black park
  // screen); this window doubles the allocator's reach.
  // v187 — extended 64MB -> 312MB (0xA5EE0000..0xB9700000, the full span the
  // v133 probes validated) for the HakiOS loader: its phys-window scan
  // quantizes conventional memory to 32MB grid cells and needs one complete
  // cell; 64MB gave a single 32MB cell at 0xA6000000 and the loader's own
  // >=896MB sanity gate (patched to 16MB in the same build) then rejected it.
  // 312MB quantizes to [0xA6000000, 0xB8000000) = 288MB. ABL's DTB
  // (0xAFBEE000) now sits inside conventional memory; the v138 diag reads it
  // through MappedWindowEnd and tolerates that.
  {"Free DDR Low",0x00a5ee0000, 0x013820000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv, WRITE_BACK_XN},
  //
  // v67 — two TZ carveouts that venus declares and this map was missing.
  // ClockDxe is the first driver that drives an RPMh/rsc transaction and it
  // stalls silently right after load: its own failure paths all print, and
  // none of them appear, which points at a hung MMIO/TSYNC exchange rather
  // than a returned error. Both windows were listed in venus and are copied
  // verbatim; HYP also keeps the hypervisor's own region from being walked as
  // ordinary RAM now that the FD moved up to 0xA0082000.
  //
  {"HYP",0x0080000000, 0x0000600000, AddMem, SYS_MEM, SYS_MEM_CAP, Reserv, WRITE_BACK_XN},
  {"CPUCP FW",0x0080b00000, 0x0000100000, AddMem, SYS_MEM, SYS_MEM_CAP, Reserv, UNCACHED_UNBUFFERED_XN},
  //
  // v82 — "XBL DXE Heap" and "XBL Sched Heap": the two allocator windows XBL
  // left behind, which this map was leaving unmapped.
  //
  // v79's static LockIntf copy let the drivers get past the lock hang, and the
  // next fault was inside XBL itself:
  //
  //   ELR 0x9FC0B8E8   (inside the FD Reserved window -- XBL code)
  //   FAR 0x9F469180   (= 0x9F400000 + 0x69180)
  //   ESR 0x96000006   data abort, translation fault level 2, read
  //
  // 0x9F400000 + 4MB is exactly what OPPO's own uefiplat.cfg calls
  // "Sched Heap" (BsData, WRITE_BACK_XN), and 0x9B800000 + 60MB right below it
  // is what the same file calls "DXE Heap". Our map had neither: "PIL Reserved"
  // ends at 0x9B800000 and the next descriptor used to be "FV Region" at
  // 0x9F800000, so the whole 0x9B800000..0x9F800000 span (64MB) was unmapped.
  //
  // Why this only surfaced now: replacing Lock made the ten interfaces we did
  // NOT replace reachable. XBL's interrupt/timer/thread/spinlock code runs out
  // of these heaps, so the first driver to call one takes a translation fault
  // on XBL's own working memory -- and that fault lands in XBL, which is why
  // the report says "ELR not inside any loaded image".
  //
  // Reserved, not Conv: this is live allocator state belonging to code we are
  // still calling into. Handing it to the DXE allocator would let a driver
  // scribble over XBL's heap.
  //
  // Named "XBL ..." rather than "Sched Heap"/"DXE Heap": LocateMemoryRegionByName
  // returns the FIRST match, and this map already has its own "DXE Heap" at
  // 0xA20E0000 and "Sched Heap" at 0xA54E0000. Reusing either name would make
  // those existing lookups silently return the wrong region.
  //
  {"XBL DXE Heap",0x009b800000, 0x0003c00000, AddMem, SYS_MEM, SYS_MEM_CAP, Reserv, WRITE_BACK_XN},
  {"XBL Sched Heap",0x009f400000, 0x0000400000, AddMem, SYS_MEM, SYS_MEM_CAP, Reserv, WRITE_BACK_XN},
  {"FV Region",0x009f800000, 0x0000200000, AddMem, SYS_MEM, SYS_MEM_CAP, BsData, WRITE_BACK_XN},
  {"ABOOT FV",0x009fa00000, 0x0000200000, AddMem, SYS_MEM, SYS_MEM_CAP, Reserv, WRITE_BACK_XN},
  //
  // v72 — "FD Reserved": the XBL software-image window whose code the HOB
  // scraper has to read at runtime.
  //
  // v71 exposed EnvDxe asserting at AutoGen.c:625 (a library constructor
  // returning EFI_NOT_FOUND). Disassembly of the shipped EnvDxe.efi pinned it
  // to the constructor at +0xa068: it caches the result of
  // GetFirstGuidHob(gEfiSchedulerInterfaceHobGuid) and returns NOT_FOUND when
  // there is none. Nothing ever created that HOB, because
  // GetXblHobAddresses() in PlatformPeiLib/XblProtocols.c does:
  //
  //     LocateMemoryRegionByName ("FD Reserved", &ReservedFd);
  //     if (ReservedFd.Address == 0 && ReservedFd.Length == 0) return;
  //
  // and then byte-scans that window for XBL's HOB-registration functions
  // (first insn 0xA9017BFDD10083FF, 8th insn mov wN,#8) to recover the
  // Scheduler Interface and DTB Extension protocol addresses. With no
  // "FD Reserved" entry the scan never runs, so BuildXblHobs() has nothing to
  // build, and every later driver that expects the Scheduler Interface HOB --
  // EnvDxe is simply the first -- fails its constructor.
  //
  // The window is not guessed. xbl.img's program header #8 is
  //   vaddr 0x9FC00000, filesz 0x300000,
  // and that segment contains 38 of the expected HOB-registration patterns
  // plus two copies of gEfiSchedulerInterfaceHobGuid
  // (8EC2BD8D-56D7-49EF-8796-631778F8EBF8) at 0x9FC37188 and 0x9FC379F8.
  // So 0x9FC00000+3MB is exactly the image XBL left behind for this purpose.
  //
  // It must be Reserv: this is XBL's own code, already resident and read-only
  // from our point of view, and handing it to the allocator would let DXE
  // scribble over the very bytes the scraper reads. It also has to be mapped
  // with WRITE_BACK (not XN-cache-off) so the scan can read it after our MMU
  // comes up -- hence the plain WRITE_BACK arm attribute, same as venus.
  //
  {"FD Reserved",0x009fc00000, 0x0000300000, AddMem, SYS_MEM, SYS_MEM_CAP, Reserv, WRITE_BACK},
  //
  // v60 — the FD is at 0xA0082000, not at the 0x80082000 the DSC used to claim.
  // Device proof: SecMain has RVA 0x1080 inside its PE32 section and printed
  // "running at 0xA0083080", so the image base is 0xA0083080 - 0x1080 =
  // 0xA0082000, which is exactly
  //   PcdSystemMemoryBase (0xA0000000) + text_offset (0x80000) + BootShim (0x2000)
  // i.e. where ABL actually decompressed the payload. Every earlier read of
  // "FV base + 0x28" therefore hit empty RAM, which is why the FV HOB printed a
  // perfect base/length and the first touch of the volume still faulted.
  //
  {"UEFI FD",0x00a0082000, 0x0000300000, AddMem, SYS_MEM, SYS_MEM_CAP, BsData, WRITE_BACK},
  // ---- Kernel / GuestVM / TZ / Display (OPPO uefiplat.cfg + DT) ----
  // Kernel is where ABL would put a Linux kernel in a stock boot. It starts
  // after the FD because the FD's old 0xA0000000..0xA2000000 span overlaps this
  // window and ValidateMemoryMap CpuDeadLoops on overlap.
  //
  // v71 — MemoryType Reserv -> Conv. These 28.5MB were being thrown away: we
  // never boot Linux, and XBL declares the window SYS_MEM / SYS_MEM_CAP, i.e.
  // ordinary tested DRAM. Turning it Conv hands it to the DXE allocator.
  //
  // Why the heap was short (v70's crash site, measured on device): of the 52MB
  // DXE Heap, ~8.8MB goes to the memory-type bins carved off the top, 6.65MB is
  // the decompressed inner FV that stays resident, the GOP text console holds a
  // full-screen 1080x2400x4 buffer (10.4MB), and 83 driver images add 9.2MB —
  // ~37MB in all. That is exactly where AllocatePoolPages started failing at
  // 0xA4625000 (37.3MB into the heap) while the seven Arch Protocols went
  // missing and DxeMain.c:581 asserted. This window lifts the usable pool to
  // roughly 66MB without touching the proven 0xA20E0000+ range.
  //
  // Confidence that the window is writable: it is XBL-declared system memory,
  // it is contiguous with the proven heap above, and our own FD has lived and
  // executed at 0xA0082000 inside the same ABL kernel window on every boot.
  // v169-BISECT: the "XNU Payload" Reserv window (0xA0382000+16MB) is
  // disabled while the v169 boot-loop is bisected (v169/v169a both loop,
  // v166 boots). Its hand-off design (OPPO ABL decompresses the blob in
  // place, so the XNUP container sits at FD-end = 0xA0382000; 0xF0000000
  // is unmapped by OPPO kernel page tables) is correct, but the memory-map
  // change itself is the highest-fatality variable left and must be
  // isolated. Restore once the real culprit is fixed.
  // v169 — "XNU Payload": the hand-off window for HakiOS (iOS) payloads.
  // The OPPO ABL decompresses the boot-image kernel blob IN PLACE at
  // PcdSystemMemoryBase + text_offset (proven by v60: the FD lands at
  // 0xA0082000 = 0xA0000000 + 0x80000 + 0x2000). Everything appended after
  // the FD in the blob therefore already sits in RAM at FD-end, with no
  // shim copy needed. 0xF0000000 itself is unusable here: it sits above
  // "TZ High Reserve" and outside every window OPPO's kernel page tables
  // map (cf. the 0xE1000000 write-abort, v4). So the XNU payload base is
  // the FD end itself: 0xA0082000 + 0x300000 (FV size) = 0xA0382000, the
  // first byte after the firmware volume. 16 MB holds the loader container
  // (~64KB) plus a kernel (15 MB measured). Reserv — the DXE allocator
  // must never hand these pages out, the payload has to survive until the
  // loader runs.
  // v183 — re-enabled: the v169 boot loop was the FD-base bug (fixed in
  // v178), not this window; the bisect disablement is obsolete.
  // v197 — 16 MB -> 24 MB: the root.apfs (the APFS container that becomes
  // md0, the boot's root filesystem) rides in the payload next to the
  // kernel (15.2 MB), so the window grows and the "Kernel" pool window
  // behind it shrinks by the same 8 MB.
  {"XNU Payload",0x00a0382000, 0x0001800000, AddMem, SYS_MEM, SYS_MEM_CAP, Reserv, WRITE_BACK_XN},
  {"Kernel",0x00a1b82000, 0x000047e000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv, WRITE_BACK_XN},
  {"Guest VM",0x00d0000000, 0x0008800000, AddMem, SYS_MEM, SYS_MEM_CAP, Reserv, WRITE_BACK_XN},
  {"QTEE",0x00d8800000, 0x0001800000, HobOnlyNoCacheSetting, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  {"TZApps Reserved",0x00da000000, 0x0007600000, HobOnlyNoCacheSetting, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  {"DBI Dump",0x00e3d00000, 0x0000f00000, NoHob, MMAP_IO, INITIALIZED, Conv, UNCACHED_UNBUFFERED_XN},
  {"Display Reserved",0x00e4d00000, 0x0002400000, AddMem, MEM_RES, SYS_MEM_CAP, Reserv, WRITE_THROUGH_XN},
  // ---- DDR carveouts & UEFI regions (OPPO uefiplat.cfg) ----
  {"IMEM Base",0x0014680000, 0x0000040000, NoHob, MMAP_IO, INITIALIZED, Conv, NS_DEVICE},
  {"IMEM Cookie Base",0x00146bf000, 0x0000001000, AddDev, MMAP_IO, INITIALIZED, Conv, NS_DEVICE},
  {"IPC_ROUTER_TOP",0x0000400000, 0x0000100000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
  {"SECURITY CONTROL",0x0000780000, 0x0000007000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
  {"QUP",0x0000800000, 0x0000300000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
  {"PRNG_CFG_PRNG",0x00010d0000, 0x0000010000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
  {"TCSR_TCSR_REGS",0x0001fc0000, 0x0000030000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
  {"PERIPH_SS",0x0008800000, 0x0000200000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
  {"USB",0x000a600000, 0x0004000000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
  {"AOSS",0x000b000000, 0x0004000000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
  {"TLMM_WEST",0x000f100000, 0x0000300000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
  {"TLMM_SOUTH",0x000f500000, 0x0000300000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
  {"TLMM_NORTH",0x000f900000, 0x0000300000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
  {"SMMU",0x0015000000, 0x00000d0000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
  {"APSS_HM",0x0017800000, 0x0000d99000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
  //
  // v168 — GPUCC, and the reason it is here.
  //
  // OPPO's own uefiplat.cfg [RegisterMap] lists 16 windows and GPUCC is not
  // one of them. Almost every other block this platform needs happens to fall
  // inside a window that IS listed -- CAMCC/VIDEOCC/DISPCC sit inside the
  // 0x0A600000+64MB "USB" span, and EPSS sits inside "APSS_HM" -- so the gap
  // never showed up in the stock boot, which never runs ClockDxe.
  //
  // ClockDxe is the first driver here that runs with the MMU on and touches
  // 0x03D91024 (gpucc+0x1024) and 0x03D91524 (gpucc+0x1524). On a map without
  // this entry those two accesses are the only ones in the whole driver that
  // land outside every region, so they raise a translation fault. That fault
  // is invisible from BDS: FrameBufferSerialPortRelease() has already run, and
  // CpuExceptionHandlerLib reports through SerialPortWrite() -- the panel just
  // freezes on the last frame, which is exactly the "cx: starting, then
  // garbage, no return" signature.
  //
  // 0x9000 is the size the kernel DTB gives the node (gpucc@3d90000), and the
  // window is disjoint from every other entry here (QUP ends at 0xA00000,
  // PERIPH_SS starts at 0x8800000).
  //
  {"GPUCC",0x0003d90000, 0x00009000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
  {"TZ High Reserve",0x00e7100000, 0x0008f00000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  // v238 — Free DDR High: 4GB..10GB (6 GB) from Android /proc/iomem
  // (e1600000-27fffffff : System RAM), starting at 0x100000000 to avoid
  // 0xE0000000..0xF0000000 carveouts. Gives >1GB window for 16KB XNU pages.
  {"Free DDR High",0x0100000000, 0x0180000000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv, WRITE_BACK_XN},
};

VOID
GetMemoryMap (
  OUT EFI_MEMORY_REGION_DESCRIPTOR **MemoryDescriptor,
  OUT UINT8                         *MemoryDescriptorCount)
{
  // Pass Data
  *MemoryDescriptor      = gMemoryDescriptor;
  *MemoryDescriptorCount = ARRAY_SIZE (gMemoryDescriptor);
}
