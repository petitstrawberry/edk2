/** @file
  The handoffs known to TrogdorHandoffLib.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef HANDOFF_INTERNAL_H_
#define HANDOFF_INTERNAL_H_

#include <Library/TrogdorHandoffLib.h>

typedef struct {
  CONST CHAR8    *Name;
  // Whether this handoff was used. Called once, before anything else.
  BOOLEAN        (*Probe)(VOID);
  EFI_STATUS     (*GetScanout)(OUT TROGDOR_SCANOUT *Scanout);
  EFI_STATUS     (*GetMainboard)(OUT TROGDOR_MAINBOARD *Mainboard);
  UINT64         (*GetDramSize)(VOID);
  EFI_STATUS     (*GetRamRange)(IN UINTN Index, OUT EFI_PHYSICAL_ADDRESS *Base, OUT UINT64 *Size);
} TROGDOR_HANDOFF;

extern CONST TROGDOR_HANDOFF  gCorebootTableHandoff;
extern CONST TROGDOR_HANDOFF  gHomestarMarkerHandoff;

#endif
