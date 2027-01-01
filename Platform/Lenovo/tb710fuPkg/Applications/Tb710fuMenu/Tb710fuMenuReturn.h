/** @file
  One-shot return to the picker after a charger DSP reset. Only use the
  existing record on the ESP that supplied MENU.EFI. Never create a file.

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
  TbReturnPending
} TB_RETURN_STATE;

// A single preallocated 4 KiB file. Matching eight-byte tags enclose
// 4080 zero bytes. A torn transition must never authorize an OS boot.
STATIC
TB_RETURN_STATE
TbMenuRecord (
  IN EFI_HANDLE Volume,
  IN BOOLEAN    Update,
  IN BOOLEAN    Arm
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
      (CompareMem (Data, "TBMENU0", 7) != 0) || ((Data[7] != '0') && (Data[7] != '1'))) {
    goto Done;
  }
  for (Index = 8; Index < sizeof (Data) - 8; Index++) {
    if (Data[Index] != 0) {
      goto Done;
    }
  }
  if (Update) {
    // Verify again under the writable handle. Only change the opposite state.
    if ((Data[7] != (Arm ? '0' : '1')) || (File->SetPosition (File, 0) != EFI_SUCCESS)) {
      goto Done;
    }
    Data[7] = Data[sizeof (Data) - 1] = Arm ? '1' : '0';
    if ((File->Write (File, &Size, Data) != EFI_SUCCESS) || (Size != sizeof (Data)) ||
        (File->Flush (File) != EFI_SUCCESS)) {
      goto Done;
    }
  }
  State = (Data[7] == '1') ? TbReturnPending : TbReturnIdle;
Done:
  return (File->Close (File) == EFI_SUCCESS) ? State : TbReturnError;
}

// Arm returns write confirmation. Consume returns the decision to hold
// the menu, even if clearing or verifying a pending record fails.
STATIC
BOOLEAN
TbMenuReturn (
  IN EFI_HANDLE Volume,
  IN BOOLEAN    Arm
  )
{
  TB_RETURN_STATE Expected = Arm ? TbReturnPending : TbReturnIdle;
  if (!Arm) {
    TB_RETURN_STATE State = TbMenuRecord (Volume, FALSE, FALSE);
    if (State != TbReturnPending) {
      return State == TbReturnError;
    }
  }
  if ((TbMenuRecord (Volume, TRUE, Arm) != Expected) ||
      (TbMenuRecord (Volume, FALSE, FALSE) != Expected)) {
    return !Arm;
  }
  return TRUE;
}

#endif
