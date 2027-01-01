/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Compile together with Tb710fuCharge.c and QcomGlink.c using the Mu MdePkg
 * and MdePkg/Include/X64 headers and the Tb710fuMenu include directory. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#undef NULL
#include "Tb710fuCharge.h"
#include "QcomGlink.h"

static TB_CHARGE_STATE gauge;
static QcomGlink ap, dsp;
static UINT32 capacity = 700, online = 1, status = 1, adapter = 6;
static UINT32 seen;
static UINT32 usb_uv = 5000000, usb_ua = 1500000, batt_uv = 4000000;
static UINT32 batt_ua = (UINT32)-1000000, present = 1;
static int drop_current, bad_current, bad_voltage;
static void reply(void *context, QcomGlinkChannel *ch, const UINT8 *msg, UINT32 n)
{
    (void)context; (void)ch;
    TbGaugeReply(&gauge, msg, n);
}
static void pmic(void *context, QcomGlinkChannel *ch, const UINT8 *msg, UINT32 n)
{
    (void)context;
    UINT32 q[6], r[6];
    assert(n == 24);
    memcpy(q, msg, n);
    assert(q[0] == 32778 && q[1] == 1 && q[3] == 0 && q[5] == 0);
    assert(q[2] == 0x30 || q[2] == 0x32);
    memcpy(r, q, n);
    r[3] = q[4];
    if (q[2] == 0x30) {
        switch(q[4]){
        case 4: r[4]=capacity; break;
        case 0: r[4]=status; break;
        case 2: r[4]=present; break;
        case 7: r[4]=batt_uv; break;
        case 9: r[4]=batt_ua; break;
        default: assert(0);
        }
    } else {
        switch(q[4]){
        case 0: r[4]=online; break;
        case 7: r[4]=adapter; break;
        case 1: r[4]=usb_uv; r[5]=bad_voltage; break;
        case 3: if(drop_current) return; r[4]=usb_ua; r[5]=bad_current; break;
        default: assert(0);
        }
    }
    ++seen;
    assert(qcom_glink_send(&dsp, ch, r, sizeof r) == 0);
}
static QcomGlinkChannel *battery;
static TB_CHARGE_VIEW tick(UINT32 advance)
{
    TB_CHARGE_VIEW v;
    for (UINT32 i=0; i<advance; i+=50) {
        UINT32 request[6];
        gauge.Now += 50;
        assert(qcom_glink_poll(&dsp) >= 0);
        assert(qcom_glink_poll(&ap) >= 0);
        if (battery->up && TbGaugeRequest(&gauge, request) &&
            qcom_glink_send(&ap,battery,request,sizeof request)==0) {
            gauge.Sent = gauge.Now;
            gauge.Pending = TRUE;
        }
        assert(qcom_glink_poll(&ap) >= 0);
    }
    TbGaugeView(&gauge,gauge.Now,&v);
    return v;
}

static void check_live_probe(void)
{
    UINT32 q[6], capacity_reply[6]={32778,1,0x30,4,0,0};
    UINT32 online_reply[6]={32778,1,0x32,0,1,0};
    for(unsigned mode=0;mode<6;mode++){
        TB_CHARGE_STATE s={0};
        assert(TbGaugeRequest(&s,q) && q[2]==0x30 && q[4]==4);
        s.Pending=TRUE;
        TbGaugeReply(&s,(const UINT8*)capacity_reply,sizeof capacity_reply);
        assert(s.LinkCapacity && s.HaveCapacity && s.Percent==0);
        assert(TbGaugeRequest(&s,q) && q[2]==0x32 && q[4]==0);
        s.Pending=TRUE;
        s.Probe=TbUsbRequested;
        s.Now=25;
        assert(!TbGaugeRequest(&s,q));
        online_reply[4]=1;online_reply[5]=0;
        TbGaugeReply(&s,(const UINT8*)online_reply,sizeof online_reply);
        assert(s.Online && s.Probe==TbUsbRequested);
        assert(TbGaugeRequest(&s,q) && q[2]==0x32 && q[4]==0 && s.Probe==TbUsbWaiting);
        s.Pending=TRUE;s.Sent=s.Now;
        online_reply[4]=(mode<4)?mode:1;online_reply[5]=mode==4;
        s.Now+=mode==5?2000:10;
        TbGaugeReply(&s,(const UINT8*)online_reply,sizeof online_reply);
        assert(s.Probe==((mode==1||mode==2)?TbUsbPresent:TbUsbFailed));
        TbGaugeLinkDown(&s);
        assert(!s.LinkCapacity && s.HaveCapacity && s.Probe==TbUsbFailed && !s.Online);
    }
    TB_CHARGE_STATE s={0};
    assert(TbGaugeRequest(&s,q));
    s.Pending=TRUE;
    capacity_reply[4]=10001;
    TbGaugeReply(&s,(const UINT8*)capacity_reply,sizeof capacity_reply);
    assert(!s.HaveCapacity && !s.LinkCapacity);
    s.Now=1;assert(TbGaugeRequest(&s,q) && q[2]==0x32);
    s.Pending=TRUE;s.Sent=1;s.Now=2001;s.Probe=TbUsbRequested;
    (void)TbGaugeRequest(&s,q);
    assert(s.Probe==TbUsbFailed);
}

