/** @file
  Persistent UEFI menu configuration on the ESP that supplied MENU.EFI.
  Currently stores whether off-mode charging detection is enabled.
  Missing config defaults to off-mode charging enabled (existing behavior).

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/
#ifndef TB710FU_MENU_CONFIG_H
#define TB710FU_MENU_CONFIG_H

#include <Uefi.h>
#include <Guid/FileInfo.h>
#include <Protocol/SimpleFileSystem.h>
#include <Library/BaseMemoryLib.h>
#include <Library/UefiBootServicesTableLib.h>

typedef enum {
  TbCfgError,
  TbCfgAbsent,
  TbCfgChargerOff,
  TbCfgChargerOn
} TB_CHARGER_CONFIG;

STATIC
CONST CHAR8 *
TbChargerConfigTag (
  IN TB_CHARGER_CONFIG  State
  )
{
  switch (State) {
    case TbCfgChargerOff: return "TBCFG000";
    case TbCfgChargerOn:  return "TBCFG001";
    default:              return NULL;
  }
}

STATIC
TB_CHARGER_CONFIG
TbParseChargerConfig (
  IN CONST UINT8  Data[4096]
  )
{
  UINTN              Index;
  TB_CHARGER_CONFIG  State;

  if ((CompareMem (Data, Data + 4096 - 8, 8) != 0) || (Data[0] != 'T')) {
    return TbCfgError;
  }
  for (State = TbCfgChargerOff; State <= TbCfgChargerOn; State++) {
    if (CompareMem (Data, TbChargerConfigTag (State), 8) == 0) {
      break;
    }
  }
  if (State > TbCfgChargerOn) {
    return TbCfgError;
  }
  for (Index = 8; Index < 4096 - 8; Index++) {
    if (Data[Index] != 0) {
      return TbCfgError;
    }
  }
  return State;
}

STATIC
BOOLEAN
TbIsExistingDir (
  IN EFI_FILE_PROTOCOL  *Root,
  IN CHAR16             *Path,
  OUT BOOLEAN           *Absent OPTIONAL
  )
{
  EFI_FILE_PROTOCOL  *Dir;
  EFI_STATUS         Status;
  EFI_STATUS         Closed;
  UINTN              Size;
  BOOLEAN            IsDir = FALSE;
  union {
    EFI_FILE_INFO  Info;
    UINT8          Space[256];
  } Meta;

  if (Absent != NULL) {
    *Absent = FALSE;
  }
  Status = Root->Open (Root, &Dir, Path, EFI_FILE_MODE_READ, 0);
  if (Status != EFI_SUCCESS) {
    if ((Status == EFI_NOT_FOUND) && (Absent != NULL)) {
      *Absent = TRUE;
    }
    return FALSE;
  }
  Size = sizeof (Meta);
  if ((Dir->GetInfo (Dir, &gEfiFileInfoGuid, &Size, &Meta) == EFI_SUCCESS) &&
      (Size >= SIZE_OF_EFI_FILE_INFO) && (Size <= sizeof (Meta)) &&
      ((Meta.Info.Attribute & EFI_FILE_DIRECTORY) != 0)) {
    IsDir = TRUE;
  }
  Closed = Dir->Close (Dir);
  return IsDir && (Closed == EFI_SUCCESS);
}

STATIC
BOOLEAN
TbEnsureConfigDir (
  IN EFI_FILE_PROTOCOL  *Root
  )
{
  BOOLEAN            Absent = FALSE;
  EFI_FILE_PROTOCOL  *Dir;
  EFI_STATUS         FlushStatus;
  EFI_STATUS         CloseStatus;

  if (TbIsExistingDir (Root, L"\\EFI\\TB710FU\\STATE", &Absent)) {
    return TRUE;
  }
  if (!Absent || !TbIsExistingDir (Root, L"\\EFI\\TB710FU", NULL)) {
    return FALSE;
  }
  if (Root->Open (
        Root,
        &Dir,
        L"\\EFI\\TB710FU\\STATE",
        EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE,
        EFI_FILE_DIRECTORY
        ) != EFI_SUCCESS) {
    return FALSE;
  }
  FlushStatus = Dir->Flush (Dir);
  CloseStatus = Dir->Close (Dir);
  return (FlushStatus == EFI_SUCCESS) && (CloseStatus == EFI_SUCCESS);
}

STATIC
TB_CHARGER_CONFIG
TbReadChargerConfig (
  IN EFI_HANDLE  Volume
  )
{
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Fs;
  EFI_FILE_PROTOCOL                *Root;
  EFI_FILE_PROTOCOL                *File;
  EFI_STATUS                       Status;
  EFI_STATUS                       Closed;
  UINT8                            Data[4096];
  UINTN                            Size;
  TB_CHARGER_CONFIG                State;
  union {
    EFI_FILE_INFO  Info;
    UINT8          Space[256];
  } Meta;

  if ((Volume == NULL) ||
      (gBS->HandleProtocol (Volume, &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs) != EFI_SUCCESS) ||
      (Fs->OpenVolume (Fs, &Root) != EFI_SUCCESS)) {
    return TbCfgError;
  }
  Status = Root->Open (Root, &File, L"\\EFI\\TB710FU\\STATE\\MENU.CFG", EFI_FILE_MODE_READ, 0);
  Closed = Root->Close (Root);
  if (Status != EFI_SUCCESS) {
    return ((Status == EFI_NOT_FOUND) && (Closed == EFI_SUCCESS)) ? TbCfgAbsent : TbCfgError;
  }

  State = TbCfgError;
  Size  = sizeof (Meta);
  if ((Closed != EFI_SUCCESS) ||
      (File->GetInfo (File, &gEfiFileInfoGuid, &Size, &Meta) != EFI_SUCCESS) ||
      (Size < SIZE_OF_EFI_FILE_INFO) || (Size > sizeof (Meta)) ||
      (Meta.Info.FileSize != sizeof (Data)) ||
      ((Meta.Info.Attribute & EFI_FILE_DIRECTORY) != 0)) {
    goto Done;
  }
  Size = sizeof (Data);
  if ((File->Read (File, &Size, Data) != EFI_SUCCESS) || (Size != sizeof (Data))) {
    goto Done;
  }
  State = TbParseChargerConfig (Data);
Done:
  return (File->Close (File) == EFI_SUCCESS) ? State : TbCfgError;
}

STATIC
BOOLEAN
TbWriteChargerConfig (
  IN EFI_HANDLE  Volume,
  IN BOOLEAN     ChargerEnabled
  )
{
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Fs;
  EFI_FILE_PROTOCOL                *Root;
  EFI_FILE_PROTOCOL                *File = NULL;
  EFI_STATUS                       Status;
  EFI_STATUS                       RootClosed;
  EFI_STATUS                       FileClosed;
  UINT8                            Data[4096];
  UINTN                            Size;
  TB_CHARGER_CONFIG                Target = ChargerEnabled ? TbCfgChargerOn : TbCfgChargerOff;
  CONST CHAR8                      *Tag   = TbChargerConfigTag (Target);
  BOOLEAN                          Written = FALSE;
  union {
    EFI_FILE_INFO  Info;
    UINT8          Space[256];
  } Meta;

  if ((Volume == NULL) || (Tag == NULL) ||
      (gBS->HandleProtocol (Volume, &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs) != EFI_SUCCESS) ||
      (Fs->OpenVolume (Fs, &Root) != EFI_SUCCESS)) {
    return FALSE;
  }

  Status = Root->Open (
             Root,
             &File,
             L"\\EFI\\TB710FU\\STATE\\MENU.CFG",
             EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE,
             0
             );
  if (Status == EFI_SUCCESS) {
    TB_CHARGER_CONFIG  Seen;

    RootClosed = Root->Close (Root);
    Root       = NULL;
    Size       = sizeof (Meta);
    if ((RootClosed != EFI_SUCCESS) ||
        (File->GetInfo (File, &gEfiFileInfoGuid, &Size, &Meta) != EFI_SUCCESS) ||
        (Size < SIZE_OF_EFI_FILE_INFO) || (Size > sizeof (Meta)) ||
        (Meta.Info.FileSize != sizeof (Data)) ||
        ((Meta.Info.Attribute & (EFI_FILE_DIRECTORY | EFI_FILE_READ_ONLY)) != 0)) {
      goto Done;
    }
    Size = sizeof (Data);
    if ((File->Read (File, &Size, Data) != EFI_SUCCESS) || (Size != sizeof (Data))) {
      goto Done;
    }
    Seen = TbParseChargerConfig (Data);
    if (Seen == TbCfgError) {
      goto Done;
    }
    if (Seen == Target) {
      Written = TRUE;
      goto Done;
    }
    if (File->SetPosition (File, 0) != EFI_SUCCESS) {
      goto Done;
    }
    CopyMem (Data, Tag, 8);
    CopyMem (Data + sizeof (Data) - 8, Tag, 8);
    Size = sizeof (Data);
    if ((File->Write (File, &Size, Data) == EFI_SUCCESS) &&
        (Size == sizeof (Data)) &&
        (File->Flush (File) == EFI_SUCCESS)) {
      Written = TRUE;
    }
  } else if (Status == EFI_NOT_FOUND) {
    if (!TbEnsureConfigDir (Root)) {
      RootClosed = Root->Close (Root);
      Root       = NULL;
      goto Done;
    }
    Status     = Root->Open (
                   Root,
                   &File,
                   L"\\EFI\\TB710FU\\STATE\\MENU.CFG",
                   EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE,
                   0
                   );
    RootClosed = Root->Close (Root);
    Root       = NULL;
    if ((Status != EFI_SUCCESS) || (RootClosed != EFI_SUCCESS)) {
      goto Done;
    }
    ZeroMem (Data, sizeof (Data));
    CopyMem (Data, Tag, 8);
    CopyMem (Data + sizeof (Data) - 8, Tag, 8);
    Size = sizeof (Data);
    if ((File->Write (File, &Size, Data) == EFI_SUCCESS) &&
        (Size == sizeof (Data)) &&
        (File->Flush (File) == EFI_SUCCESS)) {
      Written = TRUE;
    }
  } else {
    RootClosed = Root->Close (Root);
    Root       = NULL;
  }

Done:
  FileClosed = (File != NULL) ? File->Close (File) : EFI_SUCCESS;
  if (Root != NULL) {
    RootClosed = Root->Close (Root);
  }
  if (!Written || (FileClosed != EFI_SUCCESS) || (RootClosed != EFI_SUCCESS)) {
    return FALSE;
  }
  return TbReadChargerConfig (Volume) == Target;
}

#endif
