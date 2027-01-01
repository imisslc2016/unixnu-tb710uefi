/** @file
  Read-only .470 battery and USB telemetry, shared with the charger UI.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/
#ifndef TB710FU_CHARGE_H
#define TB710FU_CHARGE_H

#ifndef TB710FU_HOST_PREVIEW
#include <Uefi.h>
#endif

#define TB_CHARGE_UNKNOWN  101U

// Request a new Online property *after* the visible countdown. Never use
// the display cache or a response to a request already in flight as proof.
typedef enum {
  TbUsbIdle,
  TbUsbRequested,
  TbUsbWaiting,
  TbUsbPresent,
  TbUsbFailed
} TB_USB_PROBE;

typedef struct {
  BOOLEAN Descriptor;
  BOOLEAN Link;
  BOOLEAN Capacity;
  UINT32  DtbSmc;
  UINT32  DtbStatus;
  UINT32  DtbBusyRetries;
} TB_GAUGE_PROGRESS;

typedef enum {
  TbPowerUnknown,
  TbPowerUsb,
  TbPowerBattery
} TB_POWER_SOURCE;

typedef struct {
  UINT32  Percent;
  BOOLEAN Charging;
  BOOLEAN Pd;
  BOOLEAN Full;
  BOOLEAN Unplugged;
  TB_POWER_SOURCE PowerSource;
  UINT32  PowerTenths;  // tenths of a watt, valid only with a source
} TB_CHARGE_VIEW;

typedef struct {
  UINT32  Now;
  UINT32  Sent;
  UINT32  Next;
  UINT32  Field;
  BOOLEAN Pending;
  BOOLEAN HaveCapacity;
  BOOLEAN LinkCapacity;
  TB_USB_PROBE Probe;
  UINT32  Percent;
  UINT32  CapacityAt;
  UINT32  Status;
  UINT32  StatusAt;
  UINT32  Adapter;
  UINT32  AdapterAt;
  BOOLEAN EverOnline;
  BOOLEAN Online;
  UINT32  OnlineAt;
  UINT32  OfflineAt;
  UINT32  OfflineCount;
  BOOLEAN Measure;
  BOOLEAN BatteryPresent;
  UINT32  Microvolts;
  UINT32  VoltageAt;
  TB_POWER_SOURCE PowerSource;
  UINT32  PowerTenths;
  UINT32  PowerAt;
} TB_CHARGE_STATE;

VOID TbGaugeLinkDown (TB_CHARGE_STATE *State);
BOOLEAN TbGaugeRequest (TB_CHARGE_STATE *State, UINT32 Request[6]);
VOID TbGaugeReply (TB_CHARGE_STATE *State, CONST UINT8 *Data, UINT32 Length);
VOID TbGaugeView (CONST TB_CHARGE_STATE *State, UINT32 Now, TB_CHARGE_VIEW *View);
// A loader can be cancelled up to the first SoC write. Thereafter, only
// a confirmed stop (or a cold reset) permits OS handoff.
typedef enum {
  TbDspIdle,
  TbDspReading,
  TbDspUnavailable,
  TbDspWaiting,
  TbDspRunning,
  TbDspUnsafe,
  TbDspStopped
} TB_DSP_STAGE;

TB_DSP_STAGE TbChargeStage (VOID);
TB_GAUGE_PROGRESS TbChargeProgress (VOID);
TB_USB_PROBE TbChargeProbeUsb (BOOLEAN Begin);
BOOLEAN TbChargeStart (VOID);
CONST CHAR8 *TbChargeStop (VOID);  // NULL on clean handoff, else reset reason
VOID TbChargePoll (UINT32 Now, TB_CHARGE_VIEW *View);

#endif
