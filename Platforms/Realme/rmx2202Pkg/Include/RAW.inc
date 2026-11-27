!if $(USE_CUSTOM_DISPLAY_DRIVER) == 1
  #
  # v286: the realme GT's panel (Samsung AMS643YE01, DSI panel-id "SAMSUNG 3FC3"
  # -- matches the phone's kernel dts and the XBL splash pipeline). The XMLs
  # ship in the device's own XBL RawFiles set; the FFS GUIDs are lemonade's,
  # where the same panel files are proven wired.
  #
  FILE FREEFORM = AF5F5F8E-45C6-4B94-85B0-7015C2DAC322 {
    SECTION UI = "Panel_cupid20627_samsung_1080_2400_dsc_cmd.xml"
    SECTION RAW = Binaries/rmx2202/RawFiles/Panel_cupid20627_samsung_1080_2400_dsc_cmd.xml
  }

  FILE FREEFORM = E47D90C9-41A2-42FF-9DF0-43CE22069880 {
    SECTION UI = "Panel_cupid20627_samsung_1080_2400_dsc_cmd_120hz.xml"
    SECTION RAW = Binaries/rmx2202/RawFiles/Panel_cupid20627_samsung_1080_2400_dsc_cmd_120hz.xml
  }

  FILE FREEFORM = B8C3350B-F3F0-40FA-8FD5-A1097D923578 {
    SECTION UI = "Panel_cupid20627_samsung_1080_2400_dsc_cmd_dvt_120hz.xml"
    SECTION RAW = Binaries/rmx2202/RawFiles/Panel_cupid20627_samsung_1080_2400_dsc_cmd_dvt_120hz.xml
  }

!endif

  FILE FREEFORM = 21E9BDD9-6C3F-4F10-84A5-BBEC322741F1 {
    SECTION UI = "uefipil.cfg"
    SECTION RAW = Binaries/rmx2202/RawFiles/uefipil.cfg
  }

  FILE FREEFORM = 45FE4B7C-150C-45DA-A021-4BEB2048EC6F {
    SECTION UI = "QcomChargerCfg.cfg"
    SECTION RAW = Binaries/rmx2202/RawFiles/QcomChargerCfg.cfg
  }

  FILE FREEFORM = F780C779-DD7C-47CD-BD1A-5EB414C51704 {
    SECTION UI = "BATTERY.PROVISION"
    SECTION RAW = Binaries/rmx2202/RawFiles/BATTERY.PROVISION
  }

  FILE FREEFORM = A1E235DE-E825-4591-9623-C43175811826 {
    SECTION UI = "SecParti.cfg"
    SECTION RAW = Binaries/rmx2202/RawFiles/SecParti.cfg
  }
