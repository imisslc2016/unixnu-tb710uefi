/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Exercise the production planner, loader map and ADT writer with libfdt.
 * The host emulates only the EDK BaseLib calls. No board address is dereferenced.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <libfdt.h>
#undef NULL
#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/FdtLib.h>
#include <Library/Tb710fuMemoryLib.h>
#include <Tb710fuAndroidHandoff.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "memory test failed at %d: %s\n", __LINE__, #x); exit(1); } } while (0)
#define CopyMem memmove
#define ZeroMem(p,n) memset((p),0,(n))
#define CompareMem memcmp
#define ScanMem8(p,n,c) memchr((p),(c),(n))
#define AsciiStrCmp strcmp
#define AsciiStrnCmp strncmp
#define AsciiStrnLenS strnlen
#define Fdt32ToCpu fdt32_to_cpu
#define Fdt64ToCpu fdt64_to_cpu
#define FdtAddressCells fdt_address_cells
#define FdtSizeCells fdt_size_cells
#define FdtFirstPropertyOffset fdt_first_property_offset
#define FdtNextPropertyOffset fdt_next_property_offset
#define FdtGetPropertyByOffset(f,o,l) ((CONST FDT_PROPERTY *)fdt_get_property_by_offset(f,o,l))
#define FdtGetString fdt_get_string
#define FdtGetProp fdt_getprop
#define FdtFirstSubnode fdt_first_subnode
#define FdtNextSubnode fdt_next_subnode
#define FdtGetName fdt_get_name
#define FdtGetNumberOfReserveMapEntries fdt_num_mem_rsv
#define FdtGetReserveMapEntry(f,i,a,s) fdt_get_mem_rsv(f,(int)(i),(uint64_t *)(a),(uint64_t *)(s))
static UINT32 read32(const void *p) { UINT32 v; memcpy(&v,p,4); return v; }
static UINT64 read64(const void *p) { UINT64 v; memcpy(&v,p,8); return v; }
static void write64(void *p,UINT64 v) { memcpy(p,&v,8); }
static BOOLEAN zeroes(const UINT8 *p,UINTN n) { while(n--) if (*p++) return FALSE; return TRUE; }
#define ReadUnaligned32 read32
#define ReadUnaligned64 read64
#define WriteUnaligned64 write64
#define IsZeroBuffer zeroes
#include "MemoryPlan.c"
#include "MemoryFilter.c"
#include "MemoryAdt.c"
#include "MemoryWindow.h"

#define DTB 0xA2000000ULL
#define INITRD 0xA8000000ULL
#define INITRD_END 0xA8600000ULL

