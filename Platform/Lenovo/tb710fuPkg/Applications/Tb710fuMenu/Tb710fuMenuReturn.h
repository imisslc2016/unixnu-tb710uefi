/** @file
  A one-shot choice for the cold-reset fallback. Only touch the existing
  record on the ESP that supplied MENU.EFI. Read old menu-only requests too.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/
#ifndef TB710FU_MENU_RETURN_H
#define TB710FU_MENU_RETURN_H

#include <Uefi.h>
#include <Guid/FileInfo.h>
#include <Protocol/SimpleFileSystem.h>
#include <Library/BaseMemoryLib.h>
#include <Library/UefiBootServicesTableLib.h>

typedef enum {
  TbReturnError,
  TbReturnAbsent,
  TbReturnIdle,
  TbReturnPending,
  TbReturnAndroid,
  TbReturnTarget
} TB_RETURN_STATE;

// Old ESP images have two TBMENU00 tags enclosing 4080 zero bytes.
// New retry tags bind the selected OS to both the menu and the RAM profile.
// Unknown, mismatched or partially updated records can never start a payload.
#if TB710FU_MACOS
#define TB_RETRY_OS  "M"
#else
#define TB_RETRY_OS  "L"
#endif
#if TB710FU_RAM_GIB == 12
#define TB_RETRY_PROFILE  TB_RETRY_OS "12"
#elif TB710FU_RAM_GIB == 8
#define TB_RETRY_PROFILE  TB_RETRY_OS "08"
#else
#error Unsupported RAM profile
#endif

STATIC
CONST CHAR8 *
TbReturnTag (TB_RETURN_STATE State)
{
  switch (State) {
    case TbReturnIdle:    return "TBMENU00";
    case TbReturnPending: return "TBMENU01";
    case TbReturnAndroid: return "TBRT" TB_RETRY_PROFILE "A";
    case TbReturnTarget:  return "TBRT" TB_RETRY_PROFILE TB_RETRY_OS;
    default:              return NULL;
  }
}

STATIC
TB_RETURN_STATE
TbMenuRecord (
  IN EFI_HANDLE       Volume,
  IN TB_RETURN_STATE  From,
  IN TB_RETURN_STATE  To
  )
{
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *Fs;
  EFI_FILE_PROTOCOL              *Root;
  EFI_FILE_PROTOCOL              *File;
  EFI_STATUS                     Status;
  EFI_STATUS                     Closed;
  UINT8                          Data[4096];
  UINTN                          Size;
  UINTN                          Index;
  TB_RETURN_STATE                State;
  BOOLEAN                        Update = To != TbReturnError;
  union {
    EFI_FILE_INFO Info;
    UINT8         Space[256];
  } Meta;

  if ((Volume == NULL) ||
      (gBS->HandleProtocol (Volume, &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs) != EFI_SUCCESS) ||
      (Fs->OpenVolume (Fs, &Root) != EFI_SUCCESS)) {
    return TbReturnError;
  }
  Status = Root->Open (Root, &File, L"\\EFI\\TB710FU\\STATE\\MENU.RTN",
                       EFI_FILE_MODE_READ | (Update ? EFI_FILE_MODE_WRITE : 0), 0);
  Closed = Root->Close (Root);
  if (Status != EFI_SUCCESS) {
    return ((Status == EFI_NOT_FOUND) && (Closed == EFI_SUCCESS)) ? TbReturnAbsent : TbReturnError;
  }

  State = TbReturnError;
  Size = sizeof (Meta);
  if ((Closed != EFI_SUCCESS) ||
      (File->GetInfo (File, &gEfiFileInfoGuid, &Size, &Meta) != EFI_SUCCESS) ||
      (Size < SIZE_OF_EFI_FILE_INFO) || (Size > sizeof (Meta)) ||
      (Meta.Info.FileSize != sizeof (Data)) ||
      ((Meta.Info.Attribute & EFI_FILE_DIRECTORY) != 0) ||
      (Update && ((Meta.Info.Attribute & EFI_FILE_READ_ONLY) != 0))) {
    goto Done;
  }
  Size = sizeof (Data);
  if ((File->Read (File, &Size, Data) != EFI_SUCCESS) || (Size != sizeof (Data)) ||
      (CompareMem (Data, Data + sizeof (Data) - 8, 8) != 0) ||
      (Data[0] != 'T')) {
    goto Done;
  }
  for (State = TbReturnIdle; State <= TbReturnTarget; State++) {
    if (CompareMem (Data, TbReturnTag (State), 8) == 0) {
      break;
    }
  }
  if (State > TbReturnTarget) {
    State = TbReturnError;
    goto Done;
  }
  for (Index = 8; Index < sizeof (Data) - 8; Index++) {
    if (Data[Index] != 0) {
      State = TbReturnError;
      goto Done;
    }
  }
  if (Update) {
    // Compare under the writable handle too. Never overwrite a foreign tag.
    TB_RETURN_STATE Seen = State;
    State = TbReturnError;
    if ((Seen != From) || (TbReturnTag (To) == NULL) ||
        ((From == TbReturnIdle) == (To == TbReturnIdle)) ||
        (File->SetPosition (File, 0) != EFI_SUCCESS)) {
      goto Done;
    }
    CopyMem (Data, TbReturnTag (To), 8);
    CopyMem (Data + sizeof (Data) - 8, Data, 8);
    if ((File->Write (File, &Size, Data) != EFI_SUCCESS) || (Size != sizeof (Data)) ||
        (File->Flush (File) != EFI_SUCCESS)) {
      goto Done;
    }
    State = To;
  }
Done:
  return (File->Close (File) == EFI_SUCCESS) ? State : TbReturnError;
}

STATIC
TB_RETURN_STATE
TbReadReturn (EFI_HANDLE Volume)
{
  return TbMenuRecord (Volume, TbReturnError, TbReturnError);
}

STATIC
BOOLEAN
TbArmReturn (EFI_HANDLE Volume, TB_RETURN_STATE Choice)
{
  if ((Choice < TbReturnPending) || (Choice > TbReturnTarget)) {
    return FALSE;
  }
  return (TbMenuRecord (Volume, TbReturnIdle, Choice) == Choice) &&
         (TbReadReturn (Volume) == Choice);
}

STATIC
BOOLEAN
TbClearReturn (EFI_HANDLE Volume, TB_RETURN_STATE Expected)
{
  return (TbMenuRecord (Volume, Expected, TbReturnIdle) == TbReturnIdle) &&
         (TbReadReturn (Volume) == TbReturnIdle);
}

// Only return a boot target after flushing and independently reopening
// the cleared file. A failed consume leaves the picker in manual mode.
STATIC
TB_RETURN_STATE
TbTakeReturn (EFI_HANDLE Volume)
{
  TB_RETURN_STATE State = TbReadReturn (Volume);
  if ((State >= TbReturnPending) && !TbClearReturn (Volume, State)) {
    return TbReturnError;
  }
  return State;
}

#endif
