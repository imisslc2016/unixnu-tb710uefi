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

static int boot(const char *s) {return MenuExplicitBoot(s, strlen(s) + 1, TbBootUnspecified);}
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
    assert(!MenuExplicitBoot(NULL,0,TbBootUnspecified));
    assert(!boot(""));
    assert(!boot("androidboot.mode=charger"));
    assert(!boot("androidboot.mode=charger androidboot.bootreason=reboot"));
    assert(!boot("androidboot.mode=normal androidboot.mode=charger"));
    assert(!boot("androidboot.bootreason=reboot androidboot.mode=charger"));
    assert(!boot("androidboot.mode=unknown"));
    assert(!boot("xandroidboot.mode=normal"));
    assert(!boot("androidboot.mode=normal_fallback"));
    assert(!boot("androidboot.bootreason=reboot,charger"));
    assert(!boot("androidboot.mode=normal androidboot.bootreason=charger"));
    assert(!boot("log=\"abc androidboot.mode=normal test\""));
    assert(!MenuExplicitBoot("androidboot.mode=normal",23,TbBootUnspecified));
    assert(!MenuExplicitBoot("androidboot.mode=normal\0X",26,TbBootUnspecified));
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
        assert(MenuExplicitBoot(NULL,0,power));
        assert(!MenuExplicitBoot("androidboot.mode=charger",25,power));
        assert(!MenuExplicitBoot("androidboot.mode=normal",24,cable));
        assert(trailer("androidboot.mode=normal",pad,1)==TbBootKeepCharger);
        assert(trailer("androidboot.mode=normal",pad,2)==TbBootKeepCharger);
    }
    puts("PASS boot intent, conflicting signals, bounded cmdline and bootconfig");
}
