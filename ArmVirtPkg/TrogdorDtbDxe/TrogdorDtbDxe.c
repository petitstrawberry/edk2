/** @file
  Give the operating system the device tree of the Trogdor board it runs on.

  Nobody hands us one: Depthcharge takes it from a ChromeOS kernel image, and
  the tree in the wrapper only describes what this firmware itself needs. So
  pick one of the trees that were built into this firmware. Boot loaders can
  replace it with their own.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Guid/Fdt.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DxeServicesLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/FdtLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/TrogdorHandoffLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>

#define NAME_SIZE  64

// The file in Trogdor.fdf with the built-in trees, one after the other. Each
// starts at a multiple of 8 bytes.
STATIC CONST EFI_GUID  mTreesGuid = {
  0x1d7b4bd1, 0x6c0e, 0x4b62, { 0x9a, 0x3f, 0x52, 0x0e, 0x8c, 0x71, 0xd4, 0x26 }
};

STATIC CHAR8  mNames[4][NAME_SIZE];
STATIC UINTN  mNameCount;

/**
  Keep memory away from everybody but the operating system's drivers.

  Parts that are not system memory are left alone, they are not given out.
**/
STATIC
VOID
ReserveMemory (
  IN EFI_PHYSICAL_ADDRESS  Base,
  IN UINT64                Size,
  IN BOOLEAN               NoMap
  )
{
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR  Descriptor;
  EFI_PHYSICAL_ADDRESS             End;
  EFI_PHYSICAL_ADDRESS             Next;
  EFI_STATUS                       Status;

  if ((Size == 0) || (Base > MAX_UINT64 - Size - EFI_PAGE_MASK)) {
    return;
  }

  End  = ALIGN_VALUE (Base + Size, EFI_PAGE_SIZE);
  Base = Base & ~(UINT64)EFI_PAGE_MASK;
  for ( ; Base < End; Base = Next) {
    Status = gDS->GetMemorySpaceDescriptor (Base, &Descriptor);
    if (EFI_ERROR (Status)) {
      return;
    }

    Next = MIN (End, Descriptor.BaseAddress + Descriptor.Length);
    if (Descriptor.GcdMemoryType != EfiGcdMemoryTypeSystemMemory) {
      continue;
    }

    Status = gBS->AllocatePages (
                    AllocateAddress,
                    NoMap ? EfiReservedMemoryType : EfiBootServicesData,
                    EFI_SIZE_TO_PAGES (Next - Base),
                    &Base
                    );
    DEBUG ((
      EFI_ERROR (Status) ? DEBUG_ERROR : DEBUG_INFO,
      "Trogdor DTB: reserve %lx-%lx: %r\n",
      Base,
      Next,
      Status
      ));
  }
}

STATIC
UINT64
ReadCells (
  IN CONST UINT32  *Cells,
  IN INT32         Count
  )
{
  UINT64  Value = 0;

  while (Count-- > 0) {
    Value = LShiftU64 (Value, 32) | Fdt32ToCpu (*Cells++);
  }

  return Value;
}

/**
  Take the memory that the tree sets aside out of the UEFI memory map.

  A boot loader need not look at the tree before it hands the rest out.
**/
STATIC
VOID
ReserveTreeMemory (
  IN CONST VOID  *Dtb
  )
{
  CONST FDT_PROPERTY  *Property;
  CONST UINT32        *Cells;
  UINT64              Base;
  UINT64              Size;
  INT32               Parent;
  INT32               Node;
  INT32               AddressCells;
  INT32               SizeCells;
  INT32               Length;
  BOOLEAN             NoMap;

  for (INT32 Index = 0; Index < FdtGetNumberOfReserveMapEntries (Dtb); Index++) {
    if (FdtGetReserveMapEntry (Dtb, Index, &Base, &Size) == 0) {
      ReserveMemory (Base, Size, FALSE);
    }
  }

  Parent = FdtPathOffset (Dtb, "/reserved-memory");
  if (Parent < 0) {
    return;
  }

  AddressCells = FdtAddressCells (Dtb, Parent);
  SizeCells    = FdtSizeCells (Dtb, Parent);
  if ((AddressCells < 1) || (AddressCells > 2) || (SizeCells < 1) || (SizeCells > 2)) {
    return;
  }

  // Nodes without reg leave the place to the operating system.
  for (Node = FdtFirstSubnode (Dtb, Parent); Node >= 0; Node = FdtNextSubnode (Dtb, Node)) {
    Property = FdtGetProperty (Dtb, Node, "status", &Length);
    if ((Property != NULL) && (AsciiStrnCmp (Property->Data, "ok", 2) != 0)) {
      continue;
    }

    NoMap    = FdtGetProperty (Dtb, Node, "no-map", NULL) != NULL;
    Property = FdtGetProperty (Dtb, Node, "reg", &Length);
    if (Property == NULL) {
      continue;
    }

    Cells   = (CONST UINT32 *)Property->Data;
    Length /= sizeof (UINT32);
    for ( ; Length >= AddressCells + SizeCells; Length -= AddressCells + SizeCells) {
      Base   = ReadCells (Cells, AddressCells);
      Size   = ReadCells (Cells + AddressCells, SizeCells);
      Cells += AddressCells + SizeCells;
      ReserveMemory (Base, Size, NoMap);
    }
  }
}

/**
  Whether the root node of a tree has the given compatible string.
**/
STATIC
BOOLEAN
IsCompatible (
  IN CONST VOID   *Dtb,
  IN CONST CHAR8  *Name
  )
{
  CONST FDT_PROPERTY  *Property;
  CONST CHAR8         *String;
  UINTN               Size;
  INT32               Length;

  Property = FdtGetProperty (Dtb, 0, "compatible", &Length);
  if (Property == NULL) {
    return FALSE;
  }

  for (String = Property->Data; Length > 0; String += Size, Length -= (INT32)Size) {
    Size = AsciiStrnLenS (String, Length) + 1;
    if ((Size <= (UINTN)Length) && (AsciiStrCmp (String, Name) == 0)) {
      return TRUE;
    }
  }

  return FALSE;
}

/**
  Copy the device tree of this board out of the ones in this firmware.

  @return The tree in memory that outlives the boot services, or NULL.
**/
STATIC
VOID *
FindDtb (
  VOID
  )
{
  EFI_PHYSICAL_ADDRESS  Address;
  VOID                  *Trees;
  VOID                  *Dtb = NULL;
  UINT8                 *Tree;
  UINTN                 Left;
  UINTN                 Bytes;
  UINTN                 Size;

  if (EFI_ERROR (GetSectionFromAnyFv (&mTreesGuid, EFI_SECTION_RAW, 0, &Trees, &Size))) {
    return NULL;
  }

  // A better name wins over the order of the trees.
  for (UINTN Index = 0; (Index < mNameCount) && (Dtb == NULL); Index++) {
    Tree = Trees;
    for (Left = Size; (Left >= sizeof (FDT_HEADER)) && (FdtCheckHeader (Tree) == 0); Left -= Bytes, Tree += Bytes) {
      Bytes = ALIGN_VALUE ((UINTN)FdtTotalSize (Tree), 8);
      if (Bytes > Left) {
        break;
      }

      if (!IsCompatible (Tree, mNames[Index])) {
        continue;
      }

      if (!EFI_ERROR (gBS->AllocatePages (AllocateAnyPages, EfiACPIReclaimMemory, EFI_SIZE_TO_PAGES (Bytes), &Address))) {
        Dtb = (VOID *)(UINTN)Address;
        CopyMem (Dtb, Tree, Bytes);
        DEBUG ((DEBUG_INFO, "Trogdor DTB: found %a\n", mNames[Index]));
      }

      break;
    }
  }

  FreePool (Trees);
  return Dtb;
}

/**
  Something is about to be booted: the memory of the board has been added and
  the consoles are there.
**/
STATIC
VOID
EFIAPI
OnReadyToBoot (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  VOID        *Dtb;
  EFI_STATUS  Status;

  gBS->CloseEvent (Event);

  Dtb = FindDtb ();
  if (Dtb == NULL) {
    Print (L"This firmware has no device tree for %a\r\n", mNames[0]);
    return;
  }

  Status = gBS->InstallConfigurationTable (&gFdtTableGuid, Dtb);
  DEBUG ((DEBUG_INFO, "Trogdor DTB: install: %r\n", Status));
  if (!EFI_ERROR (Status)) {
    ReserveTreeMemory (Dtb);
  }
}

/**
  List the compatible strings of this board, the most specific one first.

  These are the names and the order that Depthcharge uses to pick a tree.
**/
STATIC
VOID
MakeNames (
  IN CONST CHAR8              *Board,
  IN CONST TROGDOR_MAINBOARD  *Mainboard
  )
{
  BOOLEAN  Revision = Mainboard->Revision != MAX_UINT32;
  BOOLEAN  Sku      = Mainboard->Sku != MAX_UINT32;

  if (Revision && Sku) {
    AsciiSPrint (mNames[mNameCount++], NAME_SIZE, "google,%a-rev%u-sku%u", Board, Mainboard->Revision, Mainboard->Sku);
  }

  if (Revision) {
    AsciiSPrint (mNames[mNameCount++], NAME_SIZE, "google,%a-rev%u", Board, Mainboard->Revision);
  }

  if (Sku) {
    AsciiSPrint (mNames[mNameCount++], NAME_SIZE, "google,%a-sku%u", Board, Mainboard->Sku);
  }

  AsciiSPrint (mNames[mNameCount++], NAME_SIZE, "google,%a", Board);
}

EFI_STATUS
EFIAPI
TrogdorDtbEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  TROGDOR_MAINBOARD  Mainboard;
  CHAR8              Board[32];
  EFI_EVENT          Event;
  EFI_STATUS         Status;

  Status = TrogdorGetMainboard (&Mainboard);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = AsciiStrCpyS (Board, sizeof (Board), Mainboard.PartNumber);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  for (UINTN Index = 0; Board[Index] != '\0'; Index++) {
    if ((Board[Index] >= 'A') && (Board[Index] <= 'Z')) {
      Board[Index] += 'a' - 'A';
    } else if (Board[Index] == '_') {
      Board[Index] = '-';
    }
  }

  MakeNames (Board, &Mainboard);
  DEBUG ((DEBUG_INFO, "Trogdor DTB: board %a\n", mNames[0]));

  return EfiCreateEventReadyToBootEx (TPL_CALLBACK, OnReadyToBoot, NULL, &Event);
}
