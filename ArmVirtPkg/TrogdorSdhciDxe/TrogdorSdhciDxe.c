/** @file
  The SC7180 eMMC (SDCC1) and SD (SDCC2) host controllers of Trogdor
  Chromebooks.

  SdMmcPciHcDxe drives the controllers. This driver sets their clocks up,
  registers them, and adds through the SD/MMC override protocol what the
  Qualcomm controller needs on top of the SDHCI standard: somebody has to
  answer its power requests, or a reset of the controller does not finish.

  The bus stays at 50 MHz. HS200, HS400 and the UHS modes need the delay line
  of the controller and, for SD, a switch of the I/O supply.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Protocol/FdtClient.h>
#include <Protocol/SdMmcOverride.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/MapMmioLib.h>
#include <Library/NonDiscoverableDeviceRegistrationLib.h>
#include <Library/UefiBootServicesTableLib.h>

#define SDCC_SIZE  SIZE_4KB

// Card detect of the SD slot, GPIO 69. Bit 0 is the input, low with a card.
#define GPIO69_IN_OUT  0x03545004U

// Standard SDHCI registers.
#define SDHCI_PRESENT_STATE  0x24
#define SDHCI_HOST_CONTROL   0x28
#define SDHCI_POWER_CONTROL  0x29
#define SDHCI_CLOCK_CONTROL  0x2C
#define SDHCI_CAPABILITIES   0x40
#define SDHCI_VERSION        0xFE

// Vendor registers of SDCC version 5.
#define SDCC_DLL_CONFIG      0x200
#define SDCC_VENDOR_SPEC     0x20C
#define SDCC_PWRCTL_STATUS   0x240
#define SDCC_PWRCTL_CLEAR    0x248
#define SDCC_PWRCTL_CTL      0x24C

#define DLL_CONFIG_PDN  BIT29
#define DLL_CONFIG_RST  BIT30

#define VENDOR_SPEC_RESET_VALUE  0x0A9C
#define VENDOR_SPEC_PADS_1V8     (BIT15 | BIT16)

// Requests in STATUS and CLEAR, answers in CTL.
#define PWRCTL_BUS_REQUESTS  (BIT0 | BIT1)
#define PWRCTL_IO_REQUESTS   (BIT2 | BIT3)
#define PWRCTL_BUS_SUCCESS   BIT0
#define PWRCTL_IO_SUCCESS    BIT2

// Clock branches. Bit 31 is clock off.
#define BRANCH_ENABLE  BIT0
#define BRANCH_OFF     BIT31

// Root clock generator of the controller clock: 300 MHz (GPLL0 even) / 3.
// The divider field holds 2 * divider - 1.
#define RCG_UPDATE          BIT0
#define RCG_CONFIG          4
#define RCG_CONFIG_100_MHZ  ((6 << 8) | 5)
#define BASE_CLOCK_MHZ      100

// The capabilities register, in the layout of the SDHCI specification.
#define CAP_BUS_WIDTH_8    BIT18
#define CAP_VOLTAGE_33     BIT24
#define CAP_VOLTAGE_30     BIT25
#define CAP_VOLTAGE_18     BIT26
#define CAP_64_BIT         (BIT27 | BIT28)
#define CAP_SLOT_TYPE      (BIT30 | BIT31)
#define CAP_SLOT_EMBEDDED  BIT30
// SDR50, SDR104 and DDR50 in the second word, and the HS400 bit that
// SdMmcPciHcDxe expects at the top.
#define CAP2_FAST_MODES  (BIT0 | BIT1 | BIT2 | BIT31)

typedef struct {
  CONST CHAR8    *Name;
  UINT32         Base;
  UINT32         AhbBranch;
  UINT32         AppsBranch;
  UINT32         AppsRcg;
  BOOLEAN        IsEmmc;
  EFI_HANDLE     Handle;
} SDCC;

STATIC SDCC  mControllers[] = {
  { "eMMC", 0x007C4000, 0x00112008, 0x0011200C, 0x00112028, TRUE,  NULL },
  { "SD",   0x08804000, 0x00114008, 0x00114004, 0x0011400C, FALSE, NULL },
};

/**
  @return The controller behind a handle, or NULL.
**/
STATIC
SDCC *
FindController (
  IN EFI_HANDLE  Handle
  )
{
  for (UINTN Index = 0; Index < ARRAY_SIZE (mControllers); Index++) {
    if ((Handle != NULL) && (mControllers[Index].Handle == Handle)) {
      return &mControllers[Index];
    }
  }

  return NULL;
}

