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

enum fault { GOOD, STALE_EOC, NOT_READY, NO_ACCESS, LAST_DONE, NO_EOC, BAD_READ, BAD_CLEAR };
static enum fault fault;
static unsigned count, writes, clears, waited, read_data;
static int fallback;
static UINT8 config[7];

static enum fault state(UINT8 sid, UINT16 addr) {
    assert(sid==0 && ((addr>>8)==0x90 || (addr>>8)==0x91));
    return fallback && (addr>>8)==0x91 ? GOOD : fault;
}
UINTN EFIAPI MicroSecondDelay(UINTN us) {
    waited+=(unsigned)us;
    return us;
}
EFI_STATUS EFIAPI Tb710fuPmicRead8(UINT8 sid,UINT16 addr,UINT8 *value) {
    enum fault f=state(sid,addr);
    if (f==NO_ACCESS) return EFI_ACCESS_DENIED;
    switch (addr & 255) {
    case ADC5_HS: *value=(f!=NOT_READY);break;
    case ADC5_STATUS1:
        if (f==LAST_DONE && count) return EFI_DEVICE_ERROR;
        *value=(f==STALE_EOC || (count>clears && f!=NO_EOC));
        break;
    default:
        assert((addr&255)>=ADC5_SID_REG && (addr&255)<ADC5_SID_REG+7);
        *value=0;
    }
    return EFI_SUCCESS;
}
EFI_STATUS EFIAPI Tb710fuPmicWrite16(UINT8 sid,UINT16 addr,UINT16 value) {
    unsigned ix=(addr&255)-ADC5_SID_REG;
    (void)state(sid,addr);
    assert(ix==0 || ix==2 || ix==4);
    config[ix]=value&255;
    config[ix+1]=value>>8;
    ++writes;
    return EFI_SUCCESS;
}
EFI_STATUS EFIAPI Tb710fuPmicWrite8(UINT8 sid,UINT16 addr,UINT8 value) {
    enum fault f=state(sid,addr);
    ++writes;
    switch(addr&255) {
    case ADC5_SID_REG+6: config[6]=value;break;
    case ADC5_CONV_REQ:
        assert(value==1 && config[0]==7 && config[1]==0x80 && config[2]==1 &&
               config[5]==ADC5_USB_SNS_V_16);
        ++count;
        break;
    case ADC5_EOC_CLR:
        assert(value==1 && count>clears);
        if (f==BAD_CLEAR) return EFI_DEVICE_ERROR;
        ++clears;
        break;
    default: assert(0);
    }
    return EFI_SUCCESS;
}
EFI_STATUS EFIAPI Tb710fuPmicRead16(UINT8 sid,UINT16 addr,UINT16 *value) {
    assert((addr&255)==ADC5_DATA0 && count>clears);
    if(state(sid,addr)==BAD_READ) return EFI_DEVICE_ERROR;
    ++read_data;
    *value=4817;
    return EFI_SUCCESS;
}
static EFI_STATUS readmv(enum fault wanted, int retry) {
    UINT16 code=0;
    fault=wanted;
    count=writes=clears=waited=read_data=0;
    fallback=retry;
    EFI_STATUS rc=Adc5ReadChannel(ADC5_USB_SNS_V_16,TRUE,&code);
    if(!EFI_ERROR(rc)) {
        assert(AdcCodeToMicrovolts(code)*16/1000==5000);
        assert(read_data==1 && clears==1);
    }
    return rc;
}
int main(void) {
    assert(!EFI_ERROR(readmv(GOOD,0)) && count==1 && writes==6);
    assert(EFI_ERROR(readmv(STALE_EOC,0)) && !writes && !read_data);
    assert(EFI_ERROR(readmv(NOT_READY,0)) && !writes && waited==30000);
    assert(EFI_ERROR(readmv(NO_ACCESS,0)) && !writes && !waited);
    assert(EFI_ERROR(readmv(LAST_DONE,0)) && !read_data);
    assert(EFI_ERROR(readmv(NO_EOC,0)) && waited==1000000 && !read_data);
    assert(EFI_ERROR(readmv(BAD_READ,0)));
    assert(EFI_ERROR(readmv(BAD_CLEAR,0)));
    assert(!EFI_ERROR(readmv(STALE_EOC,1)) && count==1);
    assert(!EFI_ERROR(readmv(NO_ACCESS,1)) && count==1);
    puts("PASS USB ADC5 conversion, fresh EOC, failure, bounded polling and SDAM fallback");
    return 0;
}
