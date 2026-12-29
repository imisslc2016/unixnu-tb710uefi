/** @file
  Shared PM8550B ADC5 conversion. The menu can sample USB voltage using
  the same ADC channel as the existing battery DXE on the installed FD.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/
#ifndef TB710FU_ADC5_H
#define TB710FU_ADC5_H

#include <Library/PcdLib.h>
#include <Library/TimerLib.h>
#include <Library/Tb710fuPmicLib.h>

//
// PM8550B ADC5 Gen3（SID 7，SDAM0 @ 0x9000）
// 通道号见 dt-bindings/iio/qcom,spmi-adc5-gen3-pm8550b.h
//
#define ADC5_HS                  0x45U
#define ADC5_HS_READY            0x01U
#define ADC5_STATUS1             0x46U
#define ADC5_STATUS1_EOC         BIT0
#define ADC5_SID_REG             0x4FU
#define ADC5_CONFIG_LEN          7U
#define ADC5_CONV_REQ            0xE5U
#define ADC5_CONV_REQ_BIT        BIT0
#define ADC5_DATA0               0x5CU
#define ADC5_EOC_CLR             0x4BU
#define ADC5_USB_SNS_V_16        0x11U   /* PM8550B USB sense /16 (SCALE_HW_CALIB_DEFAULT) */

