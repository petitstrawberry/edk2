/** @file
  Brightness of the panel, a PWM output of the ChromeOS EC.

  The EC is on the SPI bus of an SC7180 serial engine (GENI). This sends it one
  host command (protocol version 3) and checks the result. The firmware before
  us has loaded the engine and set its clock and pins up.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Library/BaseLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/MapMmioLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include "EcBacklight.h"

// QUPv3 wrapper 1, serial engine 0.
#define GENI_BASE           0x00A80000U
#define GENI_SPI_LOOPBACK   (GENI_BASE + 0x22C)
#define GENI_SPI_CS         (GENI_BASE + 0x250)
#define GENI_GRANULARITY    (GENI_BASE + 0x254)
#define GENI_TX_PACKING0    (GENI_BASE + 0x260)
#define GENI_TX_PACKING1    (GENI_BASE + 0x264)
#define GENI_SPI_WORD_LEN   (GENI_BASE + 0x268)
#define GENI_SPI_TX_LEN     (GENI_BASE + 0x26C)
#define GENI_SPI_RX_LEN     (GENI_BASE + 0x270)
#define GENI_RX_PACKING0    (GENI_BASE + 0x284)
#define GENI_RX_PACKING1    (GENI_BASE + 0x288)
#define GENI_COMMAND        (GENI_BASE + 0x600)
#define GENI_IRQ_STATUS     (GENI_BASE + 0x610)
#define GENI_IRQ_CLEAR      (GENI_BASE + 0x618)
#define GENI_TX_FIFO        (GENI_BASE + 0x700)
#define GENI_RX_FIFO        (GENI_BASE + 0x780)
#define GENI_RX_STATUS      (GENI_BASE + 0x804)
#define GENI_TX_WATERMARK   (GENI_BASE + 0x80C)

#define GENI_OPCODE(x)      ((UINT32)(x) << 27)
#define SPI_TX_ONLY         GENI_OPCODE (1)
#define SPI_RX_ONLY         GENI_OPCODE (2)
#define SPI_CS_ASSERT       GENI_OPCODE (8)
#define SPI_CS_DEASSERT     GENI_OPCODE (9)
#define SPI_KEEP_CS         BIT2
#define GENI_IRQ_DONE       BIT0
#define GENI_RX_WORDS_MASK  0x01FFFFFF

// Four bytes to a FIFO word, first byte lowest, most significant bit first.
#define GENI_PACKING0  (0x0FE | (0x1FE << 10))
#define GENI_PACKING1  (0x2FE | (0x3FF << 10))

// The bytes the EC sends before its response.
#define EC_FRAME_START  0xEC
#define EC_BAD_DATA     0xFB
#define EC_NOT_READY    0xFC

#define EC_PROTOCOL_VERSION        3
#define EC_CMD_PWM_SET_DUTY        0x0025
#define EC_PWM_TYPE_DISPLAY_LIGHT  2
#define EC_PWM_MAX_DUTY            0xFFFF

#pragma pack (1)
typedef struct {
  UINT8     Version;
  UINT8     Checksum;      // All bytes of the packet add up to 0.
  UINT16    Command;
  UINT8     CommandVersion;
  UINT8     Reserved;
  UINT16    DataLength;
  // The parameters of EC_CMD_PWM_SET_DUTY.
  UINT16    Duty;
  UINT8     PwmType;
  UINT8     Index;
} EC_PWM_REQUEST;

typedef struct {
  UINT8     Version;
  UINT8     Checksum;
  UINT16    Result;
  UINT16    DataLength;
  UINT16    Reserved;
} EC_RESPONSE;
#pragma pack ()

// Transfers below go through the FIFO as whole words.
STATIC_ASSERT (sizeof (EC_PWM_REQUEST) % sizeof (UINT32) == 0, "request size");
STATIC_ASSERT (sizeof (EC_RESPONSE) % sizeof (UINT32) == 0, "response size");

/**
  Wait until the engine has finished its command.
**/
STATIC
EFI_STATUS
WaitDone (
  VOID
  )
{
  for (UINTN Index = 0; Index < 1000; Index++) {
    if ((MmioRead32 (GENI_IRQ_STATUS) & GENI_IRQ_DONE) != 0) {
      return EFI_SUCCESS;
    }

    gBS->Stall (10);
  }

  return EFI_TIMEOUT;
}

STATIC
VOID
StartCommand (
  IN UINT32  Command
  )
{
  MmioWrite32 (GENI_IRQ_CLEAR, MAX_UINT32);
  MmioWrite32 (GENI_COMMAND, Command);
}

STATIC
EFI_STATUS
SetChipSelect (
  IN BOOLEAN  Assert
  )
{
  StartCommand (Assert ? SPI_CS_ASSERT : SPI_CS_DEASSERT);
  return WaitDone ();
}

