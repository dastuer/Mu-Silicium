  INF MdeModulePkg/Core/Dxe/DxeMain.inf
  INF MdeModulePkg/Universal/PCD/Dxe/Pcd.inf

  INF Binaries/rmx2202/QcomPkg/Drivers/EnvDxe/EnvDxe.inf

  INF MdeModulePkg/Universal/ReportStatusCodeRouter/RuntimeDxe/ReportStatusCodeRouterRuntimeDxe.inf
  INF MdeModulePkg/Universal/StatusCodeHandler/RuntimeDxe/StatusCodeHandlerRuntimeDxe.inf
  INF ArmPkg/Drivers/CpuDxe/CpuDxe.inf
  INF MdeModulePkg/Core/RuntimeDxe/RuntimeDxe.inf
  INF MdeModulePkg/Universal/SecurityStubDxe/SecurityStubDxe.inf

  INF Binaries/rmx2202/QcomPkg/Drivers/ShmBridgeDxe/ShmBridgeDxeLA.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/TzDxe/ScmDxeLA.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/TzDxe/TzDxeLA.inf

  INF MdeModulePkg/Universal/WatchdogTimerDxe/WatchdogTimer.inf
  INF MdeModulePkg/Universal/CapsuleRuntimeDxe/CapsuleRuntimeDxe.inf
  INF MdeModulePkg/Universal/Variable/RuntimeDxe/VariableRuntimeDxe.inf
  INF EmbeddedPkg/EmbeddedMonotonicCounter/EmbeddedMonotonicCounter.inf
  INF MdeModulePkg/Universal/ResetSystemRuntimeDxe/ResetSystemRuntimeDxe.inf
  INF EmbeddedPkg/RealTimeClockRuntimeDxe/RealTimeClockRuntimeDxe.inf
  INF EmbeddedPkg/MetronomeDxe/MetronomeDxe.inf
  INF MdeModulePkg/Universal/HiiDatabaseDxe/HiiDatabaseDxe.inf
  INF ArmPkg/Drivers/ArmGicDxe/ArmGicDxe.inf
  INF ArmPkg/Drivers/TimerDxe/TimerDxe.inf

  INF Binaries/rmx2202/QcomPkg/Drivers/ChipInfoDxe/ChipInfoDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/PlatformInfoDxe/PlatformInfoDxe.inf
  #DROP Binaries/rmx2202/QcomPkg/Drivers/ProjectInfoDxe/ProjectInfoDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/DALSYSDxe/DALSYSDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/HALIOMMUDxe/HALIOMMUDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/HWIODxe/HWIODxe.inf

  INF MdeModulePkg/Universal/DevicePathDxe/DevicePathDxe.inf
  INF MdeModulePkg/Universal/Disk/DiskIoDxe/DiskIoDxe.inf
  INF MdeModulePkg/Universal/Disk/PartitionDxe/PartitionDxe.inf
  INF FatPkg/EnhancedFatDxe/Fat.inf
  INF MdeModulePkg/Universal/Disk/UnicodeCollation/EnglishDxe/EnglishDxe.inf

  INF Binaries/rmx2202/QcomPkg/Drivers/UFSDxe/UFSDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/CmdDbDxe/CmdDbDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/PwrUtilsDxe/PwrUtilsDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/RpmhDxe/RpmhDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/NpaDxe/NpaDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/ULogDxe/ULogDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/VcsDxe/VcsDxe.inf
  #
  # v93: disabled again — v92 proved v68 right and the v91 reasoning below
  # wrong. On device the panel stops on
  #
  #     >>> START 0x000A3D7C000 entry=0x000A3D7D000 .../ClockDxe/ClockDxe.dll
  #
  # with no Clock_Init* line and no ASSERT after it. ClockDxe does link a
  # private DebugLib, but SdccDxe does too and SdccDxe's assert DID reach the
  # console, so that library is not swallowing output. Silence here is a real
  # hang, exactly as v68 concluded.
  #
  # venus works because it loads ClockDxe.patched.efi, not the stock image:
  # a 4-byte change at file offset 0xbb4c turns "bl 0x6358" (03 ea ff 97)
  # into "nop" (1f 20 03 d5). Upstream had already worked around this wedge.
  #
  # v111: patch applied to rmx2202's own image. The equivalent call here is at
  # file offset 0xe5a4 ("bl 0x638c", 7a df ff 97 -> nop), found by locating the
  # same string "Failed to Disable DCD dependency clock %s" (now at 0x1589c) and
  # the same surrounding loop.
  #
  # v112 FLASHED AND DISPROVED IT: the panel still stops on
  # ">>> START .../ClockDxe/ClockDxe.dll", identical to unpatched v92.
  # ClockDxe's entry point (0x1000 -> 0x10f4 -> 0xd5cc) dispatches through
  # `smc #0` with owner=0x02 (QSEE) and never returns under BootShim, so no
  # patch to the DCD loop can help. See the full disassembly walk-through in
  # APRIORI.inc. ClockDxe stays out of the build; input comes from USB HID.
  #INF Binaries/rmx2202/QcomPkg/Drivers/ClockDxe/ClockDxe.inf
  #
  # v286 (route B): ClockStubDxe replaces ClockDxe's *protocol*, not its init.
  # The stock driver died writing gated GPUCC/CAMCC/VIDEOCC blocks from
  # Clock_InitTarget (AXI store stall; see docs/CLOCKDXE-FINDINGS.md -- the
  # v112 "smc" reading was the entry-point handshake, not the hang). XBL has
  # already left every display/UFS/USB clock enabled at splash rates, so a
  # no-op EFI_CLOCK_PROVIDER covers every consumer: DisplayDxe's clock-config
  # path (the whole point), I2CDxe's hard depex (unmet since v68 -- it never
  # dispatched at all), and UFSDxe/UsbConfigDxe/CPRDxe/EnvDxe lookups.
  INF SiliciumPkg/Drivers/ClockStubDxe/ClockStubDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/ICBDxe/ICBDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/SmemDxe/SmemDxe.inf
  INF MdeModulePkg/Universal/BdsDxe/BdsDxe.inf
  INF EmbeddedPkg/SimpleTextInOutSerial/SimpleTextInOutSerial.inf
  INF MdeModulePkg/Universal/PrintDxe/PrintDxe.inf
  INF MdeModulePkg/Universal/Console/ConPlatformDxe/ConPlatformDxe.inf
  INF MdeModulePkg/Universal/Console/ConSplitterDxe/ConSplitterDxe.inf
  #
  # v106: GraphicsConsoleDxe restored. v97 dropped it to kill the two-size log,
  # and the reasoning above is still true as far as it goes -- but it traded a
  # cosmetic problem for a functional one. With only SimpleTextInOutSerial
  # backing ConOut, SetCursorPosition just assigns a variable and ClearScreen
  # just resets it, so the console has no 2D addressing. BootManagerMenuApp
  # draws at explicit coordinates, so it painted nothing and then sat in
  # WaitForEvent forever (the "[Bds] Connect ConIn failed" line is its
  # ReadKeyStroke).
  #
  # The double-renderer problem is now solved at the source: the BDS calls
  # FrameBufferSerialPortRelease() in PlatformBootManagerAfterConsole, so
  # DEBUG() output stops painting to the framebuffer once ConOut is live. Each
  # phase has exactly one writer, and both are needed -- early boot has no
  # ConOut, and late boot needs real cursor addressing.
  #
  INF MdeModulePkg/Universal/Console/GraphicsConsoleDxe/GraphicsConsoleDxe.inf

