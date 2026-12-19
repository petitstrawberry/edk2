/** @file
  Handoff through the coreboot table.

  The payload wrapper records the table that coreboot, or Depthcharge running
  this image as alternate firmware, passed in x0 under the "coreboot"
  compatible node of the handoff device tree.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <PiDxe.h>
#include <Coreboot.h>
#include <Protocol/FdtClient.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/IoLib.h>
#include <Library/MapMmioLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include "HandoffInternal.h"

// The table is a few KiB. Refuse anything that cannot be one.
#define MAX_TABLE_BYTES  SIZE_1MB

// SC7180 MDP SSPP0 source address. Depthcharge allocates its own buffer when
// coreboot reports none, and keeps it scanning out for alternate firmware.
#define SC7180_SSPP_SRC0  0x0AE05014U

// Records that Coreboot.h does not have. Older coreboot has one for each ID.
#define CB_TAG_BOARD_ID      0x0025
#define CB_TAG_SKU_ID        0x002d
#define CB_TAG_BOARD_CONFIG  0x0040

struct cb_strapping_id {
  UINT32    tag;
  UINT32    size;
  UINT32    id_code;
};

struct cb_board_config {
  UINT32    tag;
  UINT32    size;
  UINT32    fw_config[2];
  UINT32    board_id;
  UINT32    ram_code;
  UINT32    sku_id;
};

STATIC struct cb_header  *mHeader;

/**
  Find the first record with the given tag.
**/
STATIC
VOID *
FindRecord (
  IN struct cb_header  *Header,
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

/**
  Make part of the table readable. CBMEM may or may not be system memory to
  DXE; system memory is already mapped.
**/
STATIC
EFI_STATUS
MapTableRange (
  IN EFI_PHYSICAL_ADDRESS  Base,
  IN UINT64                Size
  )
{
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR  First;
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR  Last;
  EFI_STATUS                       Status;

  if ((Size == 0) || (Base > MAX_UINT64 - Size)) {
    return EFI_INVALID_PARAMETER;
  }

  Status = gDS->GetMemorySpaceDescriptor (Base, &First);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = gDS->GetMemorySpaceDescriptor (Base + Size - 1, &Last);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if ((First.GcdMemoryType == EfiGcdMemoryTypeSystemMemory) &&
      (Last.GcdMemoryType == EfiGcdMemoryTypeSystemMemory))
  {
    return EFI_SUCCESS;
  }

  return MapMmioMemory (Base, Size, EFI_MEMORY_WB | EFI_MEMORY_XP);
}

/**
  Checksum as coreboot computes it: 16-bit ones' complement with carry.
**/
STATIC
UINT16
CbCheckSum16 (
  IN CONST UINT8  *Buffer,
  IN UINTN        Length
  )
{
  UINT32  Sum = 0;

  for (UINTN Index = 0; Index < Length; Index++) {
    Sum += (Index % 2 == 0) ? Buffer[Index] : ((UINT32)Buffer[Index] << 8);
    Sum  = (Sum & 0xFFFF) + (Sum >> 16);
  }

  return (UINT16) ~Sum;
}

/**
  Map and validate the table at Base.

  @return The table, or NULL if Base does not hold a valid one.
**/
STATIC
struct cb_header *
MapTable (
  IN EFI_PHYSICAL_ADDRESS  Base
  )
{
  struct cb_header  *Header;

  if ((Base == 0) || (Base & 3)) {
    return NULL;
  }

  if (EFI_ERROR (MapTableRange (Base, sizeof (*Header)))) {
    return NULL;
  }

  Header = (struct cb_header *)(UINTN)Base;

  if ((Header->signature != CB_HEADER_SIGNATURE) ||
      (Header->header_bytes < sizeof (*Header)) ||
      (Header->header_bytes > MAX_TABLE_BYTES) ||
      (Header->table_bytes == 0) ||
      (Header->table_bytes > MAX_TABLE_BYTES) ||
      EFI_ERROR (MapTableRange (Base, Header->header_bytes + Header->table_bytes)) ||
      (CbCheckSum16 ((UINT8 *)Header, Header->header_bytes) != 0) ||
      (CbCheckSum16 ((UINT8 *)Header + Header->header_bytes, Header->table_bytes) != Header->table_checksum))
  {
    return NULL;
  }

  return Header;
}

STATIC
BOOLEAN
Probe (
  VOID
  )
{
  FDT_CLIENT_PROTOCOL  *Fdt;
  CONST UINT64         *Reg;
  UINTN                AddressCells;
  UINTN                SizeCells;
  UINT32               RegSize;
  struct cb_header     *Header;
  struct cb_forward    *Forward;

  if (EFI_ERROR (gBS->LocateProtocol (&gFdtClientProtocolGuid, NULL, (VOID **)&Fdt))) {
    return FALSE;
  }

  if (EFI_ERROR (Fdt->FindCompatibleNodeReg (Fdt, "coreboot", (CONST VOID **)&Reg,
      &AddressCells, &SizeCells, &RegSize)) ||
      (RegSize < 2 * sizeof (UINT64)))
  {
    return FALSE;
  }

  Header = MapTable (SwapBytes64 (ReadUnaligned64 (Reg)));
  if (Header == NULL) {
    return FALSE;
  }

  Forward = FindRecord (Header, CB_TAG_FORWARD);
  if (Forward != NULL) {
    Header = MapTable (ReadUnaligned64 (&Forward->forward));
  }

  mHeader = Header;

  return mHeader != NULL;
}

STATIC
UINT32
ColorMask (
  IN UINT8  Position,
  IN UINT8  Size
  )
{
  return (Size == 0) || (Size + Position > 32) ? 0 : (UINT32)(LShiftU64 (1, Size) - 1) << Position;
}

STATIC
EFI_STATUS
GetScanout (
  OUT TROGDOR_SCANOUT  *Scanout
  )
{
  struct cb_framebuffer  *Fb;
  EFI_PHYSICAL_ADDRESS   Base;
  EFI_STATUS             Status;

  Fb = FindRecord (mHeader, CB_TAG_FRAMEBUFFER);
  if (Fb == NULL) {
    return EFI_NOT_FOUND;
  }

  if ((Fb->bits_per_pixel != 32) ||
      (Fb->x_resolution == 0) || (Fb->y_resolution == 0) ||
      (Fb->bytes_per_line % 4 != 0) || (Fb->bytes_per_line / 4 < Fb->x_resolution))
  {
    return EFI_UNSUPPORTED;
  }

  Base = ReadUnaligned64 (&Fb->physical_address);
  if (Base == 0) {
    DEBUG ((DEBUG_INFO, "coreboot table: framebuffer base is 0, reading SSPP0 source address\n"));
    Status = MapMmioMemory (SC7180_SSPP_SRC0, sizeof (UINT32), EFI_MEMORY_UC | EFI_MEMORY_XP);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    Base = MmioRead32 (SC7180_SSPP_SRC0);
    if (Base == 0) {
      return EFI_NOT_FOUND;
    }
  }

  ZeroMem (Scanout, sizeof (*Scanout));
  Scanout->Base = Base;
  Scanout->Size = (UINTN)Fb->bytes_per_line * Fb->y_resolution;
  Scanout->Info.HorizontalResolution = Fb->x_resolution;
  Scanout->Info.VerticalResolution = Fb->y_resolution;
  Scanout->Info.PixelsPerScanLine = Fb->bytes_per_line / 4;

  if ((Fb->red_mask_pos == 16) && (Fb->green_mask_pos == 8) && (Fb->blue_mask_pos == 0)) {
    Scanout->Info.PixelFormat = PixelBlueGreenRedReserved8BitPerColor;
  } else if ((Fb->red_mask_pos == 0) && (Fb->green_mask_pos == 8) && (Fb->blue_mask_pos == 16)) {
    Scanout->Info.PixelFormat = PixelRedGreenBlueReserved8BitPerColor;
  } else {
    Scanout->Info.PixelFormat = PixelBitMask;
    Scanout->Info.PixelInformation.RedMask   = ColorMask (Fb->red_mask_pos, Fb->red_mask_size);
    Scanout->Info.PixelInformation.GreenMask = ColorMask (Fb->green_mask_pos, Fb->green_mask_size);
    Scanout->Info.PixelInformation.BlueMask  = ColorMask (Fb->blue_mask_pos, Fb->blue_mask_size);
    Scanout->Info.PixelInformation.ReservedMask = ColorMask (Fb->reserved_mask_pos, Fb->reserved_mask_size);
  }

  return EFI_SUCCESS;
}

/**
  @return The string at Index, or NULL if it does not end inside the record.
**/
STATIC
CONST CHAR8 *
MainboardString (
  IN CONST struct cb_mainboard  *Board,
  IN UINTN                      Index
  )
{
  UINTN  Limit;

  Limit = Board->size - OFFSET_OF (struct cb_mainboard, strings);
  if (Index >= Limit) {
    return NULL;
  }

  if (AsciiStrnLenS ((CONST CHAR8 *)&Board->strings[Index], Limit - Index) == Limit - Index) {
    return NULL;
  }

  return (CONST CHAR8 *)&Board->strings[Index];
}

/**
  @return The ID in a record of older coreboot, or MAX_UINT32 if unknown.
**/
STATIC
UINT32
StrappingId (
  IN UINT32  Tag
  )
{
  struct cb_strapping_id  *Id;

  Id = FindRecord (mHeader, Tag);
  return ((Id != NULL) && (Id->size >= sizeof (*Id))) ? Id->id_code : MAX_UINT32;
}

STATIC
EFI_STATUS
GetMainboard (
  OUT TROGDOR_MAINBOARD  *Mainboard
  )
{
  struct cb_mainboard     *Board;
  struct cb_board_config  *Config;

  Board = FindRecord (mHeader, CB_TAG_MAINBOARD);
  if ((Board == NULL) || (Board->size <= OFFSET_OF (struct cb_mainboard, strings))) {
    return EFI_NOT_FOUND;
  }

  Mainboard->Vendor     = MainboardString (Board, Board->vendor_idx);
  Mainboard->PartNumber = MainboardString (Board, Board->part_number_idx);
  if ((Mainboard->Vendor == NULL) || (Mainboard->PartNumber == NULL)) {
    return EFI_NOT_FOUND;
  }

  Config = FindRecord (mHeader, CB_TAG_BOARD_CONFIG);
  if ((Config != NULL) && (Config->size >= sizeof (*Config))) {
    Mainboard->Revision = Config->board_id;
    Mainboard->Sku      = Config->sku_id;
  } else {
    Mainboard->Revision = StrappingId (CB_TAG_BOARD_ID);
    Mainboard->Sku      = StrappingId (CB_TAG_SKU_ID);
  }

  return EFI_SUCCESS;
}

STATIC
UINT64
GetDramSize (
  VOID
  )
{
  struct cb_memory        *Memory;
  struct cb_memory_range  *Range;
  UINTN                   Count;
  UINT64                  Start;
  UINT64                  End;
  UINT64                  Low  = MAX_UINT64;
  UINT64                  High = 0;

  Memory = FindRecord (mHeader, CB_TAG_MEMORY);
  if (Memory == NULL) {
    return 0;
  }

  Count = (Memory->size - sizeof (*Memory)) / sizeof (*Range);
  for (UINTN Index = 0; Index < Count; ++Index) {
    Range = &Memory->map[Index];
    Start = LShiftU64 (Range->start.hi, 32) | Range->start.lo;
    End   = Start + (LShiftU64 (Range->size.hi, 32) | Range->size.lo);
    DEBUG ((DEBUG_INFO, "cb mem %lx-%lx type %u\n", Start, End, Range->type));

    if ((Range->type != CB_MEM_RAM) && (Range->type != CB_MEM_TABLE) && (Range->type != CB_MEM_RESERVED)) {
      continue;
    }

    Low  = MIN (Low, Start);
    High = MAX (High, End);
  }

  if (High <= Low) {
    return 0;
  }

  return ALIGN_VALUE (High - Low, SIZE_256MB);
}

STATIC
EFI_STATUS
GetRamRange (
  IN  UINTN                 Index,
  OUT EFI_PHYSICAL_ADDRESS  *Base,
  OUT UINT64                *Size
  )
{
  struct cb_memory        *Memory;
  struct cb_memory_range  *Range;
  UINTN                   Count;

  Memory = FindRecord (mHeader, CB_TAG_MEMORY);
  if (Memory == NULL) {
    return EFI_NOT_FOUND;
  }

  Count = (Memory->size - sizeof (*Memory)) / sizeof (*Range);
  for (UINTN Entry = 0; Entry < Count; Entry++) {
    Range = &Memory->map[Entry];
    if ((Range->type == CB_MEM_RAM) && (Index-- == 0)) {
      *Base = LShiftU64 (Range->start.hi, 32) | Range->start.lo;
      *Size = LShiftU64 (Range->size.hi, 32) | Range->size.lo;
      return EFI_SUCCESS;
    }
  }

  return EFI_NOT_FOUND;
}

CONST TROGDOR_HANDOFF  gCorebootTableHandoff = {
  "coreboot table", Probe, GetScanout, GetMainboard, GetDramSize, GetRamRange
};