static UINT8 *load(const char *name, UINTN *len) {
  FILE *file=fopen(name,"rb");
  CHECK(file && !fseek(file,0,SEEK_END));
  *len=(UINTN)ftell(file);
  CHECK(*len && *len<0x1000000);
  rewind(file);
  UINT8 *data=calloc(*len+1,1);
  CHECK(data && fread(data,1,*len,file)==*len);
  fclose(file);
  return data;
}
static UINTN find_key(const UINT8 *tree,UINTN size,const char *key) {
  for (UINTN i=0; i+36<=size; i+=4) if (!memcmp(tree+i,key,strlen(key)+1)) return i+36;
  CHECK(0);
  return 0;
}
static int overlap(UINT64 start,UINT64 end,UINT64 other,UINT64 limit) {
  return (start<limit && other<end);
}
static int allowed(const TB_MEMORY_PLAN *p,UINT64 start,UINT64 end) {
  for (UINTN i=0;i<p->Count;++i) if (start>=p->Runs[i].Start && end<=p->Runs[i].End) return 1;
  return 0;
}
typedef struct { EFI_MEMORY_DESCRIPTOR desc; UINT64 extra; } SLOT;
#define BOARD_CACHE_CAPS (EFI_MEMORY_UC | EFI_MEMORY_WC | EFI_MEMORY_WT | EFI_MEMORY_WB | EFI_MEMORY_WP)
static SLOT slot(UINT32 type,UINT64 start,UINT64 end) {
  SLOT s={0};
  s.desc.Type=type;
  s.desc.Attribute=BOARD_CACHE_CAPS;
  s.desc.PhysicalStart=start;
  s.desc.NumberOfPages=(end-start)/4096;
  s.extra=0x579579579ULL;
  return s;
}
static void cache_attributes(void) {
  // DXE clears EFI_MEMORY_ACCESS_MASK but preserves the cache capabilities.
  CHECK(BOARD_CACHE_CAPS==0x100f && !(BOARD_CACHE_CAPS & EFI_MEMORY_ACCESS_MASK));
  const struct { UINT64 attrs; int keep; } cases[]={
    {0,1}, {EFI_MEMORY_WB,1}, {BOARD_CACHE_CAPS,1}, {EFI_MEMORY_WP|EFI_MEMORY_WB,1},
    {BOARD_CACHE_CAPS|EFI_MEMORY_XP,1}, {EFI_MEMORY_WP,0}, {EFI_MEMORY_WP|EFI_MEMORY_UC,0},
    {BOARD_CACHE_CAPS|EFI_MEMORY_RUNTIME,0}, {BOARD_CACHE_CAPS|EFI_MEMORY_RO,0},
    {BOARD_CACHE_CAPS|EFI_MEMORY_RP,0}
  };
  TB_MEMORY_PLAN plan={0};
  plan.Count=1;
  plan.Runs[0].Start=0x84a00000;
  plan.Runs[0].End=0x84c00000;
  for (UINTN i=0;i<ARRAY_SIZE(cases);++i) {
    SLOT entry=slot(EfiConventionalMemory,plan.Runs[0].Start,plan.Runs[0].End);
    entry.desc.Attribute=cases[i].attrs;
    UINTN size=sizeof(entry);
    CHECK(TbMemoryFilter(&plan,&entry.desc,size,&size,sizeof(entry)));
    CHECK(entry.desc.Type==(cases[i].keep?EfiConventionalMemory:EfiReservedMemoryType));
    CHECK(entry.desc.Attribute==cases[i].attrs && size==sizeof(entry));
  }
}
static void presentation(TB_MEMORY_PLAN *plan,UINT8 *tree,UINTN len,const char *args) {
  UINTN outside=find_key(tree,len,"darwinboot-memory-outside");
  UINTN kept=find_key(tree,len,"darwinboot-memory-outside-kept");
  UINTN excluded=find_key(tree,len,"darwinboot-memory-excluded");
  UINTN span=find_key(tree,len,"dram-size");
  UINTN window=find_key(tree,len,"darwinboot-memory-size");
  UINT8 *copy=malloc(len);
  CHECK(copy);
  memcpy(copy,tree,len);
  TB_MEMORY_PLAN wrong=*plan;
  wrong.RamGiB=(plan->RamGiB==8)?12:8;
  wrong.HighEnd=(wrong.RamGiB==8)?TB_HIGH_END_8:TB_HIGH_END_12;
  CHECK(!TbMemoryAdt(&wrong,tree,len,args,outside));
  CHECK(!TbMemoryAdt(plan,tree,len-1,args,outside));
  CHECK(!TbMemoryAdt(plan,tree,len,args,outside+8));
  CHECK(!TbMemoryAdt(plan,tree,len,"outside-bs=0",outside));
  CHECK(!TbMemoryAdt(plan,tree,len,"outside-bs=0 outside-bs=1 outside-splash-tail=0",outside));
  CHECK(!TbMemoryAdt(plan,tree,len,"outside-bs=0 outside-splash-tail=0 window-auto=0",outside));
  CHECK(!TbMemoryAdt(plan,tree,len,"outside-bs=0 outside-splash-tail=0 outside-unused-pil=1",outside));
  UINTN bad[]={kept,excluded+1016,outside+1023,span,window,kept-4};
  for (UINTN i=0;i<ARRAY_SIZE(bad);++i) {
    tree[bad[i]]^=1;
    CHECK(!TbMemoryAdt(plan,tree,len,args,outside));
    tree[bad[i]]^=1;
  }
  CHECK(!memcmp(copy,tree,len));
  CHECK(TbMemoryAdt(plan,tree,len,args,outside));
  write64(copy+span,plan->HighEnd-TB_LOW_BASE);
  write64(copy+window,plan->HighEnd-TB_HIGH_BASE);
  CHECK(!memcmp(copy,tree,len));
  free(copy);
}

