_Head:
  adr   x1, _Payload    /* Set _Entry address */
  b     _Start          /* Jump to the real code */

#if REQUIRES_KERNEL_HEADER == 1
_StackBase:
  .quad TEXT_OFFSET     /* Text Offset (arm64: RAM-base-relative; OPPO ABL honors it) */

_StackSize:
  .quad FD_SIZE         /* Image Size */
  .quad 0               /* Flags */
  .quad 0               /* Reserved */
  .quad 0               /* Reserved */
  .quad 0               /* Reserved */
  .ascii "ARM\x64"      /* ARM64 Magic */
  .long  0              /* Reserved */
#endif

_Start:
  /* 0. v135: stash ABL's x0 (pointer to the /memory-patched DTB) for the BDS
     diagnostic, before any other code can clobber it. The slot is
     FD base + FV size - 0x18 = 0xA0082000 + 0x300000 - 0x18 = 0xA037FFE8,
     i.e. inside the FV's unused tail. ABL's decompressor wrote the whole 3MB,
     so this page is mapped writable here, and the FV parser never looks at
     free space. BDS reads {magic, x0} and parses /memory if it looks sane. */
  movz  x5, #0xffe8
  movk  x5, #0xa037, lsl #16
  movz  x6, #0xd7b0
  movk  x6, #0x0001, lsl #16
  str   x6, [x5]
  str   x0, [x5, #8]

  /* 1. 强制将 SP 切换到安全的 UEFI Stack 顶部 (0xA2000000 ~ 0xA2040000) */
  movz  x4, #0x0000
  movk  x4, #0xa204, lsl #16
  mov   sp, x4

  /* 2. CLEAR the whole visible framebuffer ----
     The framebuffer is ordinary DRAM that survives a reset, so without this
     each boot would show a mixture of its own painting and the previous one's
     leftovers, and "band absent" would stop being a fact. 0xE4D00000 is the
     only buffer writes survive on (0xE1000000 aborts on write).

     CORPSE MODE: with KEEP_PANEL=1 the clear is skipped on purpose, so that
     after a reboot loop the panel still shows the LAST thing the previous run
     printed. The firmware is now past SEC and into DXE, where a fault reboots
     the phone instead of parking on a stripe pattern -- and that reboot is the
     only copy of the failure. Leaving the panel alone turns it into evidence. */
#if KEEP_PANEL == 0
  movz  x6, #0x0000
  movk  x6, #0xe4d0, lsl #16
  mov   x7, #0
  movz  x8, #0x0000
  movk  x8, #0x005e, lsl #16   /* 5.875MB, the whole visible window */
6:stp   x7, x7, [x6], #16
  subs  x8, x8, #16
  b.ne  6b
  dsb   sy
#endif


  /* ---- verify the FD really is where x1 points, then jump ----
     GenFv writes a branch to the SEC entry into FD[0]; bits 31:26 == 0b000101
     is the ARM64 unconditional-branch opcode. If that is not there, x1 is
     pointing at something other than the firmware volume and jumping would
     fault with no readout, so park instead. No diagnostic painting: the
     firmware itself reports its progress, and a bare black screen means the
     payload never reached SEC. */
  ldr   w2, [x1]
  lsr   w2, w2, #26
  cmp   w2, #5
  b.ne  _Dead

  /* ---- flush the stores and the I-cache, then execute the FD in place ---- */
  dsb   sy
  ic    ialluis
  dsb   sy
  isb
  br    x1

_Dead:
  b     _Dead

.text
.align 13

/* ---- PAYLOAD PLACEMENT: this must be EXACTLY one 8KB page ----
   ROOT CAUSE OF v1..v13 (found in v14): `.align 12` put _Payload at 0x1000,
   but the compiled .text is 0x1018 bytes long — the compiler parks its
   constant pool (the 0xff0000ff / 0xff00ff00 literals) at the very end of
   .text, i.e. AT 0x1000..0x1018. objcopy -O binary then emits 0x1018 bytes,
   and build_uefi.py concatenates BootShim.bin + FD, so the real FD starts at
   0x1018, not 0x1000.
   `adr x1, _Payload` produced 0x80081000 while the FD really sat at
   0x80081018, so `br x1` jumped 24 bytes short — straight into the constant
   pool. 0xff0000ff is not a valid A64 instruction, so the CPU took an
   exception on the very first fetch and ABL's vector table spun forever.
   Every "boot dies before the first SEC paint" reading was this one bug.
   v8's bit stripes "confirming" x1 = 0x80081000 were decoded correctly and
   matched FD_BASE — both were simply 24 bytes too low.
   FIX: align to 8KB so _Payload = 0x2000 and the emitted .bin is exactly
   0x2000 bytes, with FD_BASE bumped to 0x80082000 to match. The Makefile
   asserts the emitted .bin size so a silent drift is impossible: if the code
   ever outgrows one 8KB page the build fails instead of producing an image
   that faults on entry. */

_Payload:
