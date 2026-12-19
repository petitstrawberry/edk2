/** @file
  System memory, SMBIOS records and the SC7180 xHCI controller for Trogdor
  Chromebooks.

  The board is whatever TrogdorGetMainboard() says. mBoards only adds marketing
  names; a board that is not listed is reported under its coreboot strings, and
  no board is assumed when the handoff names none.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <IndustryStandard/SmBios.h>
#include <Protocol/Cpu.h>
#include <Protocol/FdtClient.h>
#include <Protocol/Smbios.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/HobLib.h>
#include <Library/IoLib.h>
#include <Library/MapMmioLib.h>
#include <Library/NonDiscoverableDeviceRegistrationLib.h>
#include <Library/PcdLib.h>
#include <Library/TrogdorHandoffLib.h>
#include <Library/UefiBootServicesTableLib.h>

// DWC3 xHCI of the SC7180. coreboot has brought up the PHY in host mode.
#define SC7180_USB_XHCI_BASE  0x0A600000U

// QEMU virt with highmem=off and a qemu-xhci at 00:01.0.
#define QEMU_XHCI_CONFIG_BASE  0x3F008000U
#define QEMU_XHCI_BASE         0x10000000U
#define QEMU_DRAM_MIB          2048

#define XHCI_SIZE  SIZE_64KB

typedef struct {
  CONST CHAR8    *PartNumber;    // coreboot mainboard part number
  CONST CHAR8    *Manufacturer;
  CONST CHAR8    *Product;
  CONST CHAR8    *Soc;
} TROGDOR_BOARD;

STATIC CONST TROGDOR_BOARD  mBoards[] = {
  // TODO: confirm the part number strings against real coreboot tables.
  { "Coachz",   "HP",     "Chromebook x2 11 (Coachz)",    "Qualcomm Snapdragon 7c (SC7180)"       },
  { "Homestar", "Lenovo", "Duet 5 Chromebook (Homestar)", "Qualcomm Snapdragon 7c Gen 2 (SC7180)" },
};

/**
  @return The entry for PartNumber, or NULL. NULL in, NULL out.
**/
STATIC
CONST TROGDOR_BOARD *
FindBoard (
  IN CONST CHAR8  *PartNumber  OPTIONAL
  )
{
  UINTN  Index;

  for (Index = 0; (PartNumber != NULL) && (Index < ARRAY_SIZE (mBoards)); Index++) {
    if (AsciiStrCmp (PartNumber, mBoards[Index].PartNumber) == 0) {
      return &mBoards[Index];
    }
  }

  return NULL;
}

/**
  Add one SMBIOS record. The strings follow the formatted area in order; the
  list ends at the first NULL.
**/
STATIC
VOID
AddRecord (
  IN EFI_SMBIOS_PROTOCOL  *Smbios,
  IN UINT8                Type,
  IN CONST VOID           *Data,
  IN UINT8                Length,
  IN CONST CHAR8          *One    OPTIONAL,
  IN CONST CHAR8          *Two    OPTIONAL,
  IN CONST CHAR8          *Three  OPTIONAL
  )
{
  UINT8                    Buffer[512];
  EFI_SMBIOS_TABLE_HEADER  *Header = (EFI_SMBIOS_TABLE_HEADER *)Buffer;
  EFI_SMBIOS_HANDLE        Handle  = SMBIOS_HANDLE_PI_RESERVED;
  CONST CHAR8              *Strings[] = { One, Two, Three };
  UINTN                    Position = Length;
  UINTN                    Bytes;
  EFI_STATUS               Status;

  ZeroMem (Buffer, sizeof (Buffer));
  CopyMem (Buffer, Data, Length);
  Header->Type   = Type;
  Header->Length = Length;

  for (UINTN Index = 0; Index < ARRAY_SIZE (Strings) && Strings[Index] != NULL; Index++) {
    // Leave room for the second NUL that ends the record.
    Bytes = AsciiStrSize (Strings[Index]);
    if (Position + Bytes >= sizeof (Buffer)) {
      return;
    }

    CopyMem (&Buffer[Position], Strings[Index], Bytes);
    Position += Bytes;
  }

  Status = Smbios->Add (Smbios, NULL, &Handle, Header);
  DEBUG ((DEBUG_INFO, "Trogdor SMBIOS type %u: %r\n", Type, Status));
}

