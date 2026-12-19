/** @file
  Brightness of the panel, a PWM output of the ChromeOS EC.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#pragma once

#include <Uefi.h>

/**
  Set the brightness of the panel.

  The serial engine to the EC must still be set up the way coreboot and
  Depthcharge use it.

  @param[in] Percent  0 to 100.

  @retval EFI_SUCCESS       The EC has accepted the brightness.
  @retval EFI_TIMEOUT       The serial engine or the EC did not answer.
  @retval EFI_DEVICE_ERROR  The EC refused the command.
**/
EFI_STATUS
EcSetBacklight (
  IN UINTN  Percent
  );