/**
  Answer the power requests that a write to the power control register raises.

  The supplies are already on and the pads are set by ResetPost(), so there is
  nothing to switch.
**/
STATIC
VOID
AnswerPowerRequests (
  IN CONST SDCC  *Sdcc
  )
{
  UINT32  Requests;
  UINT32  Answer;

  // A request shows up a little after the write that causes it.
  for (UINTN Index = 0; Index < 20; Index++) {
    gBS->Stall (50);
    Requests = MmioRead32 (Sdcc->Base + SDCC_PWRCTL_STATUS) & (PWRCTL_BUS_REQUESTS | PWRCTL_IO_REQUESTS);
    if (Requests == 0) {
      continue;
    }

    Answer  = ((Requests & PWRCTL_BUS_REQUESTS) != 0) ? PWRCTL_BUS_SUCCESS : 0;
    Answer |= ((Requests & PWRCTL_IO_REQUESTS) != 0) ? PWRCTL_IO_SUCCESS : 0;
    MmioWrite32 (Sdcc->Base + SDCC_PWRCTL_CLEAR, Requests);
    MmioWrite32 (Sdcc->Base + SDCC_PWRCTL_CTL, Answer);
    DEBUG ((DEBUG_INFO, "%a: answered power request %x\n", Sdcc->Name, Requests));
  }
}

STATIC
VOID
DumpController (
  IN CONST SDCC   *Sdcc,
  IN CONST CHAR8  *When
  )
{
  DEBUG ((
    DEBUG_INFO,
    "%a %a: present %08x host %02x power %02x clock %04x version %04x cap %08x %08x\n",
    Sdcc->Name,
    When,
    MmioRead32 (Sdcc->Base + SDHCI_PRESENT_STATE),
    MmioRead8 (Sdcc->Base + SDHCI_HOST_CONTROL),
    MmioRead8 (Sdcc->Base + SDHCI_POWER_CONTROL),
    MmioRead16 (Sdcc->Base + SDHCI_CLOCK_CONTROL),
    MmioRead16 (Sdcc->Base + SDHCI_VERSION),
    MmioRead32 (Sdcc->Base + SDHCI_CAPABILITIES),
    MmioRead32 (Sdcc->Base + SDHCI_CAPABILITIES + 4)
    ));
  DEBUG ((
    DEBUG_INFO,
    "%a %a: dll %08x vendor %08x pwrctl %x ctl %x\n",
    Sdcc->Name,
    When,
    MmioRead32 (Sdcc->Base + SDCC_DLL_CONFIG),
    MmioRead32 (Sdcc->Base + SDCC_VENDOR_SPEC),
    MmioRead32 (Sdcc->Base + SDCC_PWRCTL_STATUS),
    MmioRead32 (Sdcc->Base + SDCC_PWRCTL_CTL)
    ));
}

STATIC
BOOLEAN
IsSdCardPresent (
  VOID
  )
{
  if (EFI_ERROR (MapMmioMemory (GPIO69_IN_OUT, sizeof (UINT32), EFI_MEMORY_UC | EFI_MEMORY_XP))) {
    return FALSE;
  }

  return (MmioRead32 (GPIO69_IN_OUT) & BIT0) == 0;
}

STATIC
EFI_STATUS
EFIAPI
SdccCapability (
  IN     EFI_HANDLE  ControllerHandle,
  IN     UINT8       Slot,
  IN OUT VOID        *SdMmcHcSlotCapability,
  IN OUT UINT32      *BaseClkFreq
  )
{
  CONST SDCC  *Sdcc = FindController (ControllerHandle);
  UINT32      *Capability = SdMmcHcSlotCapability;

  if (Sdcc == NULL) {
    return EFI_SUCCESS;
  }

  // The register cannot express the base clock.
  *BaseClkFreq = BASE_CLOCK_MHZ;

  // 2.9 V is on the card, so ask for 3.0 V. Buffers above 4 GiB are bounced
  // by NonDiscoverablePciDeviceDxe, which keeps the DMA descriptors simple.
  Capability[0] &= ~(UINT32)(CAP_VOLTAGE_33 | CAP_VOLTAGE_18 | CAP_64_BIT);
  Capability[0] |= CAP_VOLTAGE_30;
  Capability[1] &= ~(UINT32)CAP2_FAST_MODES;
  if (Sdcc->IsEmmc) {
    Capability[0] |= CAP_BUS_WIDTH_8;
  }

  //
  // The controller does not see the card detect line. It reports the slot as
  // empty, which is ignored for a device that cannot be removed. The price is
  // that a card put in or taken out later is not noticed.
  //
  if (Sdcc->IsEmmc || IsSdCardPresent ()) {
    Capability[0] &= ~(UINT32)CAP_SLOT_TYPE;
    Capability[0] |= CAP_SLOT_EMBEDDED;
  }

  return EFI_SUCCESS;
}

/**
  Put the vendor registers into the state for a slow bus.
**/
STATIC
VOID
ResetPost (
  IN CONST SDCC  *Sdcc
  )
{
  MmioWrite32 (
    Sdcc->Base + SDCC_VENDOR_SPEC,
    VENDOR_SPEC_RESET_VALUE | (Sdcc->IsEmmc ? VENDOR_SPEC_PADS_1V8 : 0)
    );

  // The delay line is only for clocks above 100 MHz.
  MmioOr32 (Sdcc->Base + SDCC_DLL_CONFIG, DLL_CONFIG_RST);
  MmioOr32 (Sdcc->Base + SDCC_DLL_CONFIG, DLL_CONFIG_PDN);
  AnswerPowerRequests (Sdcc);
}

STATIC
EFI_STATUS
EFIAPI
SdccNotifyPhase (
  IN     EFI_HANDLE               ControllerHandle,
  IN     UINT8                    Slot,
  IN     EDKII_SD_MMC_PHASE_TYPE  PhaseType,
  IN OUT VOID                     *PhaseData
  )
{
  CONST SDCC  *Sdcc = FindController (ControllerHandle);

  if (Sdcc == NULL) {
    return EFI_SUCCESS;
  }

  switch (PhaseType) {
    case EdkiiSdMmcResetPre:
      // A reset with the power on raises a request and waits for the answer.
      MmioWrite8 (Sdcc->Base + SDHCI_POWER_CONTROL, 0);
      AnswerPowerRequests (Sdcc);
      DumpController (Sdcc, "before reset");
      break;

    case EdkiiSdMmcResetPost:
      ResetPost (Sdcc);
      DumpController (Sdcc, "after reset");
      break;

    case EdkiiSdMmcInitHostPost:
      AnswerPowerRequests (Sdcc);
      DumpController (Sdcc, "after init");
      break;

    default:
      break;
  }

  return EFI_SUCCESS;
}

STATIC EDKII_SD_MMC_OVERRIDE  mOverride = {
  EDKII_SD_MMC_OVERRIDE_PROTOCOL_VERSION,
  SdccCapability,
  SdccNotifyPhase
};

/**
  Wait until Mask is clear in a register.
**/
STATIC
EFI_STATUS
WaitClear (
  IN UINT32  Address,
  IN UINT32  Mask
  )
{
  for (UINTN Index = 0; Index < 100; Index++) {
    if ((MmioRead32 (Address) & Mask) == 0) {
      return EFI_SUCCESS;
    }

    gBS->Stall (10);
  }

  return EFI_TIMEOUT;
}

/**
  Run the controller from 100 MHz and let its registers be accessed.
**/
STATIC
EFI_STATUS
EnableClocks (
  IN CONST SDCC  *Sdcc
  )
{
  EFI_STATUS  Status;

  // All of these registers are in one page.
  Status = MapMmioMemory (Sdcc->AhbBranch, sizeof (UINT32), EFI_MEMORY_UC | EFI_MEMORY_XP);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  DEBUG ((
    DEBUG_INFO,
    "%a clocks: AHB %08x apps %08x source %08x %08x\n",
    Sdcc->Name,
    MmioRead32 (Sdcc->AhbBranch),
    MmioRead32 (Sdcc->AppsBranch),
    MmioRead32 (Sdcc->AppsRcg),
    MmioRead32 (Sdcc->AppsRcg + RCG_CONFIG)
    ));

  MmioWrite32 (Sdcc->AppsRcg + RCG_CONFIG, RCG_CONFIG_100_MHZ);
  MmioOr32 (Sdcc->AppsRcg, RCG_UPDATE);
  Status = WaitClear (Sdcc->AppsRcg, RCG_UPDATE);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  MmioOr32 (Sdcc->AhbBranch, BRANCH_ENABLE);
  MmioOr32 (Sdcc->AppsBranch, BRANCH_ENABLE);
  Status = WaitClear (Sdcc->AhbBranch, BRANCH_OFF);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  return WaitClear (Sdcc->AppsBranch, BRANCH_OFF);
}

STATIC
EFI_STATUS
RegisterController (
  IN OUT SDCC  *Sdcc
  )
{
  EFI_STATUS  Status;

  Status = EnableClocks (Sdcc);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = MapMmioMemory (Sdcc->Base, SDCC_SIZE, EFI_MEMORY_UC | EFI_MEMORY_XP);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  DumpController (Sdcc, "at handoff");
  return RegisterNonDiscoverableMmioDevice (
           NonDiscoverableDeviceTypeSdhci,
           NonDiscoverableDeviceDmaTypeNonCoherent,
           NULL,
           &Sdcc->Handle,
           1,
           (UINTN)Sdcc->Base,
           (UINTN)SDCC_SIZE
           );
}

EFI_STATUS
EFIAPI
TrogdorSdhciEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  FDT_CLIENT_PROTOCOL  *Fdt;
  INT32                Node;
  EFI_STATUS           Status;

  Status = gBS->LocateProtocol (&gFdtClientProtocolGuid, NULL, (VOID **)&Fdt);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  // SC7180 has no PL011; QEMU virt always does.
  if (!EFI_ERROR (Fdt->FindCompatibleNode (Fdt, "arm,pl011", &Node))) {
    return EFI_UNSUPPORTED;
  }

  Status = gBS->InstallMultipleProtocolInterfaces (
                  &ImageHandle,
                  &gEdkiiSdMmcOverrideProtocolGuid,
                  &mOverride,
                  NULL
                  );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  // One missing controller must not take the other one away.
  for (UINTN Index = 0; Index < ARRAY_SIZE (mControllers); Index++) {
    Status = RegisterController (&mControllers[Index]);
    DEBUG ((DEBUG_INFO, "%a: %a: %r\n", __func__, mControllers[Index].Name, Status));
  }

  return EFI_SUCCESS;
}
