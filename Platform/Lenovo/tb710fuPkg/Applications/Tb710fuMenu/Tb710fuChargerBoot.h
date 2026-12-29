/** @file
  Resolve the current ABL boot intent when PON still indicates cable insertion.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/
#ifndef TB710FU_CHARGER_BOOT_H
#define TB710FU_CHARGER_BOOT_H

typedef enum {
  TbBootUnspecified,
  TbBootNormal,
  TbBootKeepCharger
} TB_BOOT_INTENT;

// The caller supplies a single argument (or one bootconfig line). Do not
// treat a prefix, a substring in another option or conflicting modes as normal.
STATIC
TB_BOOT_INTENT
TbBootField (
  IN CONST CHAR8 *Text,
  IN UINTN       Size
  )
{
  STATIC CONST CHAR8 Mode[]   = "androidboot.mode";
  STATIC CONST CHAR8 Reason[] = "androidboot.bootreason";
  BOOLEAN IsMode;
  UINTN   Pos;

  while ((Size != 0) && ((*Text == ' ') || (*Text == '\t'))) {
    Text++;
    Size--;
  }
  IsMode = (Size >= sizeof (Mode) - 1) &&
           (CompareMem (Text, Mode, sizeof (Mode) - 1) == 0);
  if (!IsMode && ((Size < sizeof (Reason) - 1) ||
      (CompareMem (Text, Reason, sizeof (Reason) - 1) != 0))) {
    return TbBootUnspecified;
  }
  Pos = IsMode ? sizeof (Mode) - 1 : sizeof (Reason) - 1;
  if ((Pos < Size) && (Text[Pos] != '=') && (Text[Pos] != ' ') && (Text[Pos] != '\t')) {
    return TbBootUnspecified;
  }
  while ((Pos < Size) && ((Text[Pos] == ' ') || (Text[Pos] == '\t'))) {
    Pos++;
  }
  if ((Pos == Size) || (Text[Pos++] != '=')) {
    return TbBootKeepCharger;
  }
  while ((Pos < Size) && ((Text[Pos] == ' ') || (Text[Pos] == '\t'))) {
    Pos++;
  }
  while ((Size > Pos) && ((Text[Size-1] == ' ') || (Text[Size-1] == '\t') ||
                          (Text[Size-1] == '\r'))) {
    Size--;
  }
  if ((Size - Pos >= 2) && (Text[Pos] == '"') && (Text[Size-1] == '"')) {
    Pos++;
    Size--;
  }
  if (IsMode) {
    return ((Size - Pos == 6) && (CompareMem (Text + Pos, "normal", 6) == 0)) ?
           TbBootNormal : TbBootKeepCharger;
  }
  if (((Size - Pos == 6) && (CompareMem (Text + Pos, "reboot", 6) == 0)) ||
      ((Size - Pos == 8) && (CompareMem (Text + Pos, "powerkey", 8) == 0))) {
    return TbBootNormal;
  }
  if (((Size - Pos >= 7) && (CompareMem (Text + Pos, "charger", 7) == 0)) ||
      ((Size - Pos == 3) && (CompareMem (Text + Pos, "usb", 3) == 0))) {
    return TbBootKeepCharger;
  }
  return TbBootUnspecified;
}

STATIC
TB_BOOT_INTENT
TbScanBootFields (
  IN CONST CHAR8 *Text,
  IN UINTN       Size,
  IN BOOLEAN     Lines
  )
{
  UINTN Start = 0;
  UINTN Pos;
  BOOLEAN Quoted = FALSE;
  TB_BOOT_INTENT Result = TbBootUnspecified;

  for (Pos = 0; Pos <= Size; Pos++) {
    if (Pos != Size) {
      if (Text[Pos] == 0) {
        return TbBootKeepCharger;
      }
      if (Text[Pos] == '"') {
        Quoted = !Quoted;
      }
      if (Lines ? (Text[Pos] != '\n') :
          (Quoted || ((Text[Pos] != ' ') && (Text[Pos] != '\t')))) {
        continue;
      }
    }
    TB_BOOT_INTENT Field = TbBootField (Text + Start, Pos - Start);
    if (Field > Result) {
      Result = Field;
    }
    Start = Pos + 1;
  }
  return Quoted ? TbBootKeepCharger : Result;
}

// Android 12+ can move androidboot.* from /chosen/bootargs to the
// checksum-protected bootconfig trailer. Ignore unrelated initrd contents.
STATIC
TB_BOOT_INTENT
TbInitrdIntent (
  IN CONST UINT8 *Initrd,
  IN UINTN       Size
  )
{
  STATIC CONST CHAR8 Magic[] = "#BOOTCONFIG\n";
  UINTN  End = Size;
  UINTN  Pos;
  UINT32 Length;
  UINT32 Checksum;
  UINT32 Sum = 0;
  if ((Initrd == NULL) || (Size < 20)) {
    return TbBootUnspecified;
  }
  while ((End > 20) && (Size - End < 3) && (Initrd[End-1] == 0)) {
    End--;
  }
  if (CompareMem (Initrd + End - 12, Magic, 12) != 0) {
    return TbBootUnspecified;
  }
  End -= 20;
  CopyMem (&Length, Initrd + End, 4);
  CopyMem (&Checksum, Initrd + End + 4, 4);
  if ((Length == 0) || (Length > End) || (Length > 32768U)) {
    return TbBootKeepCharger;
  }
  for (Pos = End - Length; Pos < End; Pos++) {
    Sum += Initrd[Pos];
  }
  if (Sum != Checksum) {
    return TbBootKeepCharger;
  }
  Pos = End - Length;
  while ((End > Pos) && (Initrd[End-1] == 0)) {
    End--;
  }
  return TbScanBootFields ((CONST CHAR8 *)Initrd + Pos, End - Pos, TRUE);
}

STATIC
BOOLEAN
MenuExplicitBoot (
  IN CONST CHAR8 *Args,
  IN UINTN       Len,
  IN TB_BOOT_INTENT Config
  )
{
  TB_BOOT_INTENT Cmd = TbBootUnspecified;
  if (Args != NULL) {
    if ((Len == 0) || (Args[Len - 1] != 0)) {
      return FALSE;
    }
    Cmd = TbScanBootFields (Args, Len - 1, FALSE);
  }
  return (Cmd != TbBootKeepCharger) && (Config != TbBootKeepCharger) &&
         ((Cmd == TbBootNormal) || (Config == TbBootNormal));
}

#endif
