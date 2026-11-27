##
#  Copyright (c) 2011 - 2022, ARM Limited. All rights reserved.
#  Copyright (c) 2014, Linaro Limited. All rights reserved.
#  Copyright (c) 2015 - 2020, Intel Corporation. All rights reserved.
#  Copyright (c) 2018, Bingxing Wang. All rights reserved.
#  Copyright (c) Microsoft Corporation.
#
#  SPDX-License-Identifier: BSD-2-Clause-Patent
#
#  realme GT 5G (RMX2202) — Snapdragon 888 (SM8350 / lahaina)
#  Ported from Project-Silicium venusPkg (Xiaomi Mi 11, same SoC).
##

################################################################################
#
# Defines Section - statements that will be processed to create a Makefile.
#
################################################################################
[Defines]
  PLATFORM_NAME                  = rmx2202
  PLATFORM_GUID                  = 21E1ABD9-496C-42F9-8E52-08F23472BEE5
  PLATFORM_VERSION               = 0.1
  DSC_SPECIFICATION              = 0x00010005
  OUTPUT_DIRECTORY               = Build/rmx2202Pkg

  #
  # Corpse mode, kept in step with [boot_shim] keep_panel in the build config.
  # 1 = SEC must not clear the panel on entry, so a reboot loop leaves the
  # previous run's final lines visible. Keep at 1 while chasing a DXE fault
  # that reboots instead of parking; set to 0 for clean runs.
  #
  DEFINE CORPSE_KEEP_PANEL           = 1
  SUPPORTED_ARCHITECTURES        = AARCH64
  BUILD_TARGETS                  = RELEASE|DEBUG
  SKUID_IDENTIFIER               = DEFAULT
  FLASH_DEFINITION               = rmx2202Pkg/rmx2202.fdf
  #
  # v286 (route B): vendor DisplayDxe on, backed by ClockStubDxe (the clock
  # protocol its clock-config code goes through) and the cupid20627 panel XMLs
  # in RAW.inc. The SimpleFbDxe path could only paint the XBL splash buffer --
  # nothing ever sent the command-mode frame commit, so the panel showed one
  # frame and went dark. DisplayDxe owns that commit path.
  #
  # v287 wedged the same way as v286 (black + watchdog reboot pre-BDS), so
  # I2CDxe was not the wedge. v288 (stub only, vendor stack out) booted clean,
  # so the wedge lives in DisplayDxe or CPRDxe. v289 = DisplayDxe in, CPRDxe
  # out: if it boots, CPRDxe was the wedge; if it wedges, DisplayDxe is.
  USE_CUSTOM_DISPLAY_DRIVER      = 1

  #
  # 0 = SM8350
  # 1 = SM8350-AB
  # 2 = SM8350-AC
  #
  # realme GT ships the plain SM8350 (Snapdragon 888), NOT the -AC (888+).
  #
  SOC_TYPE                       = 0

!include LahainaPkg/LahainaPkg.dsc.inc

[PcdsFixedAtBuild]
  #
  # DDR Memory
  #
  gArmTokenSpaceGuid.PcdSystemMemoryBase|0x80000000

  #
  # v30: the FV HOB is built from these two PCDs by PlatformPeim
  # (PlatformPeiLibNull does BuildFvHob(PcdFvBaseAddress, PcdFvSize)).
  # They were never defined here, so PcdGet64/PcdGet32 returned 0 and
  # BuildFvHob produced a zero-length FV HOB at address 0 — which is why
  # FfsFindNextVolume found no volume and FfsAnyFvFindFirstFile faulted.
  # The FD is one FV (FVMAIN_COMPACT) spanning the whole image.
  #
  gArmTokenSpaceGuid.PcdFvBaseAddress|0xA0082000
  gArmTokenSpaceGuid.PcdFvSize|0x300000

  #
  # UEFI Stack
  #
  gArmPlatformTokenSpaceGuid.PcdCPUCoresStackBase|0xA2000000
  gArmPlatformTokenSpaceGuid.PcdCPUCorePrimaryStackSize|0x40000

  #
  # SMBIOS
  #
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemManufacturer|"realme"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemModel|"realme GT 5G"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemRetailModel|"RMX2202"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemRetailSku|"RMX2202CN"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemBoardModel|"RMX2202"

  #
  # Simple Frame Buffer
  # realme GT panel: 6.43" Samsung AMS643YE01 1080x2400, DSC cmd mode, 120 Hz.
  # v46: tried 1080 (original) and 1088 — both shear the glyphs diagonally,
  # so the hardware pitch is neither. 1152 = 128-pixel-aligned, the other
  # candidate for SD888 MDSS and the next alignment step worth testing.
  #
  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferWidth|1080
  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferHeight|2400
  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferColorDepth|32
  #
  # Corpse mode companion: a reboot loop is too fast to photograph, so slow the
  # console down. The delay runs per newline, not per character, so 3000us costs
  # ~3ms per line and a 45-row screen stays legible while the loop turns over.
  #
  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferDelay|0

  #
  # Platform PEI
  #
  gQcomPkgTokenSpaceGuid.PcdPlatformType|"LA"

[BuildOptions]
  #
  # Corpse mode: SEC must not clear the panel when the build config asks it
  # not to, so a DXE fault that reboots the phone still leaves the last lines
  # on screen. Comes from [boot_shim] keep_panel via the DSC DEFINE above.
  #
  *_*_AARCH64_CC_FLAGS = -DCORPSE_KEEP_PANEL=$(CORPSE_KEEP_PANEL)

[LibraryClasses]
  #
  # Serial & Debug (FrameBuffer Text Console)
  #
  SerialPortLib|SiliciumPkg/Library/FrameBufferSerialPortLib/FrameBufferSerialPortLib.inf
  DebugLib|MdePkg/Library/BaseDebugLibSerialPort/BaseDebugLibSerialPort.inf

  #
  # Memory Libraries
  #
  MemoryMapLib|rmx2202Pkg/Library/MemoryMapLib/MemoryMapLib.inf

  #
  # QCOM Libraries
  #
  ConfigurationMapLib|rmx2202Pkg/Library/ConfigurationMapLib/ConfigurationMapLib.inf

  #
  # v169 — platform boot options with the "HakiOS (XNU)" entry
  # (overrides QcomPkg.dsc.inc's stock MassStorage-only version)
  #
  PlatformBootOptionsLib|rmx2202Pkg/Library/PlatformBootOptionsLib/PlatformBootOptionsLib.inf

[Components]
  #
  # ACPI Tables (resolved via Silicium-ACPI package path:
  #   Silicium-ACPI/Platforms/Realme/rmx2202/AcpiTables.inf)
  #
    rmx2202/AcpiTables.inf

  #
  # HakiOS (iOS) hand-off — the "HakiOS (XNU)" boot option's target.
  # v183: re-enabled after the v178 FD-base fix closed the v169 regression;
  # the loader path itself was never the bug.
  #
  rmx2202Pkg/Application/XnuLoader/XnuLoader.inf