/**
  Publish SMBIOS types 0, 1, 4 and, when the DRAM size is known, 17.
**/
STATIC
VOID
PublishSmbios (
  IN EFI_SMBIOS_PROTOCOL  *Smbios,
  IN BOOLEAN              IsQemu
  )
{
  SMBIOS_TABLE_TYPE0   Bios   = { 0 };
  SMBIOS_TABLE_TYPE1   System = { 0 };
  SMBIOS_TABLE_TYPE4   Cpu    = { 0 };
  SMBIOS_TABLE_TYPE17  Memory = { 0 };
  TROGDOR_MAINBOARD    Mainboard;
  CONST TROGDOR_BOARD  *Board;
  CONST CHAR8          *Manufacturer;
  CONST CHAR8          *Product;
  CONST CHAR8          *Soc;
  CHAR8                Version[96];
  UINT64               DramMiB;

  Manufacturer = "Google";
  Product      = "Trogdor";
  Soc          = "Qualcomm SC7180";
  if (!EFI_ERROR (TrogdorGetMainboard (&Mainboard))) {
    Manufacturer = Mainboard.Vendor;
    Product      = Mainboard.PartNumber;
    Board        = FindBoard (Mainboard.PartNumber);
    if (Board != NULL) {
      Manufacturer = Board->Manufacturer;
      Product      = Board->Product;
      Soc          = Board->Soc;
    }
  }

  UnicodeStrToAsciiStrS ((CHAR16 *)PcdGetPtr (PcdFirmwareVersionString), Version, sizeof (Version));
  Bios.Vendor                               = 1;
  Bios.BiosVersion                          = 2;
  Bios.BiosReleaseDate                      = 3;
  Bios.BiosSize                             = 127; // 8 MiB SPI
  Bios.BIOSCharacteristicsExtensionBytes[1] = BIT3;
  AddRecord (Smbios, 0, &Bios, sizeof (Bios), "EDK II", Version, "11/16/2026");

  System.Manufacturer = 1;
  System.ProductName  = 2;
  AddRecord (Smbios, 1, &System, sizeof (System), Manufacturer, Product, NULL);

  Cpu.Socket                = 1;
  Cpu.ProcessorType         = 3;
  Cpu.ProcessorFamily       = 0xfe;
  Cpu.ProcessorFamily2      = 0x101; // ARMv8
  Cpu.ProcessorManufacturer = 2;
  Cpu.ProcessorVersion      = 3;
  Cpu.Status                = 0x41;
  Cpu.CoreCount             = 8;
  Cpu.EnabledCoreCount      = 8;
  Cpu.ThreadCount           = 8;
  Cpu.L1CacheHandle         = 0xffff;
  Cpu.L2CacheHandle         = 0xffff;
  Cpu.L3CacheHandle         = 0xffff;
  AddRecord (Smbios, 4, &Cpu, sizeof (Cpu), "SoC", "Qualcomm", Soc);

  DramMiB = RShiftU64 (TrogdorGetDramSize (), 20);
  if ((DramMiB == 0) && IsQemu) {
    DramMiB = QEMU_DRAM_MIB;
  }

  if ((DramMiB >= 1024) && (DramMiB < 32767)) {
    Memory.Size                         = (UINT16)DramMiB;
    Memory.DeviceLocator                = 1;
    Memory.MemoryErrorInformationHandle = 0xfffe;
    Memory.FormFactor                   = 0x0b;
    Memory.MemoryType                   = 0x1e;
    AddRecord (Smbios, 17, &Memory, sizeof (Memory), "Onboard", NULL, NULL);
  }
}

