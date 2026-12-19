/** @file
  Graphics Output on the scanout that coreboot or Depthcharge left running.

  One mode, described entirely by TrogdorHandoffLib. The panel and the DSI/eDP
  link are not touched. Without a scanout the driver does not load and the
  serial console remains.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Protocol/DevicePath.h>
#include <Protocol/GraphicsOutput.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/FrameBufferBltLib.h>
#include <Library/MapMmioLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/TrogdorHandoffLib.h>
#include <Library/UefiBootServicesTableLib.h>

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
  EFI_STATUS       Status;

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