int main(void)
{
    check_live_probe();
    static UINT32 index[4];
    static UINT8 tx[512], rx[512], apStorage[4][560], dspStorage[4][560];
    QcomGlinkFifo out={&index[1],&index[0],tx,sizeof tx};
    QcomGlinkFifo in={&index[3],&index[2],rx,sizeof rx};
    QcomGlinkClient requester={0,reply}, responder={0,pmic};
    qcom_glink_init(&ap,out,in,0,0);
    qcom_glink_init(&dsp,in,out,0,0);
    const char *name="PMIC_RTR_ADSP_APPS";
    battery=qcom_glink_channel(&ap,name,560,4,&apStorage[0][0],&requester,0,0);
    assert(battery && qcom_glink_channel(&dsp,name,560,4,&dspStorage[0][0],&responder,0,1));
    TB_CHARGE_VIEW v=tick(0);
    assert(v.Percent==TB_CHARGE_UNKNOWN && !v.Charging && !v.Pd && !v.Unplugged);
    v=tick(1800);
    assert(seen>=4 && v.Percent==7 && v.Charging && v.Pd && !v.Unplugged);
    assert(v.PowerSource==TbPowerUsb && v.PowerTenths==75);
    gauge.Pending=TRUE;gauge.Microvolts=5000000;gauge.OfflineCount=3;
    TbGaugeLinkDown(&gauge);
    TbGaugeView(&gauge,gauge.Now,&v);
    assert(!gauge.Pending && !gauge.Microvolts && !gauge.OfflineCount && !gauge.Field);
    assert(v.PowerSource==TbPowerUnknown && !v.Pd && !v.Charging && !v.Unplugged && v.Percent==7);
    usb_uv=9000000;usb_ua=2250000;
    v=tick(1500);
    assert(v.PowerSource==TbPowerUsb && v.PowerTenths==203);
    TbGaugeView(&gauge,gauge.PowerAt+2501,&v);
    assert(v.PowerSource==TbPowerUnknown && !v.PowerTenths);
    usb_ua=0;
    v=tick(2000);
    assert(v.PowerSource==TbPowerBattery && v.PowerTenths==40 && v.Pd);
    usb_ua=1500000;bad_voltage=1;
    assert(tick(2500).PowerSource==TbPowerBattery);
    bad_voltage=0;bad_current=1;
    assert(tick(2500).PowerSource==TbPowerBattery);
    bad_current=0;drop_current=1;
    assert(tick(3000).PowerSource==TbPowerBattery);
    drop_current=0;usb_ua=0;batt_ua=0xffffffff;
    assert(tick(2000).PowerSource==TbPowerUnknown);
    batt_ua=1200000;
    assert(tick(2000).PowerSource==TbPowerUnknown);
    batt_ua=0x80000000;
    assert(tick(2000).PowerSource==TbPowerUnknown);
    batt_ua=(UINT32)-2450000;
    v=tick(2000);
    assert(v.PowerSource==TbPowerBattery && v.PowerTenths==98);
    present=0;
    assert(tick(2000).PowerSource==TbPowerUnknown);
    status=4;present=1;
    assert(tick(2000).PowerSource==TbPowerUnknown);
    usb_ua=0xffffffff;assert(tick(2000).PowerSource==TbPowerUnknown);
    usb_ua=0x7fffffff;assert(tick(2000).PowerSource==TbPowerUnknown);
    usb_ua=2000000;usb_uv=0xffffffff;
    assert(tick(2000).PowerSource==TbPowerUnknown);
    usb_uv=5000000;
    v=tick(2000);
    assert(v.PowerSource==TbPowerUsb && v.PowerTenths==100 && v.Full);
    bad_current=1;assert(tick(2000).PowerSource==TbPowerUnknown);
    bad_current=0;drop_current=1;
    v=tick(4000);
    assert(v.PowerSource==TbPowerUnknown && !v.Unplugged && v.Pd && v.Percent==7);
    drop_current=0;status=1;
    capacity=749;adapter=1;
    v=tick(1500);
    assert(v.Percent==7 && v.Charging && !v.Pd);
    capacity=750;
    assert(tick(1200).Percent==8);
    capacity=0xffffffff;
    assert(tick(1500).Percent==8);
    assert(tick(16000).Percent==TB_CHARGE_UNKNOWN);
    capacity=0;
    assert(tick(1500).Percent==0);
    capacity=10000; status=4; adapter=8;
    v=tick(1500);
    assert(v.Percent==100 && v.Full && !v.Charging && v.Pd && !v.Unplugged);
    online=0;status=2;
    v=tick(3500);
    assert(!v.Unplugged && !v.Pd && !v.Charging);
    assert(v.PowerSource==TbPowerUnknown && !v.PowerTenths);
    online=1;
    assert(!tick(1500).Unplugged);
    online=0;
    assert(tick(5500).Unplugged);
    assert(seen>100);
    memset(&gauge,0,sizeof(gauge));
    assert(!tick(7500).Unplugged); /* firmware still starting up */
    memset(&gauge,0,sizeof(gauge));
    UINT32 q[6], r[6]={32778,1,0x30,4,700,0};
    assert(TbGaugeRequest(&gauge,q));
    gauge.Pending=TRUE;
    TbGaugeReply(&gauge,(UINT8*)r,23);
    assert(gauge.Pending && !gauge.HaveCapacity);
    r[3]=5;
    TbGaugeReply(&gauge,(UINT8*)r,24);
    assert(gauge.Pending && !gauge.HaveCapacity);
    r[3]=4; r[5]=1;
    TbGaugeReply(&gauge,(UINT8*)r,24);
    assert(!gauge.Pending && !gauge.HaveCapacity);
    gauge.Pending=TRUE;gauge.Now=2200;
    assert(TbGaugeRequest(&gauge,q) && !gauge.Pending && q[2]==0x30 && q[4]==0);
    printf("PASS %u simulated GLINK replies, 7%% gauge, PD, USB and battery power, unplug, stale data\n",seen);
}
