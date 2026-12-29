/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Host test with MdePkg/Include, MdePkg/Include/X64 and tb710fuPkg/Include. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#undef NULL
#include <Uefi.h>
#define _PCD_GET_MODE_8_PcdAdc5Sid 0
#define _PCD_GET_MODE_8_PcdPmicChargerSid 7
#define _PCD_GET_MODE_16_PcdAdc5Base 0x9000
#include <Library/Tb710fuAdc5.h>

enum fault {
    GOOD, STALE_EOC, NOT_READY, NO_ACCESS, STATUS_IO, NO_EOC, BAD_READ, BAD_CLEAR,
    LATE_CLEAR, STUCK_CLEAR, SECOND_TRIGGER, SECOND_TIMEOUT, SECOND_READ, LAST_CLEAR
};
static enum fault fault;
static unsigned writes, waited;
static int fallback, strict;
static UINT16 first, second;
struct adc {
    unsigned configured, triggered, reads, clears, delay;
    int low_seen;
    UINT8 config[7];
};
static struct adc banks[2];

static struct adc *bank(UINT8 sid, UINT16 addr) {
    assert(sid==0 && ((addr>>8)==0x90 || (addr>>8)==0x91));
    return &banks[(addr>>8)-0x90];
}
static enum fault state(struct adc *b) {
    return fallback && b==banks+1 ? GOOD : fault;
}
UINTN EFIAPI MicroSecondDelay(UINTN us) {
    waited+=(unsigned)us;
    return us;
}
EFI_STATUS EFIAPI Tb710fuPmicRead8(UINT8 sid,UINT16 addr,UINT8 *value) {
    struct adc *b=bank(sid,addr);
    enum fault f=state(b);
    if (f==NO_ACCESS) return EFI_ACCESS_DENIED;
    switch (addr & 255) {
    case ADC5_HS: *value=(f!=NOT_READY);break;
    case ADC5_STATUS1:
        if (f==STATUS_IO && b->triggered) return EFI_DEVICE_ERROR;
        if (f==STALE_EOC || (f==STUCK_CLEAR && b->clears)) {
            *value=1;
        } else if (b->delay) {
            --b->delay;
            *value=1;
        } else if (b->triggered>b->clears) {
            *value=(f!=NO_EOC && !(f==SECOND_TIMEOUT && b->triggered==2));
        } else {
            *value=0;
            b->low_seen=1;
        }
        break;
    default:
        assert((addr&255)>=ADC5_SID_REG && (addr&255)<ADC5_SID_REG+7);
        *value=0;
    }
    return EFI_SUCCESS;
}
EFI_STATUS EFIAPI Tb710fuPmicWrite16(UINT8 sid,UINT16 addr,UINT16 value) {
    struct adc *b=bank(sid,addr);
    unsigned ix=(addr&255)-ADC5_SID_REG;
    assert(!b->triggered && (ix==0 || ix==2 || ix==4));
    b->config[ix]=value&255;
    b->config[ix+1]=value>>8;
    ++writes;
    return EFI_SUCCESS;
}
EFI_STATUS EFIAPI Tb710fuPmicWrite8(UINT8 sid,UINT16 addr,UINT8 value) {
    struct adc *b=bank(sid,addr);
    enum fault f=state(b);
    ++writes;
    switch(addr&255) {
    case ADC5_SID_REG+6:
        assert(!b->triggered && !b->configured);
        b->config[6]=value;
        b->configured=1;
        break;
    case ADC5_CONV_REQ:
        assert(b->configured && value==1 && b->config[0]==7 && b->config[1]==0x80 &&
               b->config[2]==1 && b->config[5]==ADC5_USB_SNS_V_16);
        assert(b->clears==b->triggered && (!strict || b->low_seen));
        assert(b->triggered<2);
        if (f==SECOND_TRIGGER && b->triggered==1) return EFI_DEVICE_ERROR;
        b->low_seen=0;
        ++b->triggered;
        break;
    case ADC5_EOC_CLR:
        assert(value==1 && b->reads==b->triggered && b->triggered>b->clears);
        if (f==BAD_CLEAR || (f==LAST_CLEAR && b->triggered==2)) return EFI_DEVICE_ERROR;
        ++b->clears;
        b->delay=(f==LATE_CLEAR)?3:0;
        break;
    default: assert(0);
    }
    return EFI_SUCCESS;
}
EFI_STATUS EFIAPI Tb710fuPmicRead16(UINT8 sid,UINT16 addr,UINT16 *value) {
    struct adc *b=bank(sid,addr);
    enum fault f=state(b);
    assert((addr&255)==ADC5_DATA0 && b->triggered==b->reads+1);
    if(f==BAD_READ || (f==SECOND_READ && b->triggered==2)) return EFI_DEVICE_ERROR;
    ++b->reads;
    *value=(b->reads==1)?first:second;
    return EFI_SUCCESS;
}
static EFI_STATUS sample(enum fault wanted,int retry,int fresh,UINT16 a,UINT16 b) {
    UINT16 code=0xffff;
    fault=wanted;
    memset(banks,0,sizeof banks);
    writes=waited=0;
    fallback=retry;
    strict=fresh;
    first=a;
    second=b;
    EFI_STATUS rc=Adc5ReadChannel(ADC5_USB_SNS_V_16,fresh,&code);
    if(EFI_ERROR(rc)) {
        assert(code==0xffff);
    } else {
        struct adc *used=&banks[retry];
        assert(code==(fresh?b:a));
        assert(used->reads==(fresh?2u:1u) && used->triggered==used->reads);
        if(fresh) assert(used->clears==2 && used->low_seen);
    }
    return rc;
}
#define test(f) sample((f),0,1,8670,4817)
int main(void) {
    assert(AdcCodeToMicrovolts(4817)*16/1000==5000);
    assert(!EFI_ERROR(test(GOOD)) && writes==8);
    assert(EFI_ERROR(test(STALE_EOC)) && !writes && !banks[0].reads);
    assert(EFI_ERROR(test(NOT_READY)) && !writes && waited==30000);
    assert(EFI_ERROR(test(NO_ACCESS)) && !writes && !waited);
    assert(EFI_ERROR(test(STATUS_IO)) && !banks[0].reads);
    assert(EFI_ERROR(test(NO_EOC)) && waited==1000000 && !banks[0].reads);
    assert(EFI_ERROR(test(BAD_READ)));
    assert(EFI_ERROR(test(BAD_CLEAR)));
    assert(!EFI_ERROR(test(LATE_CLEAR)) && waited==600);
    assert(EFI_ERROR(test(STUCK_CLEAR)) && waited==20000 && banks[0].triggered==1);
    assert(EFI_ERROR(test(SECOND_TRIGGER)));
    assert(EFI_ERROR(test(SECOND_TIMEOUT)) && waited==1000000);
    assert(EFI_ERROR(test(SECOND_READ)));
    assert(EFI_ERROR(test(LAST_CLEAR)));
    assert(!EFI_ERROR(sample(STALE_EOC,1,1,0,4817)));
    assert(!EFI_ERROR(sample(NO_ACCESS,1,1,0,4817)));
    assert(!EFI_ERROR(sample(SECOND_TIMEOUT,1,1,8670,0)));
    // Both directions of mux contamination, including a stale plausible 15 V.
    assert(!EFI_ERROR(sample(GOOD,0,1,14450,0)));
    assert(!EFI_ERROR(sample(GOOD,0,1,0,4817)));
    assert(!EFI_ERROR(sample(GOOD,0,0,4817,0)) && writes==6);
    puts("PASS ADC5 mux discard, independent EOC cycles, bounded faults, SDAM fallback and legacy single pass");
    return 0;
}
