/** Populate the Apple device tree in the macOS loader's own buffer.
    SPDX-License-Identifier: BSD-2-Clause-Patent
**/
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/Tb710fuMemoryLib.h>

enum { DramBase, DramSize, WindowSize, Excluded, Outside, Kept, SlotCount };
STATIC CONST CHAR8 *CONST mKeys[SlotCount] = {
  "dram-base", "dram-size", "darwinboot-memory-size", "darwinboot-memory-excluded",
  "darwinboot-memory-outside", "darwinboot-memory-outside-kept"
};

STATIC CONST UINT64 mKeep[] = {
  0xA6100000ULL, 0xF00000ULL,  // DBI
  0xD0000000ULL, 0x10000ULL,   // Audio DMA
  TB_HIGH_BASE,  0x200000ULL   // High-bank prefix
};

typedef struct {
  BOOLEAN Seen;
  UINT8   *Values[SlotCount];
} TB_CHOSEN;

STATIC BOOLEAN
Inspect (UINT8 *Tree, UINTN Size, UINTN *Pos, UINTN Depth, TB_CHOSEN *Chosen)
{
  UINT32 Props;
  UINT32 Children;
  UINT32 Length;
  UINTN Id;
  UINTN I;
  UINTN Found;
  CONST CHAR8 *Key;
  BOOLEAN IsChosen;
  BOOLEAN Named;

  if ((Depth > 32) || (*Pos > Size) || (Size - *Pos < 8)) { return FALSE; }
  Props    = ReadUnaligned32 ((CONST UINT32 *)(Tree + *Pos));
  Children = ReadUnaligned32 ((CONST UINT32 *)(Tree + *Pos + 4));
  *Pos += 8;
  IsChosen = Named = FALSE;
  Found = 0;
  for (I = 0; I < Props; ++I) {
    if ((Size - *Pos < 36) || (ScanMem8 (Tree + *Pos, 32, 0) == NULL)) { return FALSE; }
    Key = (CONST CHAR8 *)(Tree + *Pos);
    Length = ReadUnaligned32 ((CONST UINT32 *)(Tree + *Pos + 32));
    *Pos += 36;
    if ((UINTN)Length > Size - *Pos) { return FALSE; }
    if (AsciiStrCmp (Key, "name") == 0) {
      if (Named) { return FALSE; }
      Named = TRUE;
      IsChosen = (Depth == 1) && (Length == 7) && (CompareMem (Tree + *Pos, "chosen", 7) == 0);
    }
    for (Id = 0; Id < SlotCount; ++Id) {
      if (AsciiStrCmp (Key, mKeys[Id]) != 0) { continue; }
      if ((Depth != 1) || (Chosen->Values[Id] != NULL)) { return FALSE; }
      if (Id == Kept) {
        if ((Length != sizeof (mKeep)) || (CompareMem (Tree + *Pos, mKeep, Length) != 0)) {
          return FALSE;
        }
      } else if ((Id == Excluded) || (Id == Outside)) {
        if ((Length != 64 * 16) || !IsZeroBuffer (Tree + *Pos, Length)) { return FALSE; }
      } else if (Length != sizeof (UINT64)) {
        return FALSE;
      }
      Chosen->Values[Id] = Tree + *Pos;
      ++Found;
    }
    *Pos += ALIGN_VALUE ((UINTN)Length, 4);
    if (*Pos > Size) { return FALSE; }
  }
  if (IsChosen) {
    if (Chosen->Seen || (Found != SlotCount)) { return FALSE; }
    Chosen->Seen = TRUE;
  } else if (Found != 0) {
    return FALSE;
  }
  for (I = 0; I < Children; ++I) {
    if (!Inspect (Tree, Size, Pos, Depth + 1, Chosen)) { return FALSE; }
  }
  return TRUE;
}

STATIC BOOLEAN
ArgsValid (CONST CHAR8 *Args)
{
  UINTN Len;
  UINTN Found;
  Found = 0;
  if ((Args == NULL) || (AsciiStrnLenS (Args, 1020) >= 1020)) { return FALSE; }
  while (*Args != 0) {
    if (*Args == ' ') { ++Args; continue; }
    for (Len = 0; (Args[Len] != 0) && (Args[Len] != ' '); ++Len) {
      if ((Args[Len] < 0x21) || (Args[Len] > 0x7e)) { return FALSE; }
    }
    if (AsciiStrnCmp (Args, "outside-bs=", 11) == 0) {
      if ((Len != 12) || (Args[11] != '0') || (Found & 1)) { return FALSE; }
      Found |= 1;
    } else if (AsciiStrnCmp (Args, "outside-splash-tail=", 20) == 0) {
      if ((Len != 21) || (Args[20] != '0') || (Found & 2)) { return FALSE; }
      Found |= 2;
    } else if ((AsciiStrnCmp (Args, "outside-unused-pil=", 19) == 0) ||
               (AsciiStrnCmp (Args, "memory-outside=", 15) == 0) ||
               (AsciiStrnCmp (Args, "window-auto=", 12) == 0) ||
               (AsciiStrnCmp (Args, "payload-disk-outside=", 21) == 0)) {
      return FALSE;
    }
    Args += Len;
  }
  return Found == 3;
}

BOOLEAN
TbMemoryAdt (CONST TB_MEMORY_PLAN *Plan, UINT8 *Tree, UINTN Size,
             CONST CHAR8 *Arguments, UINTN OutsideOffset)
{
  TB_CHOSEN Chosen;
  UINTN Pos;
  UINT64 End;
  UINT64 Base;
  UINT64 Span;
  UINT64 Window;

  if ((Plan == NULL) || (Tree == NULL) || (Size > SIZE_16MB) ||
      ((Plan->RamGiB != 8) && (Plan->RamGiB != 12)) || (OutsideOffset >= Size) ||
      !ArgsValid (Arguments)) { return FALSE; }
  End = Plan->HighEnd;
  if ((End < TB_HIGH_BASE + SIZE_1GB) || ((End & (SIZE_2MB - 1)) != 0) ||
      (End > ((Plan->RamGiB == 8) ? TB_HIGH_END_8 : TB_HIGH_END_12))) {
    return FALSE;
  }
  Pos = 0;
  ZeroMem (&Chosen, sizeof (Chosen));
  if (!Inspect (Tree, Size, &Pos, 0, &Chosen) || (Pos != Size) || !Chosen.Seen ||
      (Tree + OutsideOffset != Chosen.Values[Outside])) {
    return FALSE;
  }
  // Match the board-specific ADT before modifying any field. The 8 GiB
  // board has its own CPU topology, which this loader never substitutes.
  Base = TB_LOW_BASE;
  Window = ((Plan->RamGiB == 8) ? TB_HIGH_END_8 : TB_HIGH_END_12) - TB_HIGH_BASE;
  Span = TB_HIGH_BASE + Window - Base;
  if ((CompareMem (Chosen.Values[DramBase], &Base, 8) != 0) ||
      (CompareMem (Chosen.Values[DramSize], &Span, 8) != 0) ||
      (CompareMem (Chosen.Values[WindowSize], &Window, 8) != 0)) {
    return FALSE;
  }
  Span = End - Base;
  Window = End - TB_HIGH_BASE;
  CopyMem (Chosen.Values[DramSize], &Span, sizeof (Span));
  CopyMem (Chosen.Values[WindowSize], &Window, sizeof (Window));
  return TRUE;
}
