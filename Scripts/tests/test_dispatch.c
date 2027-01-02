/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Host replay of the real ESP target and Android dispatch. No firmware I/O.
 * android.inc is the unmodified range StockAndroidImage..BootAndroidHandoff
 * of Applications/Tb710fuMenu/Tb710fuMenu.c.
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
_Static_assert(TB_ANDROID_LOAD_ADDR == 0x90000000 && TB_ANDROID_LOAD_MAX == 0x2400000, "Android address");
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
    open_size=bytes;return missing_android?EFI_NOT_FOUND:EFI_SUCCESS;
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
  CHECK(f==&file && *len==bytes && data==android && open_size==bytes);
  memcpy(data,stock,*len); if(corrupt) ((UINT8 *)data)[56]^=1; ++reads; return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI allocate(EFI_ALLOCATE_TYPE a,EFI_MEMORY_TYPE type,UINTN n,EFI_PHYSICAL_ADDRESS *addr) {
  CHECK(a==AllocateAddress && type==EfiLoaderData && n==EFI_SIZE_TO_PAGES(TB_ANDROID_LOAD_MAX));
  CHECK(*addr==(UINT64)(UINTN)android);
  if(fail_pages) return EFI_OUT_OF_RESOURCES;
  ++pages;return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI release(EFI_PHYSICAL_ADDRESS addr,UINTN n) {
  CHECK(addr==(UINT64)(UINTN)android && n==EFI_SIZE_TO_PAGES(TB_ANDROID_LOAD_MAX));
  ++free_pages; return EFI_SUCCESS;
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
#define TB_HANDOFF (&handoff)
#define TB_REQUEST (&request)
#define TB_ANDROID_LOAD_ADDR ((UINT64)(UINTN)android)
#define AsciiSPrint(...) ((void)0)
#define SerialPrint(...) ((void)0)
#define MemoryFence() ((void)0)
#define CleanupGraphics() (++cleanups)
#define TbReturnAndroid 0
#define PrepareHandoff(...) TRUE
#define QuiesceAndroidUsb() ((CONST CHAR16 *)NULL)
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

static void verify_android(void) {
  TB_ANDROID_HANDOFF before=handoff;
  UINTN load_before=loads,start_before=starts;
  memset(&request,0,sizeof(request));
  mAndroidHandoffRequested=FALSE;
  CHECK(Tb710fuPayloadPresent(mBootVolume,TB_ANDROID_PATH));
  CHECK(BootAndroidHandoff()==EFI_SUCCESS && mAndroidHandoffRequested);
  CHECK(request.Entry==TB_ANDROID_LOAD_ADDR+4 && request.Base==TB_ANDROID_LOAD_ADDR);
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
  CHECK(bytes<=TB_ANDROID_LOAD_MAX && bytes>=64);
  stock=malloc(bytes);android=malloc(TB_ANDROID_LOAD_MAX);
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
  missing_android=1; CHECK(EFI_ERROR(BootAndroidHandoff()));missing_android=0;
  fail_pages=1;CHECK(EFI_ERROR(BootAndroidHandoff()));fail_pages=0;
  corrupt=1;CHECK(EFI_ERROR(BootAndroidHandoff()));corrupt=0;
  CHECK(free_pages==1 && pages==9 && reads==9);
  UINT64 saved_dtb=handoff.Dtb;
  handoff.Dtb=0;CHECK(EFI_ERROR(BootAndroidHandoff()));
  CHECK(!request.Magic && !mAndroidHandoffRequested && cleanups==8);
  CHECK(starts==2 && loads==3 && info_reads>=8);
  handoff.Dtb=saved_dtb;
  verify_usb_stop();
  printf("PASS %u GiB: 8 Android routes, 4 rejected images or handoffs, EP0 halt, timeout and retry, 0 Android calls into TBMEM\n",
         TB710FU_RAM_GIB);
  free(stock);free(android);return 0;
}
