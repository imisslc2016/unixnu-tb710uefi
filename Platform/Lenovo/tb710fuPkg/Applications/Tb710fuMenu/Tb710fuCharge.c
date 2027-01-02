/** @file
  PMIC_RTR_ADSP_APPS GET requests. Same property layout as .470
  qti_battery_charger and UniXNU-tb710fu/package/Tb710fuPower/Tb710fuBattmgr.c.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/
#include "Tb710fuCharge.h"

#define BATT_OWNER 32778U
#define REQUEST    1U
#define BATT_GET   0x30U
#define USB_GET    0x32U

enum {
  Capacity, Online, Status, Adapter, UsbVoltage, UsbCurrent,
  BatteryPresent, BatteryVoltage, BatteryCurrent, FieldCount
};
STATIC CONST struct {
  UINT32 Opcode;
  UINT32 Property;
} Fields[FieldCount] = {
  { BATT_GET, 4 }, { USB_GET, 0 }, { BATT_GET, 0 }, { USB_GET, 7 },
  { USB_GET, 1 }, { USB_GET, 3 }, { BATT_GET, 2 }, { BATT_GET, 7 }, { BATT_GET, 9 }
};

STATIC
UINT32
Word (CONST UINT8 *Data)
{
  return Data[0] | ((UINT32)Data[1] << 8) | ((UINT32)Data[2] << 16) | ((UINT32)Data[3] << 24);
}

STATIC
VOID
Advance (TB_CHARGE_STATE *State)
{
  State->Pending = FALSE;
  State->Field = (State->Field + 1) % FieldCount;
  // Query optional measurements only while online. Battery power is a
  // separate, labelled fallback for PD sources reporting zero input current.
  if (((State->Field == UsbVoltage) && !State->Measure) ||
      ((State->Field == BatteryPresent) &&
       ((State->PowerSource == TbPowerUsb) || (State->Status != 1) ||
        (State->Now - State->StatusAt > 2000U))) ||
      ((State->Field == BatteryVoltage) && !State->BatteryPresent)) {
    State->Field = Capacity;
  }
  State->Next = State->Now + ((State->Field == Capacity) ? 500 : 0);
}

STATIC
VOID
Reject (TB_CHARGE_STATE *State)
{
  if (State->Field == Online) {
    if ((State->Probe == TbUsbWaiting) || (State->Probe == TbUsbRequested)) {
      State->Probe = TbUsbFailed;
    }
    State->OfflineCount = 0;
    State->Measure = FALSE;
  }
  if ((State->Field == Online) || (State->Field >= UsbVoltage)) {
    State->Microvolts = 0;
    State->BatteryPresent = FALSE;
    if ((State->Field == UsbVoltage) || (State->Field == UsbCurrent)) {
      // A firmware error or timeout is also a missing USB measurement.
      // Advance to the bounded battery fallback without pairing stale data.
      if (State->PowerSource == TbPowerUsb) {
        State->PowerSource = TbPowerUnknown;
      }
      State->Field = UsbCurrent;
    } else {
      State->PowerSource = TbPowerUnknown;
      if (State->Field >= BatteryPresent) {
        State->Field = FieldCount - 1;
      }
    }
  }
  Advance (State);
}

STATIC
UINT32
ReplyTimeout (CONST TB_CHARGE_STATE *State)
{
  return State->Field >= UsbVoltage ? 400U : 2000U;
}

// A reconnected channel must begin a new measurement pair. Retain only
// the short-lived capacity cache, never power or unplug confirmation.
VOID
TbGaugeLinkDown (TB_CHARGE_STATE *State)
{
  State->LinkCapacity = FALSE;
  State->Probe = TbUsbFailed;
  State->Pending = FALSE;
  State->Field = Capacity;
  State->OfflineCount = 0;
  State->Online = FALSE;
  State->Status = 0;
  State->Adapter = 0;
  State->Measure = FALSE;
  State->BatteryPresent = FALSE;
  State->Microvolts = 0;
  State->PowerSource = TbPowerUnknown;
}

BOOLEAN
TbGaugeRequest (TB_CHARGE_STATE *State, UINT32 Request[6])
{
  if (State->Pending) {
    if (State->Now - State->Sent < ReplyTimeout (State)) {
      return FALSE;
    }
    Reject (State);
  }
  // Finish the in-flight request before taking priority over background
  // measurements. Online resets both sides of any interrupted power pair.
  if (State->Probe == TbUsbRequested) {
    State->Field = Online;
    State->Next = State->Now;
    State->Probe = TbUsbWaiting;
  }
  if ((INT32)(State->Now - State->Next) < 0) {
    return FALSE;
  }
  Request[0] = BATT_OWNER;
  Request[1] = REQUEST;
  Request[2] = Fields[State->Field].Opcode;
  Request[3] = 0;
  Request[4] = Fields[State->Field].Property;
  Request[5] = 0;
  return TRUE;
}

// Both values come from adjacent NOW properties of the same device.
// Never multiply a negotiated limit by a measured voltage.
STATIC
VOID
RecordPower (TB_CHARGE_STATE *State, UINT32 Current, TB_POWER_SOURCE Source)
{
  if (State->Measure && (State->Microvolts != 0) && (Current > 0) &&
      (Current <= 12000000U) && (State->Now - State->VoltageAt <= 500U) &&
      (State->Now - State->OnlineAt <= 2000U)) {
    State->PowerSource = Source;
    State->PowerTenths = (UINT32)(((UINT64)State->Microvolts * Current + 50000000000ULL) /
                                    100000000000ULL);
    State->PowerAt = State->Now;
  } else if (State->PowerSource == Source) {
    State->PowerSource = TbPowerUnknown;
  }
  State->Microvolts = 0;
}

VOID
TbGaugeReply (TB_CHARGE_STATE *State, CONST UINT8 *Data, UINT32 Length)
{
  UINT32 Value;
  if (!State->Pending || (Data == NULL) || (Length < 24) ||
      (Word (Data) != BATT_OWNER) || (Word (Data + 4) != REQUEST) ||
      (Word (Data + 8) != Fields[State->Field].Opcode) ||
      (Word (Data + 12) != Fields[State->Field].Property)) {
    return;
  }
  Value = Word (Data + 16);
  if ((Word (Data + 20) != 0) || (State->Now - State->Sent >= ReplyTimeout (State))) {
    Reject (State);
    return;
  }
  switch (State->Field) {
    case Capacity:
      // Hundredths of one percent. Never turn an invalid sentinel into 0 or 100.
      if (Value <= 10000U) {
        State->HaveCapacity = TRUE;
        State->LinkCapacity = TRUE;
        State->Percent = (Value + 50U) / 100U;
        State->CapacityAt = State->Now;
      }
      break;
    case Online:
      State->Measure = (Value == 1) || (Value == 2);
      if (State->Probe == TbUsbWaiting) {
        State->Probe = State->Measure ? TbUsbPresent : TbUsbFailed;
      }
      State->Microvolts = 0;
      State->BatteryPresent = FALSE;
      if (!State->Measure) {
        State->PowerSource = TbPowerUnknown;
      }
      if (Value > 2) {
        State->OfflineCount = 0;
        break;
      }
      if (Value != 0) {
        State->EverOnline = TRUE;
        State->OfflineCount = 0;
      } else if (State->EverOnline) {
        if ((State->OfflineCount == 0) || (State->Now - State->OnlineAt > 2500)) {
          State->OfflineAt = State->Now;
          State->OfflineCount = 0;
        }
        State->OfflineCount++;
        State->Adapter = 0;
      }
      State->Online = Value != 0;
      State->OnlineAt = State->Now;
      break;
    case Status:
      if ((Value != 1) && (State->PowerSource == TbPowerBattery)) {
        State->PowerSource = TbPowerUnknown;
      }
      if (Value <= 4) {
        State->Status = Value;
        State->StatusAt = State->Now;
      }
      break;
    case Adapter:
      if (State->Adapter != Value) {
        State->PowerSource = TbPowerUnknown;
      }
      State->Adapter = Value;
      State->AdapterAt = State->Now;
      break;
    case UsbVoltage:
      State->Microvolts = ((Value >= 4000000U) && (Value <= 22000000U)) ? Value : 0;
      State->VoltageAt = State->Now;
      break;
    case UsbCurrent:
      RecordPower (State, Value, TbPowerUsb);
      break;
    case BatteryPresent:
      State->BatteryPresent = Value == 1;
      if (!State->BatteryPresent) {
        State->PowerSource = TbPowerUnknown;
      }
      break;
    case BatteryVoltage:
      State->Microvolts = ((Value >= 2500000U) && (Value <= 10000000U)) ? Value : 0;
      State->VoltageAt = State->Now;
      break;
    case BatteryCurrent:
      // On .470 the battery's signed current is negative while charging.
      // Reject reverse flow and signed minimum without signed negation.
      RecordPower (State, ((INT32)Value < -1) ? 0U - Value : 0U, TbPowerBattery);
      break;
  }
  Advance (State);
}

VOID
TbGaugeView (CONST TB_CHARGE_STATE *State, UINT32 Now, TB_CHARGE_VIEW *View)
{
  BOOLEAN OnlineNow = State->Online && (Now - State->OnlineAt <= 5000);
  BOOLEAN Fresh = Now - State->StatusAt <= 5000;
  View->Percent = (State->HaveCapacity && (Now - State->CapacityAt <= 15000)) ?
                  State->Percent : TB_CHARGE_UNKNOWN;
  View->Charging = OnlineNow && Fresh && (State->Status == 1);
  View->Full = OnlineNow && Fresh && (State->Status == 4);
  View->PowerSource = (OnlineNow && State->Measure && (Now - State->PowerAt <= 2500U) &&
                       ((State->PowerSource == TbPowerUsb) || View->Charging)) ?
                      State->PowerSource : TbPowerUnknown;
  View->PowerTenths = (View->PowerSource != TbPowerUnknown) ? State->PowerTenths : 0;
  // POWER_SUPPLY_USB_TYPE_PD, PD_DRP or PD_PPS. A high cell voltage alone
  // does not establish a PD contract, and USB online is not charging current.
  View->Pd = OnlineNow && (Now - State->AdapterAt <= 5000) &&
             (State->Adapter >= 6) && (State->Adapter <= 8);
  View->Unplugged = State->EverOnline && !State->Online && (State->OfflineCount >= 3) &&
                    (Now - State->OfflineAt >= 4000) && (Now - State->OnlineAt <= 1000) &&
                    (!Fresh || (State->Status != 1));
}