/**
  触发一次 ADC5 Gen3 转换并读原始码。

  时序参考 Linux qcom-spmi-adc5-gen3.c：等 HS ready -> 写 7 字节配置
  -> 写 CONV_REQ -> 轮询 STATUS1.EOC -> 读 DATA0/1 -> 清 EOC。
**/
STATIC
EFI_STATUS
Adc5ReadChannelAt (
  IN  UINT8   SdamSid,
  IN  UINT16  Base,
  IN  UINT8   TargetSid,
  IN  UINT8   Channel,
  IN  BOOLEAN Fresh,
  OUT UINT16  *Code
  )
{
  EFI_STATUS  Status;
  UINT8       Config[ADC5_CONFIG_LEN];
  UINT8       Value;
  UINTN       Index;
  UINTN       Poll;
  UINTN       Pass;
  UINT16      Sample;

  // 1. 等 handshake ready（PMK8550 SDAM @ 0x9000/0x9100）
  for (Poll = 0; Poll < 150; Poll++) {
    Status = Tb710fuPmicRead8 (SdamSid, (UINT16)(Base + ADC5_HS), &Value);
    if (Fresh && EFI_ERROR (Status)) {
      return Status;
    }
    if (!EFI_ERROR (Status) && (Value == ADC5_HS_READY)) {
      break;
    }
    MicroSecondDelay (100);
  }
  if (Poll == 150) {
    return EFI_TIMEOUT;
  }

  // The ESP charger must see a new completion. A stale EOC or an
  // unreadable ADC is not evidence that a cable is still attached.
  if (Fresh) {
    Status = Tb710fuPmicRead8 (SdamSid, (UINT16)(Base + ADC5_STATUS1), &Value);
    if (EFI_ERROR (Status) || ((Value & ADC5_STATUS1_EOC) != 0)) {
      return EFI_NOT_READY;
    }
  }

  // 2. 读回现有配置，保留校准/抽取/平均参数，只改目标 PMIC SID、请求位、定时器、通道
  for (Index = 0; Index < ADC5_CONFIG_LEN; Index++) {
    Status = Tb710fuPmicRead8 (SdamSid, (UINT16)(Base + ADC5_SID_REG + Index), &Config[Index]);
    if (EFI_ERROR (Status)) {
      return Status;
    }
  }
  Config[0] = TargetSid & 0x0F;          // 被采样通道所属 PMIC SID（PM8550B = 7）
  Config[1] = 0x80;                      // CHAN_CONV_REQ
  Config[2] = 0x01;                      // TIME_IMMEDIATE
  Config[5] = Channel;                   // ADC_CH_SEL_CTL
  if ((Config[3] & 0x30) == 0) {
    Config[3] |= 0x08;                   // 默认 840us 抽取（若原值为 0）
  }
  Config[4] |= 0x80;                     // FAST_AVG enable
  Config[6] &= 0x0F;

  // 3. 写配置（SPMI 单次最多 4 字节，分两段）
  Status = Tb710fuPmicWrite16 (SdamSid, (UINT16)(Base + ADC5_SID_REG), (UINT16)(Config[0] | (Config[1] << 8)));
  if (EFI_ERROR (Status)) {
    return Status;
  }
  Status = Tb710fuPmicWrite16 (SdamSid, (UINT16)(Base + ADC5_SID_REG + 2), (UINT16)(Config[2] | (Config[3] << 8)));
  if (EFI_ERROR (Status)) {
    return Status;
  }
  Status = Tb710fuPmicWrite16 (SdamSid, (UINT16)(Base + ADC5_SID_REG + 4), (UINT16)(Config[4] | (Config[5] << 8)));
  if (EFI_ERROR (Status)) {
    return Status;
  }
  Status = Tb710fuPmicWrite8 (SdamSid, (UINT16)(Base + ADC5_SID_REG + 6), Config[6]);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  // The first sample after a mux change can still belong to the previous
  // channel. For a boot decision discard it, prove that EOC has fallen and
  // issue a separate request on the same channel. The DXE keeps one pass.
  for (Pass = 0; Pass < (Fresh ? 2U : 1U); Pass++) {
    Status = Tb710fuPmicWrite8 (SdamSid, (UINT16)(Base + ADC5_CONV_REQ), ADC5_CONV_REQ_BIT);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    for (Poll = 0; Poll < 500; Poll++) {
      Status = Tb710fuPmicRead8 (SdamSid, (UINT16)(Base + ADC5_STATUS1), &Value);
      if (Fresh && EFI_ERROR (Status)) {
        return Status;
      }
      if (!EFI_ERROR (Status) && ((Value & ADC5_STATUS1_EOC) != 0)) {
        break;
      }
      MicroSecondDelay (1000);
    }
    if (Poll == 500) {
      return EFI_TIMEOUT;
    }
    Status = Tb710fuPmicRead16 (SdamSid, (UINT16)(Base + ADC5_DATA0), &Sample);
    if (EFI_ERROR (Status)) {
      return Status;
    }
    Status = Tb710fuPmicWrite8 (SdamSid, (UINT16)(Base + ADC5_EOC_CLR), ADC5_STATUS1_EOC);
    if (!Fresh) {
      break;
    }
    if (EFI_ERROR (Status)) {
      return Status;
    }
    for (Poll = 0; Poll < 100; Poll++) {
      Status = Tb710fuPmicRead8 (SdamSid, (UINT16)(Base + ADC5_STATUS1), &Value);
      if (EFI_ERROR (Status)) {
        return Status;
      }
      if ((Value & ADC5_STATUS1_EOC) == 0) {
        break;
      }
      MicroSecondDelay (100);
    }
    if (Poll == 100) {
      return EFI_TIMEOUT;
    }
  }
  *Code = Sample;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
Adc5ReadChannel (
  IN  UINT8   Channel,
  IN  BOOLEAN Fresh,
  OUT UINT16  *Code
  )
{
  EFI_STATUS  Status;
  UINT8       SdamSid;
  UINT8       TargetSid;
  UINT16      Base;

  SdamSid   = (UINT8)PcdGet8 (PcdAdc5Sid);
  TargetSid = (UINT8)PcdGet8 (PcdPmicChargerSid);
  Base      = (UINT16)PcdGet16 (PcdAdc5Base);

  Status = Adc5ReadChannelAt (SdamSid, Base, TargetSid, Channel, Fresh, Code);
  if (EFI_ERROR (Status) && (Base == 0x9000U)) {
    Status = Adc5ReadChannelAt (SdamSid, 0x9100U, TargetSid, Channel, Fresh, Code);
  }
  return Status;
}

/** ADC5 Gen3 code -> microvolts, per qcom_vadc_scale_hw_calib_current():
 *  vref = 1875 mV, full_scale_code_volt = 0x70E4 (28900).
**/
STATIC
UINT32
AdcCodeToMicrovolts (
  IN UINT16  Raw
  )
{
  return (UINT32)(((UINT64)Raw * 1875000ULL) / 0x70E4ULL);
}

#endif
