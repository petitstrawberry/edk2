/** @file
  Graphics Output on the scanout that coreboot or Depthcharge left running.

  One mode, described entirely by TrogdorHandoffLib. The panel and the DSI/eDP
  link keep their setup, the driver only restarts the output if Depthcharge
  stopped it. Without a scanout the driver does not load and the serial console
  remains.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Protocol/DevicePath.h>
#include <Protocol/FdtClient.h>
#include <Protocol/GraphicsOutput.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/FrameBufferBltLib.h>
#include <Library/IoLib.h>
#include <Library/MapMmioLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/TrogdorHandoffLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include "EcBacklight.h"

STATIC FRAME_BUFFER_CONFIGURE                *mBlt;
STATIC EFI_GRAPHICS_OUTPUT_MODE_INFORMATION  mInfo;
STATIC EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE     mMode = { 1, 0, &mInfo, sizeof (mInfo), 0, 0 };

// The vendor GUID is that of the former HomestarGop driver, so that console
// variables saved on Homestar stay valid.
#pragma pack (1)
STATIC struct {
  VENDOR_DEVICE_PATH          Panel;
  EFI_DEVICE_PATH_PROTOCOL    End;
} mPath = {
  {
    { HARDWARE_DEVICE_PATH, HW_VENDOR_DP, { sizeof (VENDOR_DEVICE_PATH), 0 } },
    { 0x455c637e, 0x95ac, 0x448c, { 0xa8, 0xf9, 0x64, 0x66, 0xb8, 0x52, 0x77, 0x54 } }
  },
  { END_DEVICE_PATH_TYPE, END_ENTIRE_DEVICE_PATH_SUBTYPE, { sizeof (EFI_DEVICE_PATH_PROTOCOL), 0 } }
};
#pragma pack ()

STATIC
EFI_STATUS
EFIAPI
QueryMode (
  IN  EFI_GRAPHICS_OUTPUT_PROTOCOL          *This,
  IN  UINT32                                ModeNumber,
  OUT UINTN                                 *SizeOfInfo,
  OUT EFI_GRAPHICS_OUTPUT_MODE_INFORMATION  **Info
  )
{
  if ((This == NULL) || (ModeNumber != 0) || (SizeOfInfo == NULL) || (Info == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  *Info = AllocateCopyPool (sizeof (mInfo), &mInfo);
  if (*Info == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  *SizeOfInfo = sizeof (mInfo);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
SetMode (
  IN EFI_GRAPHICS_OUTPUT_PROTOCOL  *This,
  IN UINT32                        ModeNumber
  )
{
  if (ModeNumber != 0) {
    return EFI_UNSUPPORTED;
  }

  ZeroMem ((VOID *)(UINTN)mMode.FrameBufferBase, mMode.FrameBufferSize);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
Blt (
  IN EFI_GRAPHICS_OUTPUT_PROTOCOL       *This,
  IN EFI_GRAPHICS_OUTPUT_BLT_PIXEL      *BltBuffer  OPTIONAL,
  IN EFI_GRAPHICS_OUTPUT_BLT_OPERATION  BltOperation,
  IN UINTN                              SourceX,
  IN UINTN                              SourceY,
  IN UINTN                              DestinationX,
  IN UINTN                              DestinationY,
  IN UINTN                              Width,
  IN UINTN                              Height,
  IN UINTN                              Delta
  )
{
  if ((BltOperation >= EfiGraphicsOutputBltOperationMax) ||
      ((BltBuffer == NULL) && (BltOperation != EfiBltVideoToVideo)))
  {
    return EFI_INVALID_PARAMETER;
  }

  return FrameBufferBlt (
           mBlt,
           BltBuffer,
           BltOperation,
           SourceX,
           SourceY,
           DestinationX,
           DestinationY,
           Width,
           Height,
           Delta
           );
}

STATIC EFI_GRAPHICS_OUTPUT_PROTOCOL  mGop = { QueryMode, SetMode, Blt, &mMode };

typedef struct {
  CONST CHAR8    *Name;
  UINT32         Address;
} SC7180_REGISTER;

#define DISP_CC_MDSS_GDSC  0x0AF03000U
#define DISP_CC_MDSS_AHB   0x0AF02080U
#define INTF1_TIMING_EN    0x0AE6B800U
#define DSI0_CTRL          0x0AE94004U
#define DSI0_FIFO_STATUS   0x0AE9400CU
#define GPIO12_IN_OUT      0x03D0C004U

// What Depthcharge uses.
#define BACKLIGHT_PERCENT  80

// What coreboot sets: four data lanes, the clock lane, video mode, enable.
#define DSI0_CTRL_VIDEO  ((0xF << 4) | BIT8 | BIT1 | BIT0)

// These can be read whether or not the display is powered.
STATIC CONST SC7180_REGISTER  mPowerRegisters[] = {
  { "GPIO12 backlight", GPIO12_IN_OUT },  // Bit 0 is the input, bit 1 the output
  { "MDSS GDSC",        DISP_CC_MDSS_GDSC },
  { "AHB clock",        DISP_CC_MDSS_AHB },
  { "MDP clock",        0x0AF0200C },
  { "PCLK0 clock",      0x0AF02004 },
  { "BYTE0 clock",      0x0AF02028 },
  { "BYTE0 INTF clock", 0x0AF0202C },
  { "ESC0 clock",       0x0AF02038 },
};

// These need the power and the AHB clock of the display subsystem.
STATIC CONST SC7180_REGISTER  mDisplayRegisters[] = {
  { "SSPP0 size",       0x0AE05000 },
  { "SSPP0 address",    0x0AE05014 },
  { "SSPP0 stride",     0x0AE05024 },
  { "SSPP0 format",     0x0AE05030 },
  { "CTL0 layer 0",     0x0AE02000 },
  { "CTL0 INTF active", 0x0AE020F4 },
  { "LM0 size",         0x0AE45004 },
  { "INTF1 timing",     INTF1_TIMING_EN },  // Depthcharge clears it to stop
  { "INTF1 config",     0x0AE6B804 },
  { "INTF1 HSYNC",      0x0AE6B808 },
  { "INTF1 VSYNC",      0x0AE6B80C },
  { "DSI control",      DSI0_CTRL },  // Depthcharge clears it to stop
  { "DSI status",       0x0AE94008 },
  { "DSI FIFO status",  DSI0_FIFO_STATUS },
  { "DSI video mode",   0x0AE94010 },
  { "DSI lane status",  0x0AE940A8 },
  { "DSI lane control", 0x0AE940AC },
  { "DSI clock ctrl",   0x0AE9411C },
  { "DSI clock status", 0x0AE94120 },
};

STATIC
VOID
DumpRegisters (
  IN CONST SC7180_REGISTER  *Registers,
  IN UINTN                  Count
  )
{
  UINTN       Index;
  EFI_STATUS  Status;

  for (Index = 0; Index < Count; Index++) {
    // The tables are grouped by page.
    if ((Index == 0) ||
        (Registers[Index].Address / EFI_PAGE_SIZE != Registers[Index - 1].Address / EFI_PAGE_SIZE))
    {
      Status = MapMmioMemory (Registers[Index].Address, sizeof (UINT32), EFI_MEMORY_UC | EFI_MEMORY_XP);
      if (EFI_ERROR (Status)) {
        DEBUG ((DEBUG_ERROR, "Display: cannot map %08x: %r\n", Registers[Index].Address, Status));
        return;
      }
    }

    // Print the address first. If the read hangs, the log shows where.
    DEBUG ((DEBUG_INFO, "Display %a [%08x] = ", Registers[Index].Name, Registers[Index].Address));
    DEBUG ((DEBUG_INFO, "%08x\n", MmioRead32 (Registers[Index].Address)));
  }
}

/**
  Check for a SC7180 whose display registers can be accessed, and log them.

  Without power or the AHB clock an access may hang.
**/
STATIC
BOOLEAN
IsDisplayPowered (
  VOID
  )
{
  FDT_CLIENT_PROTOCOL  *Fdt;
  INT32                Node;
  EFI_STATUS           Status;

  // QEMU has none of these devices. SC7180 has no PL011, QEMU always does.
  Status = gBS->LocateProtocol (&gFdtClientProtocolGuid, NULL, (VOID **)&Fdt);
  if (EFI_ERROR (Status) || !EFI_ERROR (Fdt->FindCompatibleNode (Fdt, "arm,pl011", &Node))) {
    return FALSE;
  }

  DEBUG_CODE (
    DumpRegisters (mPowerRegisters, ARRAY_SIZE (mPowerRegisters));
    );

  if (EFI_ERROR (MapMmioMemory (DISP_CC_MDSS_GDSC, sizeof (UINT32), EFI_MEMORY_UC | EFI_MEMORY_XP)) ||
      EFI_ERROR (MapMmioMemory (DISP_CC_MDSS_AHB, sizeof (UINT32), EFI_MEMORY_UC | EFI_MEMORY_XP)))
  {
    return FALSE;
  }

  // GDSC bit 31 is power on, clock bit 31 is clock off.
  if (((MmioRead32 (DISP_CC_MDSS_GDSC) & BIT31) == 0) ||
      ((MmioRead32 (DISP_CC_MDSS_AHB) & BIT31) != 0))
  {
    DEBUG ((DEBUG_INFO, "Display is not powered\n"));
    return FALSE;
  }

  DEBUG_CODE (
    DumpRegisters (mDisplayRegisters, ARRAY_SIZE (mDisplayRegisters));
    );

  return TRUE;
}