static void replay(const TB_MEMORY_PLAN *p,UINTN retry) {
  SLOT map[144]={0};
  UINTN n=0;
  // Deliberately overstate both banks. Add a late allocation on the EBS retry.
  map[n++]=slot(EfiConventionalMemory,TB_HIGH_BASE,0xB00000000ULL);
  map[n++]=slot(EfiConventionalMemory,TB_LOW_BASE,0x88000000);
  map[n++]=slot(EfiBootServicesCode,0x88000000,0x89000000);
  map[n++]=slot(EfiLoaderData,0x89000000,0x8A000000);
  map[n++]=slot(EfiBootServicesData,0x8A000000,0x8B000000);
  map[n++]=slot(EfiConventionalMemory,0x8B000000,0x8B800000);
  map[n-1].desc.Attribute|=EFI_MEMORY_RUNTIME;
  map[n++]=slot(EfiConventionalMemory,0x8B800000,0x8C000000);
  map[n-1].desc.Attribute|=EFI_MEMORY_RO;
  map[n++]=slot(retry?EfiBootServicesData:EfiConventionalMemory,0x8C000000,0x8D000000);
  map[n++]=slot(EfiConventionalMemory,0x8D000000,TB_LOW_END);
  UINTN size=n*sizeof(SLOT),stride=sizeof(SLOT);
  SLOT original[144]; memcpy(original,map,sizeof(map));
  CHECK(!TbMemoryFilter(p,&map->desc,size,&size,stride));
  memcpy(map,original,sizeof(map));
  CHECK(!TbMemoryFilter(p,&map->desc,sizeof(map),&size,0));
  CHECK(!TbMemoryFilter(p,&map->desc,sizeof(map),&size,stride-1));
  map[0].desc.NumberOfPages=MAX_UINT64;
  CHECK(!TbMemoryFilter(p,&map->desc,sizeof(map),&size,stride));
  memcpy(map,original,sizeof(map));
  CHECK(TbMemoryFilter(p,&map->desc,sizeof(map),&size,stride));
  for (UINTN i=0;i<size/stride;++i) {
    CHECK(map[i].extra==original[0].extra);
    EFI_MEMORY_DESCRIPTOR *d=&map[i].desc;
    if (DarwinMemoryUsable(d->Type)) {
      CHECK(allowed(p,d->PhysicalStart,d->PhysicalStart+d->NumberOfPages*4096));
      CHECK(d->Attribute==BOARD_CACHE_CAPS);
    }
  }
  UINT64 lower,upper,usable,excluded,bytes;
  UINT64 win=DarwinDynamicHighWindowSize(map,size,stride,SIZE_32MB,SIZE_256MB,0x400000000ULL,
                                         p->HighEnd-TB_HIGH_BASE,&lower,&upper,&usable);
  CHECK(lower==TB_HIGH_BASE && upper==p->HighEnd);
  UINT64 address=DarwinWindowStart(map,size,stride,SIZE_32MB,0x1004000,SIZE_512MB,win,TB_HIGH_BASE,
                                   MAX_UINT64,0,&usable);
  CHECK(address==0x881004000ULL);
  UINT8 table[1024]={0},out[1024]={0};
  UINTN holes=DarwinWindowExclusions(map,size,stride,address,win,table,64,&excluded);
  UINT64 cursor=address, sum=0;
  for (UINTN i=0;i<holes;++i) {
    UINT64 start=DarwinRangeBase(table,i);
    CHECK(cursor<=start && (cursor==start || allowed(p,cursor,start)));
    sum+=start-cursor;
    cursor=start+DarwinRangeSize(table,i);
  }
  CHECK(cursor<=address+win && (cursor==address+win || allowed(p,cursor,address+win)));
  sum+=address+win-cursor;
  CHECK(sum==win-excluded);
  UINTN count=DarwinOutsideRangesEx(map,size,stride,TB_LOW_END,MAX_UINT64-TB_LOW_END,
                                   SIZE_64KB,SIZE_1MB,FALSE,NULL,0,out,TB_XNU_RUN_LIMIT,&bytes);
  CHECK(count && count<=TB_XNU_RUN_LIMIT);
  int late=0;
  for (UINTN i=0;i<count;++i) {
    UINT64 a=DarwinRangeBase(out,i), b=a+DarwinRangeSize(out,i);
    CHECK(allowed(p,a,b) && b<=TB_LOW_END && !(a&65535) && !(b&65535));
    CHECK(!overlap(a,b,0x88000000,0x8C000000) && !overlap(a,b,INITRD,INITRD_END));
    CHECK(!overlap(a,b,0xD0000000,0xD0010000) && !overlap(a,b,0xD5100000,0xD7C00000));
    late|=overlap(a,b,0x8C000000,0x8D000000);
  }
  CHECK(late==!retry);
  printf("%s{\"window\":%llu,\"high\":%llu,\"holes\":%llu,\"low\":%llu,\"runs\":%llu}",
         retry?",":"",win,sum,(UINT64)holes,bytes,(UINT64)count);
}

