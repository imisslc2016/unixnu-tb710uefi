/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * cc -std=c11 -Wall -Werror Scripts/test_charger_boot.c -o test-boot */
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#define STATIC static
#define IN
#define CONST const
#define TRUE 1
#define FALSE 0
#define BOOLEAN int
#define UINTN size_t
#define CHAR8 char
#define UINT8 uint8_t
#define UINT32 uint32_t
#define CompareMem memcmp
#define CopyMem memcpy
#include "../Platform/Lenovo/tb710fuPkg/Applications/Tb710fuMenu/Tb710fuChargerBoot.h"

static TB_MENU_PATH TbMenuPath(int pon, int once, TB_BOOT_INTENT abl, uint32_t mv) {
    return TbMenuPathWithCharger(TRUE, pon, once, abl, mv);
}

static int explicit_boot(const char *s, size_t n, TB_BOOT_INTENT config) {
    return TbAblIntent(s,n,config)==TbBootNormal;
}
static int boot(const char *s) {return explicit_boot(s, strlen(s) + 1, TbBootUnspecified);}
static TB_BOOT_INTENT trailer(const char *args, unsigned pad, int bad) {
    uint8_t data[256] = {1,2,3,4};
    uint32_t n = (uint32_t)strlen(args) + 1, sum = 0;
    assert(n + 24 + pad <= sizeof(data));
    memcpy(data + 4, args, n);
    for (size_t i=0; i<n; ++i) sum += data[4+i];
    if (bad == 1) ++sum;
    uint32_t extent = bad == 2 ? UINT32_MAX : n;
    memcpy(data + 4 + n, &extent, 4);
    memcpy(data + 8 + n, &sum, 4);
    memcpy(data + 12 + n, "#BOOTCONFIG\n", 12);
    return TbInitrdIntent(data, n + 24 + pad);
}
int main(void) {
    assert(!explicit_boot(NULL,0,TbBootUnspecified));
    assert(!boot(""));
    assert(!boot("androidboot.mode=charger"));
    assert(!boot("androidboot.mode=charger androidboot.bootreason=reboot"));
    assert(!boot("androidboot.mode=normal androidboot.mode=charger"));
    assert(!boot("androidboot.bootreason=reboot androidboot.mode=charger"));
    assert(!boot("androidboot.mode=unknown"));
    assert(!boot("androidboot.mode=normal androidboot.bootreason="));
    assert(!boot("androidboot.mode=normal androidboot.bootreason=charger_suffix"));
    assert(!boot("xandroidboot.mode=normal"));
    assert(!boot("androidboot.mode=normal_fallback"));
    assert(!boot("androidboot.bootreason=reboot,charger"));
    assert(!boot("androidboot.mode=normal androidboot.bootreason=charger"));
    assert(!boot("log=\"abc androidboot.mode=normal test\""));
    assert(!explicit_boot("androidboot.mode=normal",23,TbBootUnspecified));
    assert(!explicit_boot("androidboot.mode=normal\0X",26,TbBootUnspecified));
    assert(boot("androidboot.mode=normal"));
    assert(boot("quiet androidboot.bootreason=reboot\tconsole=tty0"));
    assert(boot("androidboot.mode=normal androidboot.bootreason=reboot"));
    assert(boot("androidboot.bootreason=powerkey"));
    assert(TbInitrdIntent(NULL,0)==TbBootUnspecified);
    assert(TbInitrdIntent((const uint8_t *)"androidboot.mode=normal",23)==TbBootUnspecified);
    for (unsigned pad = 0; pad <= 3; ++pad) {
        TB_BOOT_INTENT power=trailer("quiet\nandroidboot.bootreason = \"reboot\"\n",pad,0);
        TB_BOOT_INTENT cable=trailer("androidboot.mode = \"charger\"\r\n",pad,0);
        assert(power==TbBootNormal && cable==TbBootKeepCharger);
        assert(explicit_boot(NULL,0,power));
        assert(!explicit_boot("androidboot.mode=charger",25,power));
        assert(!explicit_boot("androidboot.mode=normal",24,cable));
        assert(trailer("androidboot.mode=normal",pad,1)==TbBootInvalid);
        assert(trailer("androidboot.mode=normal",pad,2)==TbBootInvalid);
    }
    // Expected outcomes for both a retained and a lost DDR one-shot.
    const uint32_t voltages[]={0,99,3999,4000,5000,9000,15000,20000,22000,22001,UINT32_MAX};
    unsigned cases=0;
    for (int pon=0;pon<=1;pon++)
      for (int once=0;once<=1;once++)
        for (int abl=TbBootUnspecified;abl<=TbBootInvalid;abl++)
          for (unsigned i=0;i<sizeof voltages/sizeof *voltages;i++) {
            uint32_t mv=voltages[i];
            int valid=mv>=4000 && mv<=22000;
            TB_MENU_PATH path=TbMenuPath(pon,once,(TB_BOOT_INTENT)abl,mv);
            // Only a charger PON without an explicit normal-boot intent from
            // ABL opens the charging window. Warm resets (EDL/9008, macOS,
            // Android) and power-key boots have pon=0 (or abl=normal) and
            // must follow TbMenuNormal even while a USB cable is attached.
            int charger_boot=!once && pon && abl!=TbBootNormal;
            int window=charger_boot && (valid || mv==UINT32_MAX);
            int normal=!once && (!pon || abl==TbBootNormal);
            assert((path==TbMenuNormal)==normal);
            assert((path==TbMenuChargeWindow)==window);
            assert((path==TbMenuHold)==(!window && !normal));
            assert(path==TbMenuNormal || path==TbMenuHold || path==TbMenuChargeWindow);
            assert(TbMenuPathWithCharger(TRUE,pon,once,(TB_BOOT_INTENT)abl,mv)==path);
            // When off-mode charging is disabled, cable/PON never open the
            // charger window or hold the menu; only a pending return request holds.
            TB_MENU_PATH off=TbMenuPathWithCharger(FALSE,pon,once,(TB_BOOT_INTENT)abl,mv);
            assert(off==(once ? TbMenuHold : TbMenuNormal));
            ++cases;
          }
    assert(TbAblIntent("androidboot.mode=charger",25,TbBootNormal)==TbBootConflict);
    assert(TbAblIntent("androidboot.mode=normal",24,TbBootKeepCharger)==TbBootConflict);
    assert(TbAblIntent("androidboot.mode=normal",24,TbBootInvalid)==TbBootInvalid);
    const char *mixed="androidboot.bootreason=reboot androidboot.mode=charger";
    assert(TbAblIntent(mixed,strlen(mixed)+1,TbBootUnspecified)==TbBootConflict);
    assert(TbAblIntent("androidboot.bootreason=reboot,fastboot",
                 sizeof("androidboot.bootreason=reboot,fastboot"),TbBootUnspecified)==TbBootConflict);
    assert(TbAblIntent("androidboot.mode=chargerX",
                 sizeof("androidboot.mode=chargerX"),TbBootUnspecified)==TbBootInvalid);
    assert(TbAblIntent(NULL,0,TbBootKeepCharger)==TbBootKeepCharger);
    assert(TbMenuPath(1,0,TbBootKeepCharger,0)==TbMenuHold);
    assert(TbMenuPath(1,0,TbBootKeepCharger,UINT32_MAX)==TbMenuChargeWindow);
    assert(TbMenuPath(1,0,TbBootUnspecified,UINT32_MAX)==TbMenuChargeWindow);
    assert(TbMenuPath(1,0,TbBootNormal,5000)==TbMenuNormal);
    assert(TbMenuPath(1,1,TbBootNormal,5000)==TbMenuHold);
    assert(TbMenuPath(1,0,TbBootConflict,5000)==TbMenuChargeWindow);
    assert(TB_CHARGE_WINDOW_MS==3000U);
    assert(TbMenuPath(1,0,TbBootInvalid,5000)==TbMenuChargeWindow);
    assert(TbMenuPath(1,0,TbBootInvalid,0)==TbMenuHold);
    assert(TbMenuPath(1,0,TbBootInvalid,UINT32_MAX)==TbMenuChargeWindow);
    // EDL/9008 reset, macOS reboot and powerkey boot with USB cable (pon=0)
    assert(TbMenuPath(0,0,TbBootUnspecified,5226)==TbMenuNormal);
    assert(TbMenuPath(0,0,TbBootNormal,5000)==TbMenuNormal);
    assert(TbMenuPath(0,0,TbBootKeepCharger,5000)==TbMenuNormal);
    assert(TbMenuPath(0,1,TbBootNormal,5000)==TbMenuHold);
    assert(TbMenuPath(0,0,TbBootUnspecified,0)==TbMenuNormal);
    assert(TbMenuPath(0,0,TbBootNormal,22001)==TbMenuNormal);
    assert(TbMenuPath(1,0,TbBootUnspecified,22001)==TbMenuHold);
    printf("PASS boot intent, conflicts, bounded cmdline/bootconfig, %u power/DDR cases\n",cases);
}