/**
  Undo what Depthcharge does to stop the display.

  Builds of the Trogdor firmware branch do that before they start alternate
  firmware, newer ones do not. Everything else is still set up.
**/
STATIC
VOID
RestartDisplay (
  VOID
  )
{
  EFI_STATUS  Status;

  if (EFI_ERROR (MapMmioMemory (INTF1_TIMING_EN, sizeof (UINT32), EFI_MEMORY_UC | EFI_MEMORY_XP)) ||
      EFI_ERROR (MapMmioMemory (DSI0_CTRL, sizeof (UINT32), EFI_MEMORY_UC | EFI_MEMORY_XP)) ||
      EFI_ERROR (MapMmioMemory (GPIO12_IN_OUT, sizeof (UINT32), EFI_MEMORY_UC | EFI_MEMORY_XP)))
  {
    DEBUG ((DEBUG_ERROR, "%a: cannot map the display registers\n", __func__));
    return;
  }

  if ((MmioRead32 (INTF1_TIMING_EN) != 0) || (MmioRead32 (DSI0_CTRL) != 0)) {
    return;
  }

  MmioWrite32 (DSI0_FIFO_STATUS, MmioRead32 (DSI0_FIFO_STATUS));  // Write 1 to clear
  MmioWrite32 (DSI0_CTRL, DSI0_CTRL_VIDEO);
  MmioWrite32 (INTF1_TIMING_EN, 1);
  Status = EcSetBacklight (BACKLIGHT_PERCENT);
  MmioWrite32 (GPIO12_IN_OUT, BIT1);                              // Backlight enable
  DEBUG ((DEBUG_INFO, "Display restarted, backlight: %r\n", Status));
}