!if $(USE_CUSTOM_DISPLAY_DRIVER) == 1
  #
  # v289 bisect: with the stub + DisplayDxe + CPRDxe all new (v286/v287) the
  # boot wedged pre-BDS; v288 (stub only) boots clean, so the wedge lives in
  # DisplayDxe or CPRDxe. CPRDxe out for this build -- it touches core-power/
  # rail state that nothing else in this tree has ever driven on rmx2202.
  #INF Binaries/rmx2202/QcomPkg/Drivers/CPRDxe/CPRDxe.inf
!endif
  INF Binaries/rmx2202/QcomPkg/Drivers/GpiDxe/GpiDxe.inf
  #
  # v286: I2CDxe's depex (hard on the clock protocol) was satisfied for the
  # first time since v68 by ClockStubDxe, and the boot wedged in DXE before
  # BDS -- no logdump write, watchdog reboot, rollback to slot b. Prime
  # suspect: I2CDxe probing QUP engines whose geni-se clocks the stub
  # (deliberately) does not really enable -- an AXI read into a gated block
  # stalls forever, the same death ClockDxe itself died. Touch uses XNU's own
  # bit-bang driver (v270), not this stack. Revisit only with a stub that can
  # really turn geni-se clocks on.
  #
  #INF Binaries/rmx2202/QcomPkg/Drivers/I2CDxe/I2CDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/SPIDxe/SPIDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/SPMIDxe/SPMIDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/PmicDxe/PmicDxeLa.inf
  #
  # rm x2202 — v91. Disabled: it asserts on a clock this build does not
  # provide, and its private DebugLib turns that assert into a deadloop.
  #
  # SdccDxe subscribes to gSdCardInitGuid, which QcomPkg's
  # DeviceBootManagerAfterConsole signals unconditionally:
  #
  #   PlatformBootManager.c:32  CreateEventEx (..., &gSdCardInitGuid, ...)
  #   PlatformBootManager.c:38  SignalEvent (InitEvent)
  #
  # That reaches SdccDxe's notify callback, which brings up the SD controller
  # and asks NPA for gcc_sdcc2_apps_clk. Those clock nodes are published by
  # ClockDxe, and ClockDxe has been out of the build since v68, so the lookup
  # returns EFI_NOT_FOUND:
  #
  #   ASSERT_EFI_ERROR (Status = Not Found)
  #   ERROR: C9000002:V03000007 IO F10F76DB-42C1-533F-34A8-69BE24653110
  #   ASSERT SdccCoreClockLib.c +89: !EFI_ERROR (eResult)
  #
  # F10F76DB-42C1-533F-34A8-69BE24653110 is SdccDxe's own FILE_GUID, and the
  # "ASSERT %a +%d: %a" format string is that module's private DebugLib, so the
  # deadloop lives inside the prebuilt binary and PcdDebugPropertyMask (0x0F)
  # never reaches it -- the same trap as TzDxeLA in v81. The APSS watchdog then
  # bites and the phone reboots before the panel can be read.
  #
  # No SD card is involved in booting Windows on this device (UFS is the boot
  # medium), so dropping the driver is a bisect step, not a verdict. Put this
  # line back once ClockDxe is restored and NPA really has the sdcc nodes.
  #
  #INF Binaries/rmx2202/QcomPkg/Drivers/SdccDxe/SdccDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/TLMMDxe/TLMMDxe.inf
  #
  # rm x2202 — v81. Disabled: its TrustZone app-region registration
  # (SmcId 0x32000105) is unsupported by stock TZ under BootShim, and
  # TzDxeLA's private flush then spins forever. Full analysis at the same
  # entry in APRIORI.inc.
  #
  #INF Binaries/rmx2202/QcomPkg/Drivers/FeatureEnablerDxe/FeatureEnablerDxe.inf

