/** @file
  Handoff through the coreboot table.

  The payload wrapper records the table that coreboot, or Depthcharge running
  this image as alternate firmware, passed in x0 under the "coreboot"
  compatible node of the handoff device tree.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Coreboot.h>
#include <Library/MapMmioLib.h>
#include "HandoffInternal.h"

// The table is a few KiB. Refuse anything that cannot be one.
#define MAX_TABLE_BYTES  SIZE_1MB

// SC7180 MDP SSPP0 source address. Depthcharge allocates its own buffer when
// coreboot reports none, and keeps it scanning out for alternate firmware.
#define SC7180_SSPP_SRC0  0x0AE05014U

STATIC struct cb_header  *mHeader;

/**
  Find the first record with the given tag. Only valid after Probe().
**/
STATIC
VOID *
FindRecord (
  IN struct cb_header *Header,
  IN UINT32            Tag
  )
{
  UINT8             *Ptr = (UINT8 *)Header + Header->header_bytes;
  UINT8             *End = Ptr + Header->table_bytes;
  struct cb_record  *Record;

  for (UINT32 Index = 0; Index < Header->table_entries; ++Index) {
    if ((UINTN)(End - Ptr) < sizeof (*Record)) {
      break;
    }

    Record = (struct cb_record *)Ptr;
    if ((Record->size < sizeof (*Record)) || (Record->size > (UINTN)(End - Ptr))) {
      break;
    }

    if (Record->tag == Tag) {
      return Record;
    }

    Ptr += Record->size;
  }

  return NULL;
}

STATIC
BOOLEAN
Probe (
  VOID
  )
{
  // TODO
  return mHeader != NULL;
}

STATIC
EFI_STATUS
GetScanout (
  OUT TROGDOR_SCANOUT  *Scanout
  )
{
  struct cb_framebuffer  *Fb;

  Fb = FindRecord (CB_TAG_FRAMEBUFFER);
  if (Fb == NULL) {
    return EFI_NOT_FOUND;
  }

  // TODO
  return EFI_UNSUPPORTED;
}

STATIC
EFI_STATUS
GetMainboard (
  OUT TROGDOR_MAINBOARD  *Mainboard
  )
{
  //
  // TODO: CB_TAG_MAINBOARD. Both indices must point at a NUL-terminated
  // string inside the record.
  //
  return EFI_NOT_FOUND;
}

STATIC
UINT64
GetDramSize (
  VOID
  )
{
  // TODO
  return 0;
}

CONST TROGDOR_HANDOFF  gCorebootTableHandoff = {
  "coreboot table", Probe, GetScanout, GetMainboard, GetDramSize
};
