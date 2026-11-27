APRIORI DXE {
  INF MdeModulePkg/Core/Dxe/DxeMain.inf
  INF MdeModulePkg/Universal/PCD/Dxe/Pcd.inf

  INF MdeModulePkg/Universal/ReportStatusCodeRouter/RuntimeDxe/ReportStatusCodeRouterRuntimeDxe.inf
  INF MdeModulePkg/Universal/StatusCodeHandler/RuntimeDxe/StatusCodeHandlerRuntimeDxe.inf
  INF MdeModulePkg/Core/RuntimeDxe/RuntimeDxe.inf
  INF ArmPkg/Drivers/CpuDxe/CpuDxe.inf
  INF ArmPkg/Drivers/ArmGicDxe/ArmGicDxe.inf
  INF EmbeddedPkg/MetronomeDxe/MetronomeDxe.inf
  INF ArmPkg/Drivers/TimerDxe/TimerDxe.inf

  INF Binaries/rmx2202/QcomPkg/Drivers/SmemDxe/SmemDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/DALSYSDxe/DALSYSDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/HWIODxe/HWIODxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/ChipInfoDxe/ChipInfoDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/PlatformInfoDxe/PlatformInfoDxe.inf
  #DROP Binaries/rmx2202/QcomPkg/Drivers/ProjectInfoDxe/ProjectInfoDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/HALIOMMUDxe/HALIOMMUDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/ULogDxe/ULogDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/CmdDbDxe/CmdDbDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/PwrUtilsDxe/PwrUtilsDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/NpaDxe/NpaDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/RpmhDxe/RpmhDxe.inf
  #
  # v286 (route B): publish EFI_CLOCK before any consumer evaluates a depex or
  # LocateProtocols it. I2CDxe hard-depends on this protocol (unmet since v68,
  # so it never dispatched at all), DisplayDxe's clock-config code needs it for
  # the "full init" path, and UFSDxe/UsbConfigDxe/CPRDxe/EnvDxe locate it
  # opportunistically. lemonade puts its (working, stock) ClockDxe at the same
  # point in the list. See DXE.inc and docs/CLOCKDXE-FINDINGS.md.
  INF SiliciumPkg/Drivers/ClockStubDxe/ClockStubDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/VcsDxe/VcsDxe.inf
  #
  # v93: ClockDxe disabled again. v92 restored it and the device PROVED the
  # v68 reading was right all along: the panel stops dead on
  #
  #     >>> START 0x000A3D7C000 entry=0x000A3D7D000 .../ClockDxe/ClockDxe.dll
  #
  # and nothing follows -- no Clock_Init* failure line, and no ASSERT either.
  #
  # The v91 note below was wrong and is kept only to record the correction:
  # ClockDxe DOES link a private DebugLib, but so does SdccDxe, and SdccDxe's
  # assert printed to our console fine ("ASSERT SdccCoreClockLib.c +89"). A
  # private DebugLib printing at all means it is not swallowing output, so
  # ClockDxe's silence cannot be an assert. It is a genuine hang.
  #
  # Why venus gets away with this: its inf does not reference ClockDxe.efi at
  # all -- it loads ClockDxe.patched.efi, which differs from the stock image in
  # exactly 4 bytes. At file offset 0xbb4c it turns
  #
  #     bb4c: bl 0x6358        (03 ea ff 97)
  # into
  #     bb4c: nop              (1f 20 03 d5)
  #
  # so upstream already knew this driver wedges off the stock boot path and
  # neutered one call. rmx2202 ships the untouched OPPO binary (208896 bytes
  # vs venus 192512), so that patch address does not transfer.
  #
  # Next step is the patched-binary route, not re-enabling this line.
  #
  # v111: patched-binary route taken. ClockDxe.inf now points at
  # ClockDxe.patched.efi, which is the stock OPPO image with exactly the same
  # 4-byte change venus makes, at this device's own address:
  #
  #     venus   0xbb4c: bl 0x6358   -> nop
  #     rmx2202 0xe5a4: bl 0x638c   -> nop
  #
  # The call is "disable DCD dependency clock" (the format string sits at
  # 0x1589c: "Failed to Disable DCD dependency clock %s"), and both binaries
  # reach it from an identical loop whose callee has an identical body
  # (ldrb [x8,#0x6d] / tbnz #3 / ubfx x1,#16,#16 / compare 1,2,3). That is
  # the evidence the patch transfers; the offset alone would not be.
  #
  # v112 FLASHED AND DISPROVED IT. The panel still stops on
  #
  #     >>> START .../ClockDxe/ClockDxe.dll
  #
  # exactly as the unpatched v92 did. Disassembling the entry point shows why
  # the DCD loop was never on the failing path:
  #
  #   0x1000 (AddressOfEntryPoint)
  #     -> 0x10f4 -> 0x1110 -> 0xd5cc
  #         d5cc: ldr x0, [0xd690]      ; global, initial value 0
  #         d5dc: adr x1, 0xd5e8        ; jump table d600 / d5f0 / d5f8
  #         d5e0: ldr x2, [x1, x0]
  #         d5e4: br  x2                ; -> d600
  #         d60c: smc #0                ; SCM owner=0x02 (QSEE) svc=0x06 fn=1
  #         d610: cmp w0, #0
  #         d614: b.gt 0xd60c           ; retry while positive
  #
  # `smc #0` is a TrustZone handshake that does not return under BootShim. The
  # APRIORI note further down already records the same class of failure for
  # FeatureEnablerDxe (SmcId 0x32000105 -> 0xFFFFFFFF, then a spin at
  # QseeComDxe.c +134 "waiting for a completion flag that only OPPO's normal
  # boot path ever sets"). ClockDxe is a second instance of that pattern.
  #
  # So ClockDxe is NOT recoverable here, and the whole PMIC stack that hangs
  # off it is out of reach:
  #
  #     ClockDxe x  ->  PmicDxe x  ->  PMIC-GPIO/PMIC-SDAM x  ->  ButtonsDxe x
  #
  # Input therefore comes from USB HID instead; see BringUpUsbHost in
  # BootManager.c, re-enabled in v113 now that the heap problem it hit in v97
  # was fixed by the v101 FatPkg cache change.
  #
  #INF Binaries/rmx2202/QcomPkg/Drivers/ClockDxe/ClockDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/ICBDxe/ICBDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/ShmBridgeDxe/ShmBridgeDxeLA.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/TzDxe/ScmDxeLA.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/TLMMDxe/TLMMDxe.inf
  # v286: see DXE.inc -- first dispatch since v68 wedged the boot pre-BDS;
  # suspected gated-QUP AXI stall behind the no-op clock stub.
  #INF Binaries/rmx2202/QcomPkg/Drivers/I2CDxe/I2CDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/SPMIDxe/SPMIDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/PmicDxe/PmicDxeLa.inf

  INF MdeModulePkg/Universal/Disk/DiskIoDxe/DiskIoDxe.inf
  INF MdeModulePkg/Universal/Disk/PartitionDxe/PartitionDxe.inf
  INF MdeModulePkg/Universal/Disk/UnicodeCollation/EnglishDxe/EnglishDxe.inf

  # v91: SdccDxe dropped — it asserts in SdccCoreClockLib.c +89 because ClockDxe
  # (gone since v68) never published gcc_sdcc2_apps_clk, and its private
  # DebugLib deadloops instead of returning. See the full chain in DXE.inc.
  #
  # v111: the reason is gone. ClockDxe runs again, so gcc_sdcc2_apps_clk is
  # programmed before this module's depex is evaluated. Kept commented for the
  # v111 diagnostic boot on purpose -- if the image still fails, having SDCC
  # out of the picture keeps ClockDxe's own behaviour unambiguous. Re-enable
  # right after that, because Android's boot path needs the SD card controller.
  #INF Binaries/rmx2202/QcomPkg/Drivers/SdccDxe/SdccDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/UFSDxe/UFSDxe.inf

  INF FatPkg/EnhancedFatDxe/Fat.inf

  INF Binaries/rmx2202/QcomPkg/Drivers/TzDxe/TzDxeLA.inf

  INF MdeModulePkg/Universal/Variable/RuntimeDxe/VariableRuntimeDxe.inf

  INF Binaries/rmx2202/QcomPkg/Drivers/DDRInfoDxe/DDRInfoDxe.inf

  #
  # EnvDxe runs unconditionally (its depex is TRUE) and asserts when
  # LocateProtocol(EFI_DDRGETINFO_PROTOCOL) fails. DDRInfoDxe is the only
  # driver that publishes that protocol, so EnvDxe has to be dispatched after
  # it. Upstream realme platforms put EnvDxe third in APRIORI and DDRInfoDxe
  # near the end, which works only because their EnvDxe tolerates EFI_NOT_FOUND;
  # this device's build does not -- it hits ASSERT_EFI_ERROR and parks.
  #
  INF Binaries/rmx2202/QcomPkg/Drivers/EnvDxe/EnvDxe.inf

  INF MdeModulePkg/Universal/ResetSystemRuntimeDxe/ResetSystemRuntimeDxe.inf

  #
  # rm x2202 — FeatureEnablerDxe disabled (v81).
  #
  # Its entry point asks TrustZone, via QseeComDxe inside TzDxeLA.efi, to
  # register an application memory region:
  #
  #   APP_REGION_NOTIFICATION_CMD, SmcId 0x32000105
  #   TzStatus = 0xFFFFFFFF   (unsupported)
  #   status 3 = EFI_UNSUPPORTED
  #   ASSERT [QseeComDxe] QseeComDxe.c +134: !EFI_ERROR (Status)
  #
  # and then the CPU never comes back. Disassembly of TzDxeLA shows why the
  # assertion does not simply print and continue: that module links its OWN
  # private debug implementation, keyed off a byte baked into its .data at
  # VA 0x9CCE = 0x06 (bit0 ASSERT off, bit1 PRINT on, bit2 DEBUG_CODE on).
  # It never consults PcdDebugPropertyMask, which is why the v80 change to
  # that PCD had no effect on this path.
  #
  # The stop is in that private flush at 0x7D58:
  #
  #   7d74:  str  xzr, [sp, #8]
  #   7d78:  ldr  x8,  [sp, #8]
  #   7d7c:  cbz  x8,  0x7d78      ; spin until somebody writes a stack slot
  #
  # It waits for a completion flag that only OPPO's normal boot path ever
  # sets, so under BootShim it spins forever.
  #
  # Nothing we control can make stock TZ accept that SMC: TZ (QTEE/TZApps) is
  # untouched original firmware and the command is a property of OPPO's own
  # boot flow. So FeatureEnablerDxe is dropped from the build, exactly as
  # ClockDxe was in v68 -- a bisect step, not a verdict. Re-enable it once the
  # rest of DXE is known to work, and revisit whether it is needed at all.
  #
  #INF Binaries/rmx2202/QcomPkg/Drivers/FeatureEnablerDxe/FeatureEnablerDxe.inf

!if $(USE_CUSTOM_DISPLAY_DRIVER) == 1
  INF Binaries/rmx2202/QcomPkg/Drivers/DisplayDxe/DisplayDxe.inf
!else
  INF SiliciumPkg/Drivers/SimpleFbDxe/SimpleFbDxe.inf
!endif

  INF Binaries/rmx2202/QcomPkg/Drivers/PILProxyDxe/PILProxyDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/PILDxe/PILDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/SPSSDxe/SPSSDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/IPCCDxe/IPCCDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/GLinkDxe/GLinkDxe.inf

  INF MdeModulePkg/Universal/WatchdogTimerDxe/WatchdogTimer.inf
  INF MdeModulePkg/Universal/SecurityStubDxe/SecurityStubDxe.inf
  INF EmbeddedPkg/EmbeddedMonotonicCounter/EmbeddedMonotonicCounter.inf
  INF EmbeddedPkg/RealTimeClockRuntimeDxe/RealTimeClockRuntimeDxe.inf
  INF MdeModulePkg/Universal/PrintDxe/PrintDxe.inf
  INF MdeModulePkg/Universal/DevicePathDxe/DevicePathDxe.inf
  INF MdeModulePkg/Universal/CapsuleRuntimeDxe/CapsuleRuntimeDxe.inf
  INF MdeModulePkg/Universal/HiiDatabaseDxe/HiiDatabaseDxe.inf
  #
  # v103: the console stack now runs BEFORE BdsDxe.
  #
  # These three used to sit at the very end of this file, 26 entries after
  # BdsDxe. APRIORI is dispatch order, so on device the sequence was:
  #
  #   1. BdsDxe starts, calls PlatformBootManagerBeforeConsole
  #   2. that writes DisplayDevicePath into the ConOut variable
  #   3. but ConSplitterDxe has not been dispatched yet, so gST->ConOut is
  #      still the bare system-table placeholder
  #   4. BDS connects consoles -> "[Bds] Connect ConIn failed - Not Found!!!"
  #   5. BDS loads BootManagerMenuApp.efi
  #   6. the app calls gST->ConOut->ClearScreen / SetCursorPosition /
  #      OutputString -- and every one of those silently does nothing, because
  #      there is no TextOut backend behind ConSplitter yet. The menu ran and
  #      drew nothing, which is exactly what the panel showed.
  #
  # ConSplitterDxe is what publishes a usable gST->ConOut: it is an aggregator
  # that forwards to every TextOut that ConPlatformDxe registered, and it is
  # the only thing that makes ClearScreen/OutputString real. SimpleTextInOutSerial
  # is the TextOut instance that renders through SerialPortWrite, i.e. through
  # FrameBufferSerialPortLib -- the same single renderer the panel already uses,
  # so moving it up does not reintroduce the second font.
  #
  # This is the order every upstream EDK2 platform uses; the console has to
  # exist before the boot manager starts using it.
  #
  INF EmbeddedPkg/SimpleTextInOutSerial/SimpleTextInOutSerial.inf
  INF MdeModulePkg/Universal/Console/ConPlatformDxe/ConPlatformDxe.inf
  INF MdeModulePkg/Universal/Console/ConSplitterDxe/ConSplitterDxe.inf
  #
  # v106: GraphicsConsoleDxe is BACK. v97 removed it to stop the two-size log,
  # but that left ConOut backed only by SimpleTextInOutSerial, whose
  # SetCursorPosition merely assigns a variable -- no 2D addressing at all.
  # BootManagerMenuApp draws a box at explicit (col,row) coordinates, so on a
  # sequential stream it draws nothing usable and then blocks in WaitForEvent.
  #
  # The two-font problem is fixed from the other end instead: the BDS now calls
  # FrameBufferSerialPortRelease() in PlatformBootManagerAfterConsole, which
  # makes DEBUG() stop painting to the framebuffer. From that moment this driver
  # is the only writer, so its font and colour are what the user sees. Before
  # that moment ConOut does not exist yet, so the DEBUG() renderer is the only
  # thing that can show anything -- which is why both are needed.
  #
  INF MdeModulePkg/Universal/Console/GraphicsConsoleDxe/GraphicsConsoleDxe.inf

  #
  # v109: THE INPUT CHAIN HAS TO BE DISPATCHED BEFORE BDS.
  #
  # ButtonsDxe used to sit 18 entries AFTER BdsDxe. APRIORI is dispatch order,
  # so when BDS ran PlatformBootManagerBeforeConsole the button driver did not
  # exist yet:
  #
  #   - the ConIn scan found exactly one SimpleTextIn handle, and that handle
  #     belongs to SimpleTextInOutSerial (it publishes TextIn as well as
  #     TextOut). Its ReadKeyStroke always returns NOT_READY, so the "of 1"
  #     in the SetupKeypad message was that pseudo-device, not a keyboard;
  #   - registering it satisfied ConPlatform, so the log looked healthy, but no
  #     physical key could ever arrive;
  #   - by the time ButtonsDxe did run, ConPlatform had already decided what
  #     belongs to the console, and the menu was blocked in WaitForEvent.
  #
  # That is why the panel drew perfectly and ignored every press.
  #
  # GpiDxe and PmicGlinkDxe move up with it: ButtonsDxe reads the volume/power
  # keys through the GPIO and PMIC interfaces those two publish. TLMMDxe,
  # I2CDxe and PmicDxe are already above this point.
  #
  INF Binaries/rmx2202/QcomPkg/Drivers/GpiDxe/GpiDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/PmicGlinkDxe/PmicGlinkDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/ButtonsDxe/ButtonsDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/UCDxe/UCDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/RNGDxe/RNGDxe.inf

  INF MdeModulePkg/Universal/BdsDxe/BdsDxe.inf

  INF Binaries/rmx2202/QcomPkg/Drivers/SPIDxe/SPIDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/UsbPwrCtrlDxe/UsbPwrCtrlDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/QcomChargerDxe/QcomChargerDxeLA.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/ChargerExDxe/ChargerExDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/UsbfnDwc3Dxe/UsbfnDwc3Dxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/XhciPciEmulationDxe/XhciPciEmulationDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/XhciDxe/XhciDxe.inf

  INF MdeModulePkg/Bus/Usb/UsbBusDxe/UsbBusDxe.inf
  INF MdeModulePkg/Bus/Usb/UsbKbDxe/UsbKbDxe.inf
  INF MdeModulePkg/Bus/Usb/UsbMassStorageDxe/UsbMassStorageDxe.inf

  INF Binaries/rmx2202/QcomPkg/Drivers/UsbMsdDxe/UsbMsdDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/UsbDeviceDxe/UsbDeviceDxe.inf
  INF Binaries/rmx2202/QcomPkg/Drivers/UsbConfigDxe/UsbConfigDxe.inf
!if $(USE_CUSTOM_DISPLAY_DRIVER) == 1
  # v289 bisect: CPRDxe out (see DXE.inc).
  #INF Binaries/rmx2202/QcomPkg/Drivers/CPRDxe/CPRDxe.inf
!endif

  #
  # v103: the console stack moved up, above BdsDxe. See the note there.
  #
}