int main(int argc,char **argv) {
  CHECK(argc==6);
  cache_attributes();
  UINT32 ram=atoi(argv[1]);
  int valid=atoi(argv[2]);
  UINTN len,alen,tlen;
  UINT8 *blob=load(argv[3],&len), *tree=load(argv[4],&tlen), *args=load(argv[5],&alen);
  UINT8 *copy=malloc(len);
  CHECK(copy); memcpy(copy,blob,len);
  TB_MEMORY_PLAN plan;
  CHECK(TbAndroidRangesValid(DTB,len,INITRD,INITRD_END));
  CHECK(!TbAndroidRangesValid(TB_ANDROID_LOAD_ADDR,len,INITRD,INITRD_END));
  CHECK(!TbMemoryPlan(blob,len-1,DTB,INITRD,INITRD_END,ram,&plan));
  CHECK(!TbMemoryPlan(blob,len,DTB,INITRD,INITRD_END,ram==8?12:8,&plan));
  CHECK(TbMemoryPlan(blob,len,DTB,INITRD,INITRD_END,ram,&plan)==valid);
  CHECK(!memcmp(blob,copy,len));
  if (valid) {
    presentation(&plan,tree,tlen,(const char *)args);
    printf("{\"ram\":%u,\"ranges\":[",ram);
    for (UINTN i=0;i<plan.Count;++i) {
      TB_INTERVAL r=plan.Runs[i];
      CHECK(r.Start<r.End && !(r.Start&16383) && !(r.End&16383));
      CHECK(i==0 || plan.Runs[i-1].End<r.Start);
      CHECK(!overlap(r.Start,r.End,DTB,DTB+len) && !overlap(r.Start,r.End,INITRD,INITRD_END));
      printf("%s[%llu,%llu]",i?",":"",r.Start,r.End);
    }
    printf("],\"ebs\":[");
    replay(&plan,0);
    replay(&plan,1);
    puts("]}");
  } else {
    puts("{\"refused\":true}");
  }
  free(blob);free(copy);free(tree);free(args);
  return 0;
}