EFI_STATUS
EFIAPI
TrogdorGopEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  TROGDOR_SCANOUT  Scanout;
  VOID             *FrameBuffer;
  EFI_HANDLE       Handle;
  UINTN            Bytes;
  BOOLEAN          Powered;
  EFI_STATUS       Status;

  Powered = IsDisplayPowered ();

  Status = TrogdorGetScanout (&Scanout);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  mInfo                 = Scanout.Info;
  mMode.FrameBufferBase = Scanout.Base;
  mMode.FrameBufferSize = Scanout.Size;

  //
  // Refuses a buffer inside system memory, which DXE would hand out.
  //
  // OPEN: if Depthcharge puts its framebuffer inside the RAM that the device
  // tree describes, this means no display on that path. Check the address on
  // hardware. The fix would be to reserve it in the wrapper's device tree.
  //
  Status = MapMmioMemory (
             mMode.FrameBufferBase,
             mMode.FrameBufferSize,
             EFI_MEMORY_WC | EFI_MEMORY_XP
             );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: cannot map %lx: %r\n", __func__, mMode.FrameBufferBase, Status));
    return Status;
  }

  // The first call only reports the size of the configuration.
  FrameBuffer = (VOID *)(UINTN)mMode.FrameBufferBase;
  Bytes       = 0;
  Status      = FrameBufferBltConfigure (FrameBuffer, &mInfo, NULL, &Bytes);
  if (Status != RETURN_BUFFER_TOO_SMALL) {
    return EFI_DEVICE_ERROR;
  }

  mBlt = AllocatePool (Bytes);
  if (mBlt == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Status = FrameBufferBltConfigure (FrameBuffer, &mInfo, mBlt, &Bytes);
  if (!EFI_ERROR (Status)) {
    SetMode (&mGop, 0);
    if (Powered) {
      RestartDisplay ();
    }

    Handle = NULL;
    Status = gBS->InstallMultipleProtocolInterfaces (
                    &Handle,
                    &gEfiDevicePathProtocolGuid,
                    &mPath,
                    &gEfiGraphicsOutputProtocolGuid,
                    &mGop,
                    NULL
                    );
  }

  if (EFI_ERROR (Status)) {
    FreePool (mBlt);
  }

  return Status;
}