/**
  Give a range to DXE, except for what it already knows about.
**/
STATIC
VOID
AddRamRange (
  IN EFI_CPU_ARCH_PROTOCOL  *Cpu,
  IN EFI_PHYSICAL_ADDRESS   Base,
  IN EFI_PHYSICAL_ADDRESS   End
  )
{
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR  Descriptor;
  EFI_PHYSICAL_ADDRESS             Next;
  UINT64                           Capabilities;
  UINT64                           Attributes;
  EFI_STATUS                       Status;

  // As HighMemDxe does: execute protection goes to the page tables only,
  // as a GCD attribute it would also stick to code loaded there.
  Attributes = EFI_MEMORY_WB;
  if ((PcdGet64 (PcdDxeNxMemoryProtectionPolicy) & LShiftU64 (1, EfiConventionalMemory)) != 0) {
    Attributes |= EFI_MEMORY_XP;
  }

  //
  // Use the capabilities of the memory that DXE started with, which this driver
  // is loaded in. The UEFI memory map keeps adjacent memory apart when they
  // differ, and Limine stops at "Memory map corruption" because it merges it.
  //
  Status = gDS->GetMemorySpaceDescriptor ((UINTN)mBoards, &Descriptor);
  if (EFI_ERROR (Status)) {
    return;
  }

  Capabilities = Descriptor.Capabilities;
  for ( ; Base < End; Base = Next) {
    Status = gDS->GetMemorySpaceDescriptor (Base, &Descriptor);
    if (EFI_ERROR (Status)) {
      return;
    }

    Next = MIN (End, Descriptor.BaseAddress + Descriptor.Length);
    if (Descriptor.GcdMemoryType != EfiGcdMemoryTypeNonExistent) {
      continue;
    }

    // Map it first, DXE may use it as soon as it is added.
    Status = Cpu->SetMemoryAttributes (Cpu, Base, Next - Base, Attributes);
    if (!EFI_ERROR (Status)) {
      Status = gDS->AddMemorySpace (EfiGcdMemoryTypeSystemMemory, Base, Next - Base, Capabilities);
    }

    if (!EFI_ERROR (Status)) {
      Status = gDS->SetMemorySpaceAttributes (Base, Next - Base, EFI_MEMORY_WB);
    }

    DEBUG ((DEBUG_INFO, "Trogdor RAM %lx-%lx capabilities %lx: %r\n", Base, Next, Capabilities, Status));
  }
}

/**
  Add the memory that the wrapper's device tree does not have.

  The device tree describes a small arena for PrePi. The scanout and the image
  of this firmware are inside of what coreboot calls RAM, and stay out.
**/
STATIC
VOID
AddSystemMemory (
  VOID
  )
{
  struct {
    EFI_PHYSICAL_ADDRESS    Base;
    EFI_PHYSICAL_ADDRESS    End;
  }                      Used[4];
  UINTN                  UsedCount = 0;
  EFI_CPU_ARCH_PROTOCOL  *Cpu;
  TROGDOR_SCANOUT        Scanout;
  EFI_PEI_HOB_POINTERS   Hob;
  EFI_PHYSICAL_ADDRESS   Base;
  EFI_PHYSICAL_ADDRESS   End;
  EFI_PHYSICAL_ADDRESS   Stop;
  EFI_PHYSICAL_ADDRESS   Resume;
  UINT64                 Size;

  if (EFI_ERROR (gBS->LocateProtocol (&gEfiCpuArchProtocolGuid, NULL, (VOID **)&Cpu))) {
    return;
  }

  if (!EFI_ERROR (TrogdorGetScanout (&Scanout))) {
    Used[UsedCount].Base  = Scanout.Base & ~(UINT64)EFI_PAGE_MASK;
    Used[UsedCount++].End = ALIGN_VALUE (Scanout.Base + Scanout.Size, SIZE_4KB);
  }

  // The wrapper is in the same 2 MiB block as the start of the image.
  for (Hob.Raw = GetFirstHob (EFI_HOB_TYPE_FV); Hob.Raw != NULL; Hob.Raw = GetNextHob (EFI_HOB_TYPE_FV, GET_NEXT_HOB (Hob))) {
    if (UsedCount == ARRAY_SIZE (Used)) {
      DEBUG ((DEBUG_ERROR, "%a: too many firmware volumes\n", __func__));
      return;
    }

    Used[UsedCount].Base  = Hob.FirmwareVolume->BaseAddress & ~(UINT64)(SIZE_2MB - 1);
    Used[UsedCount++].End = ALIGN_VALUE (Hob.FirmwareVolume->BaseAddress + Hob.FirmwareVolume->Length, SIZE_2MB);
  }

  for (UINTN Index = 0; !EFI_ERROR (TrogdorGetRamRange (Index, &Base, &Size)); Index++) {
    if (Base > MAX_UINT64 - Size) {
      continue;
    }

    End  = (Base + Size) & ~(UINT64)EFI_PAGE_MASK;
    Base = ALIGN_VALUE (Base, SIZE_4KB);
    while (Base < End) {
      // Go up to the next range in use and continue behind it.
      Stop   = End;
      Resume = End;
      for (UINTN Entry = 0; Entry < UsedCount; Entry++) {
        if ((Used[Entry].End > Base) && (Used[Entry].Base < Stop)) {
          Stop   = MAX (Base, Used[Entry].Base);
          Resume = Used[Entry].End;
        }
      }

      AddRamRange (Cpu, Base, Stop);
      Base = Resume;
    }
  }
}

