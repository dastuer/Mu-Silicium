#!/bin/sh
# BootShim/Makefile expects an objcopy at ../scripts/objcopy-wrapper.sh when
# llvm-objcopy is not on PATH. Resolve one: Homebrew LLVM, then anything
# objcopy-ish. (-O binary just flattens the ELF, arch-agnostic.)
for c in /opt/homebrew/opt/llvm/bin/llvm-objcopy \
         /usr/local/opt/llvm/bin/llvm-objcopy \
         $(command -v llvm-objcopy) \
         $(command -v objcopy) ; do
    if [ -n "$c" ] && [ -x "$c" ]; then
        exec "$c" "$@"
    fi
done
echo "objcopy-wrapper: no objcopy found" >&2
exit 1
