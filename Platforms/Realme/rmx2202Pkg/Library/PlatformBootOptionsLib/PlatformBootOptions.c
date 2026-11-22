#include <Library/DebugLib.h>
#include <Library/PlatformBootOptionsLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PcdLib.h>

//
// v169 — "HakiOS (XNU)" boot option: the FV image GUID of
// rmx2202Pkg/Application/XnuLoader/XnuLoader.inf. It reads the XNUP
// container the boot blob carries after the UEFI FD (0xA0382000, the
// "XNU Payload" window in MemoryMapLib) and starts the resident XNU
// loader from it, which then serves fastboot over USB (`xl run`).
//
STATIC CONST EFI_GUID gXnuLoaderFileGuid = {
  0x4C3E8D9A, 0x2B7F, 0x4E61, { 0x9C, 0x45, 0x8A, 0x1D, 0x3F, 0x5B, 0x7E, 0x20 }
};

VOID
GetPlatformBootOptions (
  OUT EFI_PLATFORM_BOOT_OPTION **BootOption,
  OUT UINT8                     *BootOptionCount)
{
  EFI_PLATFORM_BOOT_OPTION *LocalBootOption      = NULL;
  UINT8                     LocalBootOptionCount = 0;

  // Allocate Memory
  LocalBootOption = AllocateZeroPool (2 * sizeof (EFI_PLATFORM_BOOT_OPTION));
  if (LocalBootOption == NULL) {
    DEBUG ((EFI_D_ERROR, "%a: Failed to Allocate Memory for Boot Options!\n", __FUNCTION__));
    goto exit;
  }

  // Add Mass Storage Boot Option (USB maintenance / Windows install media)
  LocalBootOption[0].AppName       = L"Mass Storage";
  LocalBootOption[0].AppGuid       = FixedPcdGetPtr (PcdMassStorageFile);
  LocalBootOption[0].LoadAttribute = LOAD_OPTION_HIDDEN;

  // Add HakiOS (XNU) Boot Option — iOS hand-off
  LocalBootOption[1].AppName       = L"HakiOS (XNU)";
  LocalBootOption[1].AppGuid       = (EFI_GUID *)&gXnuLoaderFileGuid;
  LocalBootOption[1].LoadAttribute = LOAD_OPTION_ACTIVE;

  // Set Boot Option Count
  LocalBootOptionCount = 2;

exit:
  // Pass Data
  *BootOption      = LocalBootOption;
  *BootOptionCount = LocalBootOptionCount;
}