/**
  Assign a BAR to the qemu-xhci controller and enable it.

  @retval EFI_NOT_FOUND  QEMU was started without the controller.
**/
STATIC
EFI_STATUS
SetUpQemuXhci (
  VOID
  )
{
  EFI_STATUS  Status;

  Status = MapMmioMemory (QEMU_XHCI_CONFIG_BASE, SIZE_4KB, EFI_MEMORY_UC | EFI_MEMORY_XP);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  // Class code: USB controller, xHCI.
  if ((MmioRead32 (QEMU_XHCI_CONFIG_BASE + 8) >> 8) != 0x0c0330) {
    return EFI_NOT_FOUND;
  }

  MmioWrite32 (QEMU_XHCI_CONFIG_BASE + 0x10, QEMU_XHCI_BASE);
  MmioWrite32 (QEMU_XHCI_CONFIG_BASE + 0x14, 0);
  MmioWrite16 (QEMU_XHCI_CONFIG_BASE + 4, 6);  // Memory space, bus master
  return EFI_SUCCESS;
}

/**
  Register the xHCI controller as a non-discoverable device.
**/
STATIC
EFI_STATUS
RegisterXhci (
  IN BOOLEAN  IsQemu
  )
{
  EFI_PHYSICAL_ADDRESS  Base;
  UINT32                Capability;
  EFI_STATUS            Status;

  Base = SC7180_USB_XHCI_BASE;
  if (IsQemu) {
    Status = SetUpQemuXhci ();
    if (EFI_ERROR (Status)) {
      return Status;
    }

    Base = QEMU_XHCI_BASE;
  }

  Status = MapMmioMemory (Base, XHCI_SIZE, EFI_MEMORY_UC | EFI_MEMORY_XP);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  // CAPLENGTH in the low byte, HCIVERSION in the high half.
  Capability = MmioRead32 (Base);
  DEBUG ((DEBUG_INFO, "Trogdor xHCI at %lx CAP=%08x\n", Base, Capability));
  if (((Capability & 0xff) < 0x20) || ((Capability >> 16) < 0x90) || ((Capability >> 16) >= 0x200)) {
    return EFI_UNSUPPORTED;
  }

  return RegisterNonDiscoverableMmioDevice (
           NonDiscoverableDeviceTypeXhci,
           NonDiscoverableDeviceDmaTypeNonCoherent,
           NULL,
           NULL,
           1,
           (UINTN)Base,
           (UINTN)XHCI_SIZE
           );
}

EFI_STATUS
EFIAPI
TrogdorPlatformEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_SMBIOS_PROTOCOL  *Smbios;
  FDT_CLIENT_PROTOCOL  *Fdt;
  INT32                Node;
  BOOLEAN              IsQemu;
  EFI_STATUS           Status;

  Status = gBS->LocateProtocol (&gFdtClientProtocolGuid, NULL, (VOID **)&Fdt);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  // SC7180 has no PL011; QEMU virt always does.
  IsQemu = !EFI_ERROR (Fdt->FindCompatibleNode (Fdt, "arm,pl011", &Node));

  // QEMU tests hand over made-up tables, whose memory need not exist.
  if (!IsQemu) {
    AddSystemMemory ();
  }

  Status = gBS->LocateProtocol (&gEfiSmbiosProtocolGuid, NULL, (VOID **)&Smbios);
  if (!EFI_ERROR (Status)) {
    PublishSmbios (Smbios, IsQemu);
  }

  // A missing controller must not unload the driver.
  Status = RegisterXhci (IsQemu);
  DEBUG ((DEBUG_INFO, "%a: xHCI: %r\n", __func__, Status));
  return EFI_SUCCESS;
}
