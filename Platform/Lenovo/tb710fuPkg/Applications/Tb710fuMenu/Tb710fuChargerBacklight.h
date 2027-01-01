/** @file
  TB710FU off-mode backlight control for the ESP menu.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/
#ifndef TB710FU_CHARGER_BACKLIGHT_H
#define TB710FU_CHARGER_BACKLIGHT_H

#include <Library/Tb710fuI2cLib.h>
#include <Protocol/Tb710fuPanelPower.h>

// The board has two SY7758 controllers at the same address, on different
// buses. The installed panel protocol controls only the I2C6 master.
#define TB_BL_MASTER     0x00A98000U  // I2C6, GPIO56/57
#define TB_BL_FOLLOWER   0x00A88000U  // I2C2, GPIO40/41
#define TB_BL_ADDRESS    0x2EU
#define TB_BL_ID         0x63U
#define TB_BL_ON         1400U

typedef enum {
  TbBlVerified,     // both brightness registers read back on both buses
  TbBlUnavailable,  // could not verify the pair before blanking
  TbBlRestored,     // a failed blank was rolled back
  TbBlFailed        // could not verify wake or recovery
} TB_BL_RESULT;

STATIC
EFI_STATUS
TbBlRead (
  IN  UINTN   Base,
  OUT UINT16  *Level
  )
{
  UINT8  Id;
  UINT8  Low;
  UINT8  High;

  // The library keeps one active bus per image. Select it for each probe.
  if (EFI_ERROR (Tb710fuI2cInitialize (Base, 100000U)) ||
      EFI_ERROR (Tb710fuI2cReadRegister (Base, TB_BL_ADDRESS, 0x03U, &Id))) {
    return EFI_DEVICE_ERROR;
  }
  if (Id != TB_BL_ID) {
    return EFI_UNSUPPORTED;
  }
  if (EFI_ERROR (Tb710fuI2cReadRegister (Base, TB_BL_ADDRESS, 0x10U, &Low)) ||
      EFI_ERROR (Tb710fuI2cReadRegister (Base, TB_BL_ADDRESS, 0x11U, &High))) {
    return EFI_DEVICE_ERROR;
  }
  *Level = (UINT16)(Low | ((High & 0x0FU) << 8));
  return EFI_SUCCESS;
}

STATIC
BOOLEAN
TbBlApply (
  IN TB710FU_PANEL_POWER_PROTOCOL  *Panel OPTIONAL,
  IN UINTN                         Base,
  IN UINT16                        Level
  )
{
  EFI_STATUS                Status;
  TB710FU_PANEL_POWER_INFO  Info = { 0 };
  UINTN                     Attempt;
  UINT16                    Readback;

  for (Attempt = 0; Attempt < 2; Attempt++) {
    Status = TbBlRead (Base, &Readback);
    if (Status == EFI_UNSUPPORTED) {
      return FALSE;
    }
    // A verified legacy master is a fallback if direct access fails.
    // An explicit ID mismatch above always takes precedence.
    if ((Attempt != 0) && (Base == TB_BL_MASTER) && (Panel != NULL) &&
        (Panel->GetInfo != NULL) && (Panel->SetBrightness != NULL) &&
        !EFI_ERROR (Panel->GetInfo (Panel, &Info)) &&
        Info.BacklightPresent && (Info.BacklightId == TB_BL_ID)) {
      Status = Panel->SetBrightness (Panel, Level);
    } else if (!EFI_ERROR (Status)) {
      // Match the panel driver's low-then-high order. Never touch bias or OTP.
      Status = Tb710fuI2cWriteRegister (Base, TB_BL_ADDRESS, 0x10U, (UINT8)Level);
      if (!EFI_ERROR (Status)) {
        Status = Tb710fuI2cWriteRegister (Base, TB_BL_ADDRESS, 0x11U, (UINT8)(Level >> 8));
      }
    }
    if (!EFI_ERROR (Status)) {
      Status = TbBlRead (Base, &Readback);
      if (Status == EFI_UNSUPPORTED) {
        return FALSE;
      }
      if (!EFI_ERROR (Status) && (Readback == Level)) {
        return TRUE;
      }
    }
  }
  return FALSE;
}

STATIC
TB_BL_RESULT
TbChargeBacklight (
  IN TB710FU_PANEL_POWER_PROTOCOL  *Panel OPTIONAL,
  IN BOOLEAN                       On
  )
{
  BOOLEAN  Master;
  BOOLEAN  Follower;
  UINT16   OldMaster;
  UINT16   OldFollower;

  if (On) {
    // Always try both on wake, including immediately before a cold reset.
    Master   = TbBlApply (Panel, TB_BL_MASTER, TB_BL_ON);
    Follower = TbBlApply (NULL, TB_BL_FOLLOWER, TB_BL_ON);
    return (Master && Follower) ? TbBlVerified : TbBlFailed;
  }
  if (EFI_ERROR (TbBlRead (TB_BL_MASTER, &OldMaster)) ||
      EFI_ERROR (TbBlRead (TB_BL_FOLLOWER, &OldFollower)) ||
      (OldMaster > 4080U) || (OldFollower > 4080U)) {
    return TbBlUnavailable;
  }
  if ((OldMaster == 0) && (OldFollower == 0)) {
    return TbBlVerified;
  }
  Master = TbBlApply (Panel, TB_BL_MASTER, 0);
  if (Master && TbBlApply (NULL, TB_BL_FOLLOWER, 0)) {
    return TbBlVerified;
  }
  // A failed write can leave one byte changed. Restore every side touched.
  Follower = !Master || TbBlApply (NULL, TB_BL_FOLLOWER, OldFollower);
  Master   = TbBlApply (Panel, TB_BL_MASTER, OldMaster);
  return (Master && Follower) ? TbBlRestored : TbBlFailed;
}

#endif
