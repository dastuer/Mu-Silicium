/**
  Copyright (C) Microsoft Corporation. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Library/DebugLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/BaseLib.h>
#include <Library/DevicePathLib.h>

#include <Protocol/SimpleTextInEx.h>

#include "BootManager.h"

//
// Global Variables
//
STATIC EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL *mSimpleInExProtocol  = NULL;
STATIC VOID                              *mNotifyHandle        = NULL;
STATIC BOOLEAN                            mEnterBootManager    = FALSE;

EFI_STATUS
EFIAPI
KeyNotify (IN EFI_KEY_DATA *KeyData)
{
  // Toggle Boot Manager Flag
  mEnterBootManager = TRUE;

  return EFI_SUCCESS;
}

//
// rm x2202 v102: fall back to the first SimpleTextInputEx device.
//
// Upstream assumes the input device is the Silicium keypad: KeypadDeviceDxe
// installs gKeypadDeviceProtocolGuid on a VENDOR device path built from
// EFI_KEYPAD_DEVICE_GUID, KeypadDxe consumes it and publishes STI, and
// PlatformBootManagerBeforeConsole writes that same path into the ConIn
// variable. Both halves of the assumption fail on this device:
//
//   - KeypadDeviceDxe/KeypadDxe are not in this platform's DXE.inc at all, and
//     their KeypadDeviceLib is Samsung-specific (SamsungPkg GPIO banks), so
//     they cannot simply be copied in;
//   - the native OPPO ButtonsDxe DOES publish SimpleTextIn and SimpleTextInEx
//     (its .efi contains both GUIDs), but on a real hardware device path, and
//     it never publishes gKeypadDeviceProtocolGuid.
//
// So the vendored path lookup can only ever return EFI_NOT_FOUND here, which is
// the "SetupKeypad: Failed to Locate STI Device Path" line at the top of every
// boot, and the ConIn variable pointing at that non-existent path is what BDS
// later reports as "[Bds] Connect ConIn failed - Not Found!!!".
//
// The fix keeps the upstream behaviour when the keypad really is present
// (path lookup succeeds, volume-up registers exactly as before) and otherwise
// takes whatever STI device the platform actually produced. That is strictly
// more permissive, and it is the only option that works without porting a
// keypad library this device has no GPIO description for.
//
EFI_STATUS
SetupKeypad (IN EFI_DEVICE_PATH_PROTOCOL *DevicePath)
{
  EFI_STATUS  Status;
  EFI_HANDLE  StiHandle;
  EFI_HANDLE *KeypadBuffer;
  UINTN       KeypadCount;

  // Locate Keypad Controller Protocols
  Status = gBS->LocateHandleBuffer (ByProtocol, &gKeypadDeviceProtocolGuid, NULL, &KeypadCount, &KeypadBuffer);
  if (!EFI_ERROR (Status)) {
    // Start all Keypad Controllers
    for (UINTN i = 0; i < KeypadCount; i++) {
      gBS->ConnectController (KeypadBuffer[i], NULL, NULL, TRUE);
    }

    // Free Buffer
    FreePool (KeypadBuffer);
  }

  // Locate STI Protocol Handle
  Status = gBS->LocateDevicePath (&gEfiSimpleTextInputExProtocolGuid, &DevicePath, &StiHandle);
  if (EFI_ERROR (Status)) {
    //
    // v109: no keypad device path on this platform -- pick a real STI device.
    //
    // v102 took StiBuffer[0], which was wrong in a way that took a round of
    // photos to see: SimpleTextInOutSerial publishes SimpleTextIn AND
    // SimpleTextInEx as well as TextOut, so it is a perfectly valid STI device
    // that never produces a keystroke. It happened to register first, so the
    // "of 1" in the log was that pseudo-device. Registering it satisfied every
    // check while making the keyboard useless.
    //
    // Two fixes here, because either alone is not enough:
    //
    //   1. Prefer a handle whose device path is a hardware node. The serial
    //      device's own path is a vendor/serial node; a real keyboard sits on
    //      HARDWARE_DEVICE_PATH or ACPI_DEVICE_PATH.
    //   2. Report every candidate with its path, so the next boot says which
    //      device was chosen and why instead of leaving it to inference.
    //
    // The APRIORI change is what actually makes the keyboard exist by now:
    // ButtonsDxe used to be dispatched 18 entries AFTER BdsDxe, so at this
    // point there was literally nothing but the pseudo-device to find.
    //
    EFI_HANDLE                *StiBuffer;
    UINTN                      StiCount;
    EFI_HANDLE                 Chosen;

    StiBuffer = NULL;
    StiCount  = 0;
    Chosen = NULL;

    Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleTextInputExProtocolGuid, NULL, &StiCount, &StiBuffer);
    if (EFI_ERROR (Status) || (StiCount == 0)) {
      DEBUG ((EFI_D_ERROR, "%a: Failed to Locate STI Device Path! Status = %r\n", __FUNCTION__, Status));
      if (StiBuffer != NULL) {
        FreePool (StiBuffer);
      }

      return EFI_NOT_FOUND;
    }

    for (UINTN i = 0; i < StiCount; i++) {
      EFI_DEVICE_PATH_PROTOCOL  *Path;
      CHAR16                    *Text;
      CHAR8                      Ascii[192];
      BOOLEAN                    IsHardware;

      Path = DevicePathFromHandle (StiBuffer[i]);
      IsHardware = FALSE;

      if (Path != NULL) {
        EFI_DEVICE_PATH_PROTOCOL  *Node;

        for (Node = Path; !IsDevicePathEnd (Node); Node = NextDevicePathNode (Node)) {
          if ((DevicePathType (Node) == HARDWARE_DEVICE_PATH) ||
              (DevicePathType (Node) == ACPI_DEVICE_PATH) ||
              (DevicePathType (Node) == MESSAGING_DEVICE_PATH))
          {
            IsHardware = TRUE;
            break;
          }
        }
      }

      Text = (Path != NULL) ? ConvertDevicePathToText (Path, FALSE, FALSE) : NULL;
      if (Text != NULL) {
        UnicodeStrToAsciiStrS (Text, Ascii, sizeof (Ascii));
        FreePool (Text);
      } else {
        Ascii[0] = '\0';
      }

      DEBUG ((
        EFI_D_ERROR,
        "%a: STI[%d] %p hw=%d %a\n",
        __FUNCTION__,
        (UINT32)i,
        StiBuffer[i],
        IsHardware ? 1 : 0,
        Ascii
        ));

      //
      // First hardware-backed device wins; fall back to anything so the code
      // still reports a usable handle if the platform ever ships only a
      // serial console.
      //
      if (IsHardware && (Chosen == NULL)) {
        Chosen = StiBuffer[i];
      }
    }

    if (Chosen == NULL) {
      DEBUG ((EFI_D_ERROR, "%a: no hardware STI device, falling back to [0]\n", __FUNCTION__));
      Chosen = StiBuffer[0];
    } else {
      DEBUG ((EFI_D_ERROR, "%a: picked hardware STI device %p\n", __FUNCTION__, Chosen));
    }

    StiHandle = Chosen;
    FreePool (StiBuffer);
  }

  // Get STI Protocol from Handle
  Status = gBS->HandleProtocol (StiHandle, &gEfiSimpleTextInputExProtocolGuid, (VOID *)&mSimpleInExProtocol);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "%a: Failed to get STI Protocol from Handle! Status = %r\n", __FUNCTION__, Status));
    return Status;
  }

  //
  // v120: say WHICH handle was taken, and whether it is the keypad.
  //
  // v119 proved ButtonsDxe really runs: forced LoadImage+StartImage printed
  // its own "ButtonsInit: VOL_DOWN(release) / CONFIG0/1(release)(release)"
  // lines, so ButtonsInit() succeeded and the volume key was read. It also
  // proved the module's EfiEntry returns EFI_NOT_FOUND at the very end, which
  // is why DxeCore reports "start failed: Not Found".
  //
  // ButtonsDxe installs three protocols on one handle
  // (InstallMultipleProtocolInterfaces at file offset 0x1f7c):
  //     SimpleTextIn       (GUID 0xC068)
  //     SimpleTextInEx     (GUID 0xC078)
  //     DevicePath         (GUID 0xC0A8) -> VenHw(D7F58A0E-BED2-4B5A-BB43-8AB23DD0E2B0)
  //
  // and that last GUID is EFI_KEYPAD_DEVICE_GUID -- the same one baked into
  // KeypadDevicePath in Configuration/BootDevices.h. So the path this function
  // is asked to look up DOES exist when the driver has run, and the question
  // is only whether the lookup happens before or after it appears.
  //
  {
    EFI_DEVICE_PATH_PROTOCOL  *Path;
    CHAR16                    *Text;
    CHAR8                      Ascii[192];

    Path = DevicePathFromHandle (StiHandle);
    Text = (Path != NULL) ? ConvertDevicePathToText (Path, FALSE, FALSE) : NULL;
    if (Text != NULL) {
      UnicodeStrToAsciiStrS (Text, Ascii, sizeof (Ascii));
      FreePool (Text);
    } else {
      Ascii[0] = '\0';
    }

    DEBUG ((
      EFI_D_ERROR,
      "%a: chose STI handle %p path=%a\n",
      __FUNCTION__,
      StiHandle,
      Ascii
      ));
  }

  // Reset STI Device
  Status = mSimpleInExProtocol->Reset (mSimpleInExProtocol, TRUE);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "%a: Failed to Reset STI Device! Status = %r\n", __FUNCTION__, Status));
  }

  return EFI_SUCCESS;
}

EFI_STATUS
RegisterKeyNotify ()
{
  EFI_STATUS   Status;
  EFI_KEY_DATA KeyData;

  // Set Key Data
  KeyData.KeyState.KeyToggleState = 0;
  KeyData.KeyState.KeyShiftState  = 0;
  KeyData.Key.UnicodeChar         = CHAR_NULL;
  KeyData.Key.ScanCode            = SCAN_UP;

  // Register Volume Up Key Notify
  Status = mSimpleInExProtocol->RegisterKeyNotify (mSimpleInExProtocol, &KeyData, &KeyNotify, &mNotifyHandle);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "%a: Failed to Register Volume Up Key Notify! Status = %r\n", __FUNCTION__, Status));
    return Status;
  }

  return EFI_SUCCESS;
}

EFI_STATUS
RegisterKeyCallback (IN EFI_DEVICE_PATH_PROTOCOL *DevicePath)
{
  EFI_STATUS Status;

  // Setup Keypad
  Status = SetupKeypad (DevicePath);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  // Register Key Notify
  Status = RegisterKeyNotify ();
  if (EFI_ERROR (Status)) {
    return Status;
  }

  return EFI_SUCCESS;
}

VOID
UnregisterKeyCallback ()
{
  EFI_STATUS Status;

  // Verify STI Protocol Presense & Key Notify
  if (mSimpleInExProtocol == NULL || mNotifyHandle == NULL) {
    return;
  }

  // Unregister Volume Up Key Notify
  Status = mSimpleInExProtocol->UnregisterKeyNotify (mSimpleInExProtocol, mNotifyHandle);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "%a: Failed to Unregister Volume Up Key Notify! Status = %r\n", __FUNCTION__, Status));
  }
}

BOOLEAN
EnterBootManager ()
{
  // Pass Boot Manager Flag
  return mEnterBootManager;
}