!if $(USE_CUSTOM_DISPLAY_DRIVER) == 1
  INF Binaries/rmx2202/QcomPkg/Drivers/DisplayDxe/DisplayDxe.inf
!else
  INF SiliciumPkg/Drivers/SimpleFbDxe/SimpleFbDxe.inf
!endif

  INF Binaries/rmx2202/QcomPkg/Drivers/ButtonsDxe/ButtonsDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/ChargerExDxe/ChargerExDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/IPCCDxe/IPCCDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/GLinkDxe/GLinkDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/PmicGlinkDxe/PmicGlinkDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/QcomChargerDxe/QcomChargerDxeLA.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/UsbPwrCtrlDxe/UsbPwrCtrlDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/TsensDxe/TsensDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/DDRInfoDxe/DDRInfoDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/UsbfnDwc3Dxe/UsbfnDwc3Dxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/XhciPciEmulationDxe/XhciPciEmulationDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/XhciDxe/XhciDxe.inf

  INF MdeModulePkg/Bus/Usb/UsbBusDxe/UsbBusDxe.inf
  INF MdeModulePkg/Bus/Usb/UsbKbDxe/UsbKbDxe.inf
  INF MdeModulePkg/Bus/Usb/UsbMassStorageDxe/UsbMassStorageDxe.inf

  INF Binaries/rmx2202/QcomPkg/Drivers/UsbMsdDxe/UsbMsdDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/UsbDeviceDxe/UsbDeviceDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/UsbConfigDxe/UsbConfigDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/UsbInitDxe/UsbInitDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/UCDxe/UCDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/RNGDxe/RNGDxe.inf
  #INF Binaries/rmx2202/QcomPkg/Drivers/PILDxe/PILDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/PILProxyDxe/PILProxyDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/SPSSDxe/SPSSDxe.inf
