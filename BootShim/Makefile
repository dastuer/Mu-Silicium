ARCH              = arm64
TARGET            = aarch64-linux-gnu
CC                = clang
CFLAGS            = --target=$(TARGET)
# Prefer the real llvm-objcopy; this Mac ships none, so fall back to the
# scripts/objcopy-wrapper.sh shim (scripts/elf2bin.py), which flattens
# sections the same way objcopy -O binary does. Command-line OBJCOPY= still
# overrides both.
OBJCOPY           = $(shell command -v llvm-objcopy 2>/dev/null || echo $(CURDIR)/../scripts/objcopy-wrapper.sh)

all: BootShim.elf BootShim.bin

# The payload is concatenated directly after BootShim.bin by build_uefi.py, so
# _Payload (at 0x2000) must coincide with the emitted binary's end. A mismatch
# here is exactly the v1..v13 bug: br x1 landing in the constant pool instead
# of the UEFI FD. Fail loudly rather than ship an image that faults on entry.
BootShim.bin: BootShim.elf
	$(OBJCOPY) -O binary $< $@
	@sz=`wc -c < $@`; \
	 if [ "$$sz" -ne 8192 ]; then \
	   echo "ERROR: $@ is $$sz bytes, expected exactly 8192 (=0x2000)"; \
	   echo "       _Payload is at 0x2000 — a different binary size breaks the"; \
	   echo "       BootShim+FD layout and FD_BASE=0x80082000."; \
	   rm -f $@; exit 1; \
	 fi

BootShim.elf: BootShim.S
	$(CC) ${CFLAGS} -c $< -o $@ -DREQUIRES_KERNEL_HEADER=$(REQUIRES_KERNEL_HEADER) -DFD_BASE=$(FD_BASE) -DFD_SIZE=$(FD_SIZE) -DTEXT_OFFSET=$(TEXT_OFFSET) -DKEEP_PANEL=$(KEEP_PANEL)

BootShim.S:
