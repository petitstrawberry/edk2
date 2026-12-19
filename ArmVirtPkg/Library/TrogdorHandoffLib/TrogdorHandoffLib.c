/** @file
  Select the handoff that the previous firmware used and forward to it.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/DebugLib.h>
#include "HandoffInternal.h"

// In order of preference.
STATIC CONST TROGDOR_HANDOFF  *mHandoffs[] = {
  &gCorebootTableHandoff,
  &gHomestarMarkerHandoff,
};

// Each driver that links this library probes once for itself.
STATIC BOOLEAN                mProbed;
STATIC CONST TROGDOR_HANDOFF  *mActive;

STATIC
CONST TROGDOR_HANDOFF *
ActiveHandoff (
  VOID
  )
{
  UINTN  Index;

  if (!mProbed) {
    mProbed = TRUE;
    for (Index = 0; Index < ARRAY_SIZE (mHandoffs); Index++) {
      if (mHandoffs[Index]->Probe ()) {
        mActive = mHandoffs[Index];
        break;
      }
    }

    DEBUG ((DEBUG_INFO, "Trogdor handoff: %a\n", (mActive != NULL) ? mActive->Name : "none"));
  }

  return mActive;
}

EFI_STATUS
EFIAPI
TrogdorGetScanout (
  OUT TROGDOR_SCANOUT  *Scanout
  )
{
  CONST TROGDOR_HANDOFF  *Handoff = ActiveHandoff ();

  return (Handoff != NULL) ? Handoff->GetScanout (Scanout) : EFI_NOT_FOUND;
}

EFI_STATUS
EFIAPI
TrogdorGetMainboard (
  OUT TROGDOR_MAINBOARD  *Mainboard
  )
{
  CONST TROGDOR_HANDOFF  *Handoff = ActiveHandoff ();

  return (Handoff != NULL) ? Handoff->GetMainboard (Mainboard) : EFI_NOT_FOUND;
}

UINT64
EFIAPI
TrogdorGetDramSize (
  VOID
  )
{
  CONST TROGDOR_HANDOFF  *Handoff = ActiveHandoff ();

  return (Handoff != NULL) ? Handoff->GetDramSize () : 0;
}

EFI_STATUS
EFIAPI
TrogdorGetRamRange (
  IN  UINTN                 Index,
  OUT EFI_PHYSICAL_ADDRESS  *Base,
  OUT UINT64                *Size
  )
{
  CONST TROGDOR_HANDOFF  *Handoff = ActiveHandoff ();

  return (Handoff != NULL) ? Handoff->GetRamRange (Index, Base, Size) : EFI_NOT_FOUND;
}