STATIC
EFI_STATUS
Send (
  IN CONST UINT32  *Words,
  IN UINT32        Bytes
  )
{
  MmioWrite32 (GENI_TX_WATERMARK, 0);
  MmioWrite32 (GENI_SPI_TX_LEN, Bytes);
  StartCommand (SPI_TX_ONLY | SPI_KEEP_CS);
  for (UINTN Index = 0; Index < Bytes / sizeof (UINT32); Index++) {
    MmioWrite32 (GENI_TX_FIFO, Words[Index]);
  }

  return WaitDone ();
}

/**
  Receive bytes into whole words. A last word that is not full has its bytes
  at the bottom.
**/
STATIC
EFI_STATUS
Receive (
  OUT UINT32  *Words,
  IN  UINT32  Bytes
  )
{
  EFI_STATUS  Status;
  UINTN       Count = (Bytes + 3) / sizeof (UINT32);

  MmioWrite32 (GENI_SPI_RX_LEN, Bytes);
  StartCommand (SPI_RX_ONLY | SPI_KEEP_CS);
  Status = WaitDone ();
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if ((MmioRead32 (GENI_RX_STATUS) & GENI_RX_WORDS_MASK) < Count) {
    return EFI_DEVICE_ERROR;
  }

  for (UINTN Index = 0; Index < Count; Index++) {
    Words[Index] = MmioRead32 (GENI_RX_FIFO);
  }

  return EFI_SUCCESS;
}

/**
  Skip what the EC sends while it works on the command.
**/
STATIC
EFI_STATUS
WaitFrameStart (
  VOID
  )
{
  EFI_STATUS  Status;
  UINT32      Word;

  // One byte takes about 8 us at the 1 MHz that the bus runs at.
  for (UINTN Index = 0; Index < 5000; Index++) {
    Status = Receive (&Word, 1);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    switch (Word & 0xFF) {
      case EC_FRAME_START:
        return EFI_SUCCESS;
      case EC_BAD_DATA:
      case EC_NOT_READY:
        DEBUG ((DEBUG_ERROR, "%a: EC status %02x\n", __func__, Word & 0xFF));
        return EFI_DEVICE_ERROR;
      default:
        break;
    }
  }

  return EFI_TIMEOUT;
}

EFI_STATUS
EcSetBacklight (
  IN UINTN  Percent
  )
{
  EC_PWM_REQUEST  Request = { 0 };
  EC_RESPONSE     Response;
  EFI_STATUS      Status;

  ASSERT (Percent <= 100);
  Status = MapMmioMemory (GENI_BASE, SIZE_4KB, EFI_MEMORY_UC | EFI_MEMORY_XP);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Request.Version    = EC_PROTOCOL_VERSION;
  Request.Command    = EC_CMD_PWM_SET_DUTY;
  Request.DataLength = sizeof (Request) - OFFSET_OF (EC_PWM_REQUEST, Duty);
  Request.Duty       = (UINT16)(Percent * EC_PWM_MAX_DUTY / 100);
  Request.PwmType    = EC_PWM_TYPE_DISPLAY_LIGHT;
  Request.Checksum   = CalculateCheckSum8 ((CONST UINT8 *)&Request, sizeof (Request));

  MmioWrite32 (GENI_SPI_LOOPBACK, 0);
  MmioWrite32 (GENI_SPI_CS, 0);
  MmioWrite32 (GENI_SPI_WORD_LEN, 8 - 4);  // 8 bits, from a minimum of 4
  MmioWrite32 (GENI_GRANULARITY, 0);
  MmioWrite32 (GENI_TX_PACKING0, GENI_PACKING0);
  MmioWrite32 (GENI_TX_PACKING1, GENI_PACKING1);
  MmioWrite32 (GENI_RX_PACKING0, GENI_PACKING0);
  MmioWrite32 (GENI_RX_PACKING1, GENI_PACKING1);

  // The EC wants a pause between two transactions.
  gBS->Stall (200);
  Status = SetChipSelect (TRUE);
  if (!EFI_ERROR (Status)) {
    Status = Send ((CONST UINT32 *)&Request, sizeof (Request));
  }

  if (!EFI_ERROR (Status)) {
    Status = WaitFrameStart ();
  }

  if (!EFI_ERROR (Status)) {
    Status = Receive ((UINT32 *)&Response, sizeof (Response));
  }

  SetChipSelect (FALSE);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if ((Response.Version != EC_PROTOCOL_VERSION) || (Response.Result != 0)) {
    DEBUG ((DEBUG_ERROR, "%a: EC version %u result %u\n", __func__, Response.Version, Response.Result));
    return EFI_DEVICE_ERROR;
  }

  return EFI_SUCCESS;
}
