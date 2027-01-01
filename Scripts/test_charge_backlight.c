/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Compile with MdePkg/Include, MdePkg/Include/X64, tb710fuPkg/Include and
 * tb710fuPkg/Applications/Tb710fuMenu. No hardware or firmware required.
 */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#undef NULL
#include <Uefi.h>
#include "Tb710fuChargerBacklight.h"

struct light {
    UINT8 id, low, high;
    unsigned writes, probes, missed, corrupt;
    int fail_low, fail_high, no_read, no_init;
};
static struct light lights[2];
static UINTN active;
static int identified;
static unsigned fallback;
static UINT8 cached_id;

static struct light *device(UINTN base) {
    assert(base==0x00a98000 || base==0x00a88000);
    return &lights[base==0x00a88000];
}
static unsigned level(unsigned i) {
    return lights[i].low | ((unsigned)lights[i].high<<8);
}
static void seed(unsigned a,unsigned b) {
    memset(lights,0,sizeof lights);
    active=identified=fallback=0;
    cached_id=0x63;
    for(unsigned i=0;i<2;i++){
        lights[i].id=0x63;
        lights[i].low=(UINT8)(i?b:a);
        lights[i].high=(UINT8)((i?b:a)>>8);
    }
}
EFI_STATUS EFIAPI Tb710fuI2cInitialize(UINTN base,UINT32 hz) {
    struct light *d=device(base);
    assert(hz==100000);
    active=base; identified=0;
    return d->no_init?EFI_NOT_READY:EFI_SUCCESS;
}
EFI_STATUS EFIAPI Tb710fuI2cReadRegister(UINTN base,UINT8 addr,UINT8 reg,UINT8 *out) {
    struct light *d=device(base);
    assert(base==active && addr==0x2e);
    if(d->no_read)return EFI_DEVICE_ERROR;
    if(reg==0x03){
        ++d->probes;
        identified=d->id==0x63;
        *out=d->id;
    } else {
        assert(identified && (reg==0x10 || reg==0x11));
        *out=(reg==0x10)?d->low:d->high;
    }
    return EFI_SUCCESS;
}
EFI_STATUS EFIAPI Tb710fuI2cWriteRegister(UINTN base,UINT8 addr,UINT8 reg,UINT8 val) {
    struct light *d=device(base);
    // Reject any write to bias, enable, OTP, an unknown device or another bus.
    assert(base==active && addr==0x2e && identified && d->id==0x63);
    assert(reg==0x10 || reg==0x11);
    ++d->writes;
    if(d->missed) {--d->missed;return EFI_DEVICE_ERROR;}
    if(reg==0x10) {
        if(d->fail_low)return EFI_DEVICE_ERROR;
        d->low=val;
    } else {
        assert(val<=15);
        if(d->fail_high)return EFI_DEVICE_ERROR;
        d->high=val;
        if(d->corrupt){--d->corrupt;d->high^=1;}
    }
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI info(TB710FU_PANEL_POWER_PROTOCOL *p,TB710FU_PANEL_POWER_INFO *out) {
    assert(p);
    *out=(TB710FU_PANEL_POWER_INFO){.BacklightId=cached_id,.BacklightPresent=1};
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI legacy(TB710FU_PANEL_POWER_PROTOCOL *p,UINT16 val) {
    assert(p && cached_id==0x63 && lights[0].id==0x63 && val<=4080);
    ++fallback;
    lights[0].low=(UINT8)val;lights[0].high=(UINT8)(val>>8);
    return EFI_SUCCESS;
}
int main(void) {
    TB710FU_PANEL_POWER_PROTOCOL panel={.GetInfo=info,.SetBrightness=legacy};
    seed(300,2034);
    assert(TbChargeBacklight(&panel,TRUE)==TbBlVerified);
    assert(level(0)==1400 && level(1)==1400);
    assert(TbChargeBacklight(&panel,FALSE)==TbBlVerified);
    assert(level(0)==0 && level(1)==0 && !fallback);
    assert(lights[0].writes==4 && lights[1].writes==4);
    assert(TbChargeBacklight(&panel,FALSE)==TbBlVerified);
    assert(lights[0].writes==4 && lights[1].writes==4);
    assert(TbChargeBacklight(NULL,TRUE)==TbBlVerified);
    assert(level(0)==1400 && level(1)==1400);
    // A bad ID always wins over a cached success. No one-sided blank.
    for(unsigned i=0;i<2;i++){
        seed(1400,1400);lights[i].id=0x62;
        assert(TbChargeBacklight(&panel,FALSE)==TbBlUnavailable);
        assert(!lights[0].writes && !lights[1].writes && !fallback);
        assert(TbChargeBacklight(&panel,TRUE)==TbBlFailed);
        assert(!lights[i].writes && !fallback);
        seed(1400,1400);lights[i].no_init=1;
        assert(TbChargeBacklight(&panel,FALSE)==TbBlUnavailable);
        assert(!lights[0].writes && !lights[1].writes);
        seed(1400,1400);lights[i].no_read=1;
        assert(TbChargeBacklight(&panel,FALSE)==TbBlUnavailable);
        assert(!lights[0].writes && !lights[1].writes);
    }
    seed(1400,4095);
    assert(TbChargeBacklight(&panel,FALSE)==TbBlUnavailable);
    assert(!lights[0].writes && !lights[1].writes);
    // Readback is mandatory. Corruption on either side rolls back both
    // registers to their own previous levels, not a hard-coded brightness.
    for(unsigned i=0;i<2;i++){
        seed(2013,3022);lights[i].corrupt=2;
        assert(TbChargeBacklight(NULL,FALSE)==TbBlRestored);
        assert(level(0)==2013 && level(1)==3022);
        seed(0,0);lights[i].corrupt=1;
        assert(TbChargeBacklight(NULL,TRUE)==TbBlVerified);
        assert(level(0)==1400 && level(1)==1400);
        seed(0,0);lights[i].fail_low=1;
        assert(TbChargeBacklight(NULL,TRUE)==TbBlFailed);
        assert(level(!i)==1400);
    }
    seed(1024,3072);lights[1].fail_high=1;
    assert(TbChargeBacklight(&panel,FALSE)==TbBlFailed);
    assert(level(0)==1024 && level(1)==3072 && !fallback);
    // The protocol only controls the master and cannot certify a result.
    seed(0,0);lights[0].missed=1;
    assert(TbChargeBacklight(&panel,TRUE)==TbBlVerified && fallback==1);
    assert(level(0)==1400 && level(1)==1400);
    seed(0,0);lights[0].no_read=1;
    assert(TbChargeBacklight(&panel,TRUE)==TbBlFailed && fallback==1);
    assert(level(0)==1400 && level(1)==1400);
    seed(0,0);lights[0].no_read=1;cached_id=0;
    assert(TbChargeBacklight(&panel,TRUE)==TbBlFailed && !fallback);
    assert(!level(0) && level(1)==1400);
    puts("PASS dual SY7758: zero/wake, IDs, register limits, readback, rollback and verified master fallback");
    return 0;
}
