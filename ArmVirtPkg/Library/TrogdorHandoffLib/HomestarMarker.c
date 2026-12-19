/** @file
  Handoff of Homestar Full ROMs, whose wrapper passes no coreboot table.

  A fixed 1920x1080 BGRX buffer is followed by the marker "HFS1" and the DRAM
  size in MiB. Only Homestar writes the marker, so it also names the board.

  Once the wrapper passes the coreboot table, drop this file and its entry in
  mHandoffs.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/IoLib.h>
#include <Library/MapMmioLib.h>
#include "HandoffInternal.h"

#define FB_BASE    0xB8000000U
#define FB_WINDOW  SIZE_8MB
#define WIDTH      1920
#define HEIGHT     1080
#define MARKER     (FB_BASE + 0x7ff000)
#define DRAM_MIB   (MARKER + 4)
STATIC_ASSERT (WIDTH * HEIGHT * 4 <= MARKER - FB_BASE, "Panel must not overlap handoff marker");

STATIC
BOOLEAN
Probe (
  VOID
  )
{
  if (MapMmioMemory (FB_BASE, FB_WINDOW, EFI_MEMORY_WC | EFI_MEMORY_XP) != EFI_SUCCESS) {
    return FALSE;
  }

  if (MmioRead32 (MARKER) != SIGNATURE_32 ('H', 'F', 'S', '1')) {
    return FALSE;
  }

  return TRUE;
}

STATIC
EFI_STATUS
GetScanout (
  OUT TROGDOR_SCANOUT  *Scanout
  )
{
  ZeroMem (Scanout, sizeof (*Scanout));
  Scanout->Base = FB_BASE;
  Scanout->Size = WIDTH * HEIGHT * 4;
  Scanout->Info.HorizontalResolution = WIDTH;
  Scanout->Info.VerticalResolution = HEIGHT;
  Scanout->Info.PixelsPerScanLine = WIDTH;
  Scanout->Info.PixelFormat = PixelBlueGreenRedReserved8BitPerColor;

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
GetMainboard (
  OUT TROGDOR_MAINBOARD  *Mainboard
  )
{
  Mainboard->Vendor     = "Google";
  Mainboard->PartNumber = "Homestar";
  Mainboard->Revision   = MAX_UINT32;
  Mainboard->Sku        = MAX_UINT32;
  return EFI_SUCCESS;
}

STATIC
UINT64
GetDramSize (
  VOID
  )
{
  return MultU64x32 (SIZE_1MB, MmioRead32 (DRAM_MIB));
}

/**
  The marker only has the size.
**/
STATIC
EFI_STATUS
GetRamRange (
  IN  UINTN                 Index,
  OUT EFI_PHYSICAL_ADDRESS  *Base,
  OUT UINT64                *Size
  )
{
  return EFI_NOT_FOUND;
}

CONST TROGDOR_HANDOFF  gHomestarMarkerHandoff = {
  "Homestar marker", Probe, GetScanout, GetMainboard, GetDramSize, GetRamRange
};
