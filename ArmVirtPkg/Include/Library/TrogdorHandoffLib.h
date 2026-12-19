/** @file
  What the firmware that ran before us tells a Trogdor (SC7180) Chromebook.

  Two handoffs exist: the coreboot table, and the HFS1 marker of Homestar Full
  ROMs. Which one was used is private to the library. When neither is present
  every query fails; callers must not assume a board.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef TROGDOR_HANDOFF_LIB_H_
#define TROGDOR_HANDOFF_LIB_H_

#include <Uefi.h>
#include <Protocol/GraphicsOutput.h>

typedef struct {
  EFI_PHYSICAL_ADDRESS                    Base;
  UINTN                                   Size;
  EFI_GRAPHICS_OUTPUT_MODE_INFORMATION    Info;
} TROGDOR_SCANOUT;

typedef struct {
  CONST CHAR8    *Vendor;        // e.g. "Google"
  CONST CHAR8    *PartNumber;    // e.g. "Coachz", "Homestar"
  UINT32         Revision;       // MAX_UINT32 if unknown
  UINT32         Sku;            // MAX_UINT32 if unknown
} TROGDOR_MAINBOARD;

/**
  Describe the buffer that is being scanned out. The caller maps it with
  MapMmioMemory().

  @retval EFI_SUCCESS      Scanout was filled in.
  @retval EFI_NOT_FOUND    Nothing is being scanned out.
  @retval EFI_UNSUPPORTED  The pixel layout cannot be expressed as a GOP mode.
**/
EFI_STATUS
EFIAPI
TrogdorGetScanout (
  OUT TROGDOR_SCANOUT  *Scanout
  );

/**
  Identify the mainboard.

  @retval EFI_SUCCESS    Mainboard was filled in.
  @retval EFI_NOT_FOUND  The board is unknown.
**/
EFI_STATUS
EFIAPI
TrogdorGetMainboard (
  OUT TROGDOR_MAINBOARD  *Mainboard
  );

/**
  @return The installed DRAM size in bytes, or 0 if unknown.
**/
UINT64
EFIAPI
TrogdorGetDramSize (
  VOID
  );

/**
  List the memory that the previous firmware leaves to us.

  This includes memory that is in use now: the scanout and this firmware.

  @param[in]  Index  Counts up from 0.
  @param[out] Base   Start of the range.
  @param[out] Size   Length of the range in bytes.

  @retval EFI_SUCCESS    Base and Size were filled in.
  @retval EFI_NOT_FOUND  There are no more ranges, or they are unknown.
**/
EFI_STATUS
EFIAPI
TrogdorGetRamRange (
  IN  UINTN                 Index,
  OUT EFI_PHYSICAL_ADDRESS  *Base,
  OUT UINT64                *Size
  );

#endif
