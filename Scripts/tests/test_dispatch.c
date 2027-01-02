/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Host replay of the real ESP target and Android dispatch. No firmware I/O.
 * android.inc contains the menu's Image loader, USB stop and handoff.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#undef NULL
#include <Uefi.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/DevicePathLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/UniXNULib.h>
#include <Tb710fuAndroidHandoff.h>
#include <Protocol/UniXNULoader.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/SerialIo.h>
#include <Guid/FileInfo.h>
#include "Tb710fuTarget.h"
#include "Tb710fuMenuReturn.h"
#define CHECK(c) do {if (!(c)) {fprintf(stderr,"%d: %s\n",__LINE__,#c); exit(1);}} while(0)
enum { max_image = TB_ANDROID_LOAD_MAX };
_Static_assert(TB_ANDROID_LOAD_ADDR == 0x90000000 && max_image == 176*1024*1024, "RAM_Low0");
_Static_assert(OFFSET_OF(TB_ANDROID_REQUEST, ImageBytes) == 32, "v1 request prefix");
_Static_assert(TB_MENU_PROFILE == (0x5442373100010100ULL | TB710FU_RAM_GIB), "handoff ABI");
static EFI_BOOT_SERVICES services;
EFI_BOOT_SERVICES *gBS=&services;
EFI_HANDLE gImageHandle=(EFI_HANDLE)1;
EFI_GUID gEfiLoadedImageProtocolGuid,gEfiSimpleFileSystemProtocolGuid,gEfiFileInfoGuid,gUniXNULoaderProtocolGuid;
static EFI_HANDLE mBootVolume=(EFI_HANDLE)2;
static EFI_SIMPLE_FILE_SYSTEM_PROTOCOL volume;
static EFI_FILE_PROTOCOL root,file;
static EFI_LOADED_IMAGE_PROTOCOL loaded;
static EFI_STATUS load_result,start_result,config_result;
static int missing_loader,missing_toml,missing_android,missing_protocol,corrupt,fail_pages;
static UINTN starts,loads,reads,info_reads,free_pages,cleanups,pages,bytes,open_size;
static UINT8 *android,*stock;
static UINTN position, allocated, tail;
static int short_read;
static TB_ANDROID_HANDOFF handoff;
static TB_ANDROID_REQUEST request;
static BOOLEAN mAndroidHandoffRequested;
static int same_path(const CHAR16 *a,const CHAR16 *b) {
  while (*a && *a==*b) {++a; ++b;}
  return *a==*b;
}
static EFI_STATUS EFIAPI never(UNIXNU_LOADER_PROTOCOL *l, CONST UNIXNU_LOADER_BOOT_REQUEST *r) {
  CHECK(0);return EFI_ABORTED;
}
static UNIXNU_LOADER_PROTOCOL loader={UNIXNU_LOADER_REVISION,never};
static EFI_STATUS EFIAPI locate(EFI_GUID *id,VOID *key,VOID **out) {
  CHECK(id==&gUniXNULoaderProtocolGuid);
  *out=&loader;
  return missing_protocol?EFI_NOT_FOUND:EFI_SUCCESS;
}
static EFI_STATUS EFIAPI handle(EFI_HANDLE h,EFI_GUID *id,VOID **out) {
  if(id==&gEfiLoadedImageProtocolGuid) {
    CHECK(h==gImageHandle); loaded.DeviceHandle=mBootVolume; *out=&loaded;
  } else {
    CHECK(h==mBootVolume && id==&gEfiSimpleFileSystemProtocolGuid); *out=&volume;
  }
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI open_volume(EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fs,EFI_FILE_PROTOCOL **out) {
  CHECK(fs==&volume); *out=&root;return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI open_file(EFI_FILE_PROTOCOL *dir,EFI_FILE_PROTOCOL **out,CHAR16 *path,
                                   UINT64 mode,UINT64 attrs) {
  CHECK(dir==&root && mode==EFI_FILE_MODE_READ && !attrs);
  *out=&file;
  if(same_path(path,TB_ANDROID_PATH)) {
    position=0; open_size=bytes;return missing_android?EFI_NOT_FOUND:EFI_SUCCESS;
  }
  open_size=512;
  if(same_path(path,TB_MEMORY_PATH)) return missing_loader?EFI_NOT_FOUND:EFI_SUCCESS;
  CHECK(same_path(path,TB_TARGET_PATH));
  return missing_toml?EFI_NOT_FOUND:EFI_SUCCESS;
}
static EFI_STATUS EFIAPI close_file(EFI_FILE_PROTOCOL *f) {return EFI_SUCCESS;}
static EFI_STATUS EFIAPI get_info(EFI_FILE_PROTOCOL *f,EFI_GUID *id,UINTN *len,VOID *ptr) {
  CHECK(id==&gEfiFileInfoGuid && f==&file);
  if(!ptr) {*len=sizeof(EFI_FILE_INFO);return EFI_BUFFER_TOO_SMALL;}
  memset(ptr,0,*len); ((EFI_FILE_INFO *)ptr)->FileSize=open_size; ++info_reads;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI read_android(EFI_FILE_PROTOCOL *f,UINTN *len,VOID *data) {
  CHECK(f==&file && open_size==bytes);
  if(!position) {
    CHECK(*len==64);
    memcpy(data,stock,64);
    if(corrupt) ((UINT8 *)data)[56]^=1;
  } else {
    CHECK(position==64 && *len==bytes-64 && data==android+64);
    if(short_read) --*len;
    memcpy(data,stock+64,*len);
    ++reads;
  }
  position+=*len;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI allocate(EFI_ALLOCATE_TYPE a,EFI_MEMORY_TYPE type,UINTN n,EFI_PHYSICAL_ADDRESS *addr) {
  CHECK(a==AllocateAddress && type==EfiLoaderData && n>=EFI_SIZE_TO_PAGES(bytes));
  CHECK(*addr==(UINT64)(UINTN)android && n<=EFI_SIZE_TO_PAGES(max_image));
  if(fail_pages) return EFI_OUT_OF_RESOURCES;
  allocated=n; ++pages;return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI release(EFI_PHYSICAL_ADDRESS addr,UINTN n) {
  CHECK(addr==(UINT64)(UINTN)android && n==allocated);
  allocated=0; ++free_pages; return EFI_SUCCESS;
}
static void write_back(VOID *ptr,UINTN n) {
  CHECK(ptr==android+TB_ANDROID_LEGACY_BYTES && n==EFI_PAGES_TO_SIZE(allocated)-TB_ANDROID_LEGACY_BYTES);
  tail=n;
}
static EFI_DEVICE_PATH_PROTOCOL *device_path(EFI_HANDLE vol,CHAR16 *path) {
  CHECK(vol==mBootVolume && same_path(path,TB_MEMORY_PATH));
  return calloc(1,sizeof(EFI_DEVICE_PATH_PROTOCOL));
}
static EFI_STATUS EFIAPI load_image(BOOLEAN policy,EFI_HANDLE parent,EFI_DEVICE_PATH_PROTOCOL *path,VOID *source,
                                    UINTN n,EFI_HANDLE *h) {
  CHECK(parent==gImageHandle && path && !n && !source && !policy);
  ++loads; *h=(EFI_HANDLE)3; return load_result;
}
static EFI_STATUS EFIAPI start_image(EFI_HANDLE h,UINTN *size,CHAR16 **data) {
  CHECK(h==(EFI_HANDLE)3 && !size && !data); ++starts;return start_result;
}
EFI_STATUS EFIAPI UniXNUCheckXnu(EFI_HANDLE vol,INTN *timeout) {
  CHECK(vol==mBootVolume); if(timeout) *timeout=3;return config_result;
}
#define AllocatePool malloc
#define FreePool free
#define FileDevicePath device_path
#include "Tb710fuTarget.c"

// Redirect the one physical copy and fixed handoff records to ordinary host buffers.
#undef TB_HANDOFF
#undef TB_REQUEST
#undef TB_ANDROID_LOAD_ADDR
#undef TB_ANDROID_LOAD_MAX
#define TB_ANDROID_LOAD_MAX max_image
#define TB_HANDOFF (&handoff)
#define TB_REQUEST (&request)
#define TB_ANDROID_LOAD_ADDR ((UINT64)(UINTN)android)
#define CopyMem memcpy
#define WriteBackDataCacheRange write_back
#define AsciiSPrint(...) ((void)0)
#define SerialPrint(...) ((void)0)
#define MemoryFence() ((void)0)
#define CleanupGraphics() (++cleanups)
#define ShowToastAndWait(...) ((void)0)
#define UI_COLOR_DANGER 1
static EFI_SERIAL_IO_PROTOCOL serial, *mSerial;
static UINT32 usb_read(UINTN addr);
static void usb_write(UINTN addr,UINT32 value);
static BOOLEAN PrepareHandoff(TB_RETURN_STATE choice) {
  CHECK(choice==TbReturnAndroid);
  return TRUE;
}
#define MmioRead32 usb_read
#define MmioWrite32 usb_write
#define MicroSecondDelay(us) ((void)(us))
#include "android.inc"

// RESET and DISCONNECT can leave only EP0 enabled while RUN_STOP is still set.
// Model one last 4-byte event that must be acknowledged before DEVCTLHLT.
static UINT32 dctl,devten,session,pending;
static BOOLEAN stuck;
static EFI_TPL tpl=TPL_APPLICATION;
static EFI_TPL EFIAPI raise_tpl(EFI_TPL next) {
  CHECK(tpl==TPL_APPLICATION && next==TPL_NOTIFY);
  tpl=next;
  return TPL_APPLICATION;
}
static VOID EFIAPI restore_tpl(EFI_TPL old) {
  CHECK(tpl==TPL_NOTIFY && old==TPL_APPLICATION);
  tpl=old;
}
static EFI_STATUS EFIAPI poll_cdc(EFI_SERIAL_IO_PROTOCOL *self,UINT32 *flags) {
  CHECK(self==&serial && tpl==TPL_APPLICATION);
  *flags=EFI_SERIAL_OUTPUT_BUFFER_EMPTY;
  return EFI_SUCCESS;
}
static UINT32 usb_read(UINTN addr) {
  switch(addr) {
    case TB_USB_BASE+0xc120: return 0x33310000;
    case TB_USB_BASE+0xc110: return 0x2000;
    case TB_USB_BASE+0xc408: return 0x80001000;
    case TB_USB_DCFG: return 0;
    case TB_USB_DALEPENA: return 3;
    case TB_USB_HS_CTRL: return session;
    case TB_USB_DCTL: return dctl;
    case TB_USB_DEVTEN: return devten;
    case TB_USB_EVENT_COUNT: return pending;
    case TB_USB_DSTS: return !dctl && !pending && !stuck ? BIT22 : 0;
    default: CHECK(0); return 0;
  }
}
static void usb_write(UINTN addr,UINT32 value) {
  CHECK(!request.Magic && !mAndroidHandoffRequested);
  if(addr==TB_USB_HS_CTRL) {
    CHECK((value & ~TB_USB_OVERRIDE)==BIT1);
    if(!(value & TB_USB_OVERRIDE)) CHECK(usb_read(TB_USB_DSTS)==BIT22);
    session=value;
    return;
  }
  CHECK(tpl==TPL_NOTIFY);
  switch(addr) {
    case TB_USB_DEVTEN: CHECK(!value); devten=0; break;
    case TB_USB_DCTL:
      CHECK(!devten && !value);
      if(dctl & BIT31) pending=4;
      dctl=value;
      break;
    case TB_USB_EVENT_COUNT: CHECK(value==4 && pending==4); pending=0; break;
    default: CHECK(0);
  }
}

static void verify_image_layout(void) {
  UINT32 h[16]={0};
  UINTN offset,span;
  h[14]=0x644d5241;
  h[1]=0x148e47ff;
  h[4]=0x2470001;
  CHECK(TbAndroidImageLayout(h,0x23bd040,&offset,&span) && offset==4 && span==0x2471000);
  CHECK(TbAndroidImageLayout(h,max_image,&offset,&span) && span==max_image);
  CHECK(!TbAndroidImageLayout(h,max_image+1,&offset,&span));
  CHECK(!TbAndroidImageLayout(h,0x2392000,&offset,&span)); // B target equals EOF
  CHECK(!TbAndroidRangesFit(0x92400000,4096,0xb0000000,0xb0001000,0x2471000));
  CHECK(!TbAndroidRangesFit(0xb0000000,4096,0x92400000,0x92401000,0x2471000));
  h[5]=1;
  CHECK(!TbAndroidImageLayout(h,0x23bd040,&offset,&span));
  h[5]=h[4]=0;
  UINT32 bad[]={0x14000000,0x1400000e,0x17ffffff,0x9400000f,0xd503201f};
  for(UINTN i=0;i<ARRAY_SIZE(bad);i++){
    h[1]=bad[i];
    CHECK(!TbAndroidImageLayout(h,4096,&offset,&span));
  }
  h[0]=0x14000010;
  CHECK(TbAndroidImageLayout(h,68,&offset,&span) && !offset && span==TB_ANDROID_LEGACY_BYTES);
  CHECK(!TbAndroidImageLayout(h,67,&offset,&span));

  // Exercise the installed +4-only launcher contract, including a cache
  // clean beyond its fixed range. Do not modify the input file on disk.
  memset(&request,0,sizeof(request));
  mAndroidHandoffRequested=FALSE;
  memcpy(stock,h,sizeof(h));
  CHECK(BootAndroidHandoff()==EFI_UNSUPPORTED && !request.Magic);
  request.Base=TB_ANDROID_LOAD_ADDR;
  CHECK(BootAndroidHandoff()==EFI_SUCCESS && request.Entry==TB_ANDROID_LOAD_ADDR);
  CHECK(request.ImageBytes==bytes && !memcmp(android,stock,bytes));
  memset(&request,0,sizeof(request));
  mAndroidHandoffRequested=FALSE;
  h[0]=0; h[1]=0x1400000f; h[4]=TB_ANDROID_LEGACY_BYTES+1;
  memcpy(stock,h,sizeof(h));
  CHECK(BootAndroidHandoff()==EFI_SUCCESS && request.Entry==TB_ANDROID_LOAD_ADDR+4);
  CHECK(!request.ImageBytes && tail==EFI_PAGES_TO_SIZE(allocated)-TB_ANDROID_LEGACY_BYTES && tail);
}
static void verify_android(void) {
  TB_ANDROID_HANDOFF before=handoff;
  UINTN load_before=loads,start_before=starts;
  memset(&request,0,sizeof(request));
  request.Base=TB_ANDROID_LOAD_ADDR;
  mAndroidHandoffRequested=FALSE;
  CHECK(Tb710fuPayloadPresent(mBootVolume,TB_ANDROID_PATH));
  CHECK(BootAndroidHandoff()==EFI_SUCCESS && mAndroidHandoffRequested);
  UINTN offset,span;
  CHECK(TbAndroidImageLayout((UINT32 *)stock,bytes,&offset,&span));
  CHECK(request.Entry==TB_ANDROID_LOAD_ADDR+offset && request.Base==TB_ANDROID_LOAD_ADDR);
  CHECK(request.ImageBytes==bytes && allocated==EFI_SIZE_TO_PAGES(span) && !tail);
  CHECK(request.Magic==TB_ANDROID_REQ_MAGIC && request.Dtb==handoff.Dtb);
  CHECK(!memcmp(android,stock,bytes) && !memcmp(&before,&handoff,sizeof(before)));
  CHECK(loads==load_before && starts==start_before);
}
static void verify_usb_stop(void) {
  gBS->RaiseTPL=raise_tpl;
  gBS->RestoreTPL=restore_tpl;
  serial.GetControl=poll_cdc;
  mSerial=&serial;
  session=TB_USB_OVERRIDE|BIT1;
  devten=0xa07;
  dctl=BIT31;
  verify_android();
  CHECK(!devten && !dctl && !pending && session==BIT1 && tpl==TPL_APPLICATION);

  // The resident already requested a stop. A pending event and an incomplete
  // halt must block the Android request until a later menu selection succeeds.
  mSerial=&serial;
  session=TB_USB_OVERRIDE|BIT1;
  pending=4;
  stuck=TRUE;
  memset(&request,0,sizeof(request));
  request.Base=TB_ANDROID_LOAD_ADDR;
  mAndroidHandoffRequested=FALSE;
  UINTN freed=free_pages,cleaned=cleanups;
  CHECK(BootAndroidHandoff()==EFI_DEVICE_ERROR && free_pages==freed+1);
  CHECK(!request.Magic && !mAndroidHandoffRequested && cleanups==cleaned);
  CHECK(!pending && !mSerial && session==(TB_USB_OVERRIDE|BIT1) && tpl==TPL_APPLICATION);
  stuck=FALSE;
  verify_android();
  CHECK(session==BIT1 && tpl==TPL_APPLICATION);
}
int main(int argc,char **argv) {
  CHECK(argc==2);
  FILE *s=fopen(argv[1],"rb");
  CHECK(s && !fseek(s,0,SEEK_END));
  bytes=(UINTN)ftell(s);
  CHECK(bytes<=max_image && bytes>=68);
  stock=malloc(bytes);android=malloc(max_image);
  rewind(s);CHECK(stock && android && fread(stock,1,bytes,s)==bytes); fclose(s);
  gBS->HandleProtocol=handle;gBS->LocateProtocol=locate;
  gBS->AllocatePages=allocate;gBS->FreePages=release;
  gBS->LoadImage=load_image;gBS->StartImage=start_image;
  volume.OpenVolume=open_volume;root.Open=open_file;root.Close=file.Close=close_file;
  file.GetInfo=get_info;file.Read=read_android;
  handoff.Profile=TB_MENU_PROFILE;handoff.Dtb=0xb7000000;handoff.DtbBytes=0x12000;
  handoff.InitrdStart=0xb751c000;handoff.InitrdEnd=0xb8000000;
  CHECK(Tb710fuBootVolume()==mBootVolume);
  INTN timeout=0;
  CHECK(Tb710fuTargetReady(mBootVolume,&timeout) && timeout==3 && !reads && !starts && !loads);
  verify_android();
  int *bad[]={&missing_loader,&missing_toml,&missing_protocol};
  for(UINTN i=0;i<ARRAY_SIZE(bad);i++){
    *bad[i]=1;CHECK(!Tb710fuTargetReady(mBootVolume,NULL));
    CHECK(Tb710fuStartTarget(mBootVolume)==EFI_NOT_FOUND && !starts && !loads);
    verify_android();*bad[i]=0;
  }
  config_result=EFI_COMPROMISED_DATA;
  CHECK(Tb710fuStartTarget(mBootVolume)==EFI_NOT_FOUND && !loads);
  verify_android();config_result=EFI_SUCCESS;
  load_result=EFI_LOAD_ERROR;
  CHECK(Tb710fuStartTarget(mBootVolume)==EFI_LOAD_ERROR && loads==1 && !starts);
  verify_android();load_result=EFI_SUCCESS;
  start_result=EFI_COMPROMISED_DATA;
  CHECK(Tb710fuStartTarget(mBootVolume)==EFI_COMPROMISED_DATA && starts==1);
  verify_android();start_result=EFI_SUCCESS;
  CHECK(Tb710fuStartTarget(mBootVolume)==EFI_ABORTED && starts==2);
  verify_android();
  memset(&request,0,sizeof(request));mAndroidHandoffRequested=FALSE;
  request.Base=TB_ANDROID_LOAD_ADDR;
  missing_android=1; CHECK(EFI_ERROR(BootAndroidHandoff()));missing_android=0;
  fail_pages=1;CHECK(EFI_ERROR(BootAndroidHandoff()));fail_pages=0;
  corrupt=1;CHECK(EFI_ERROR(BootAndroidHandoff()));corrupt=0;
  CHECK(pages==8 && reads==8 && free_pages==0);
  short_read=1;CHECK(EFI_ERROR(BootAndroidHandoff()));short_read=0;
  CHECK(free_pages==1 && pages==9 && reads==9);
  UINT64 saved_dtb=handoff.Dtb;
  handoff.Dtb=0;CHECK(EFI_ERROR(BootAndroidHandoff()));
  CHECK(!request.Magic && !mAndroidHandoffRequested && cleanups==8);
  CHECK(starts==2 && loads==3 && info_reads>=8);
  handoff.Dtb=saved_dtb;
  verify_usb_stop();
  verify_image_layout();
  printf("PASS %u GiB: 8 Android routes, variable Images, legacy launcher, EP0 halt, timeout and retry, 0 Android calls into TBMEM\n",
         TB710FU_RAM_GIB);
  free(stock);free(android);return 0;
}
