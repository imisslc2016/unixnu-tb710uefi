/** TB710FU macOS memory grants. Do not alter the SEC/DXE or Android maps.
    SPDX-License-Identifier: BSD-2-Clause-Patent
**/
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/FdtLib.h>
#include <Library/Tb710fuMemoryLib.h>

// BaseFdtLib builds fdt_check.c, but its public wrapper only checks the header.
#ifndef LIBFDT_H
extern INT32 fdt_check_full (CONST VOID *Blob, UINTN Length);
#endif

#define DRAM_END_12  0xB00000000ULL
#define PAGE_MASK_16K  (TB_XNU_PAGE - 1)

// These are upper bounds, never evidence of installed or available RAM.
// No PIL, UEFI, display, DBI, ramoops, audio DMA or secure carveouts.
// Keep the 12 GiB top guard even if Android describes the entire bank.
STATIC CONST TB_INTERVAL mLow[] = {
  { 0x84A00000, 0x9B000000 },
  { 0xA8000000, 0xAC300000 },
  { 0xAC400000, 0xD0000000 },
  { 0xD0010000, 0xD3000000 },
  { 0xE1BB0000, 0xF3800000 }
};

STATIC CONST TB_INTERVAL mHigh8[] = {
  { TB_HIGH_BASE, 0x8AFB00000ULL },
  { 0x8B0000000ULL, 0x8B9F00000ULL },
  { 0x8C0000000ULL, TB_HIGH_END_8 }
};

STATIC CONST TB_INTERVAL mHigh12[] = {
  { TB_HIGH_BASE, 0x8AF900000ULL },
  { 0x8B0000000ULL, 0x8B7F00000ULL },
  { 0x8C0000000ULL, TB_HIGH_END_12 }
};

STATIC UINT64
ReadBe64 (CONST VOID *Data)
{
  UINT64 Value;
  CopyMem (&Value, Data, sizeof (Value));
  return Fdt64ToCpu (Value);
}

// Sorted union. ABL may list adjacent ranges out of order. DDR descriptions
// must not alias one another, even when the total length looks plausible.
STATIC BOOLEAN
Insert (TB_MEMORY_PLAN *Set, UINT64 Start, UINT64 End, BOOLEAN Disjoint)
{
  UINTN I;
  UINTN J;
  if (Start >= End) {
    return FALSE;
  }
  for (I = 0; (I < Set->Count) && (Set->Runs[I].End < Start); ++I) {
  }
  for (J = I; (J < Set->Count) && (Set->Runs[J].Start <= End); ++J) {
    if (Disjoint && (Start < Set->Runs[J].End) && (End > Set->Runs[J].Start)) {
      return FALSE;
    }
    Start = MIN (Start, Set->Runs[J].Start);
    End   = MAX (End, Set->Runs[J].End);
  }
  if ((I == J) && (Set->Count >= TB_MAX_RUNS)) {
    return FALSE;
  }
  if (J < Set->Count) {
    CopyMem (&Set->Runs[I + 1], &Set->Runs[J], (Set->Count - J) * sizeof (TB_INTERVAL));
  }
  Set->Count -= J - I;
  ++Set->Count;
  Set->Runs[I].Start = Start;
  Set->Runs[I].End   = End;
  return TRUE;
}

STATIC BOOLEAN
Subtract (TB_MEMORY_PLAN *Set, UINT64 Start, UINT64 Length)
{
  UINTN  I;
  UINT64 End;
  UINT64 OldEnd;
  if (Length == 0) {
    return TRUE;
  }
  if (Start > MAX_UINT64 - Length) {
    return FALSE;
  }
  End = Start + Length;
  for (I = 0; I < Set->Count; ) {
    OldEnd = Set->Runs[I].End;
    if (Start >= OldEnd) {
      ++I;
    } else if (End <= Set->Runs[I].Start) {
      break;
    } else if (Start > Set->Runs[I].Start) {
      Set->Runs[I].End = Start;
      if (End < OldEnd) {
        return Insert (Set, End, OldEnd, TRUE);
      }
      ++I;
    } else if (End < OldEnd) {
      Set->Runs[I].Start = End;
      break;
    } else {
      --Set->Count;
      if (I < Set->Count) {
        CopyMem (&Set->Runs[I], &Set->Runs[I + 1], (Set->Count - I) * sizeof (TB_INTERVAL));
      }
    }
  }
  return TRUE;
}

STATIC BOOLEAN
CellsValid (CONST VOID *Fdt, INT32 Node)
{
  return (FdtAddressCells (Fdt, Node) == 2) && (FdtSizeCells (Fdt, Node) == 2);
}

STATIC BOOLEAN
DdrValid (CONST VOID *Fdt, INT32 Node, UINT32 Expected)
{
  TB_MEMORY_PLAN Banks;
  INT32 Offset;
  INT32 Length;
  CONST FDT_PROPERTY *Prop;
  CONST CHAR8 *Name;
  UINT64 Base;
  UINT64 Size;
  UINTN I;
  ZeroMem (&Banks, sizeof (Banks));
  for (Offset = FdtFirstPropertyOffset (Fdt, Node); Offset >= 0;
       Offset = FdtNextPropertyOffset (Fdt, Offset)) {
    Prop = FdtGetPropertyByOffset (Fdt, Offset, &Length);
    if (Prop == NULL) {
      return FALSE;
    }
    Name = FdtGetString (Fdt, (INT32)Fdt32ToCpu (Prop->NameOffset), NULL);
    if (Name == NULL) {
      return FALSE;
    }
    if ((AsciiStrnCmp (Name, "region", 6) != 0) || (Name[6] < '0') || (Name[6] > '9')) {
      continue;
    }
    for (I = 7; Name[I] != 0; ++I) {
      if ((Name[I] < '0') || (Name[I] > '9')) {
        return FALSE;
      }
    }
    if ((Length < 16) || ((Length & 3) != 0)) {
      return FALSE;
    }
    Base = ReadBe64 (Prop->Data);
    Size = ReadBe64 (Prop->Data + 8);
    if ((Base > MAX_UINT64 - Size) || !Insert (&Banks, Base, Base + Size, TRUE)) {
      return FALSE;
    }
  }
  return (Offset == -FDT_ERR_NOTFOUND) && (Banks.Count == 2) &&
         (Banks.Runs[0].Start == TB_LOW_BASE) && (Banks.Runs[0].End == TB_LOW_END) &&
         (Banks.Runs[1].Start == TB_HIGH_BASE) &&
         (Banks.Runs[1].End == ((Expected == 8) ? TB_HIGH_END_8 : DRAM_END_12));
}

STATIC BOOLEAN
ReadReg (CONST VOID *Fdt, INT32 Node, TB_MEMORY_PLAN *Set, BOOLEAN Reserve)
{
  INT32 Length;
  INT32 I;
  CONST UINT8 *Reg;
  UINT64 Base;
  UINT64 Size;
  UINT64 Top;
  Reg = FdtGetProp (Fdt, Node, "reg", &Length);
  if ((Reg == NULL) || (Length == 0)) {
    // A Linux size-only CMA request has no fixed physical address.
    return Reserve && ((Length == -FDT_ERR_NOTFOUND) || (Length == 0));
  }
  if ((Length < 0) || (Length % 16 != 0)) {
    return FALSE;
  }
  Top = (Set->RamGiB == 8) ? TB_HIGH_END_8 : DRAM_END_12;
  for (I = 0; I < Length; I += 16) {
    Base = ReadBe64 (Reg + I);
    Size = ReadBe64 (Reg + I + 8);
    if (Size == 0) {
      continue;
    }
    if (Reserve) {
      if (!Subtract (Set, Base, Size)) {
        return FALSE;
      }
    } else if ((Base > MAX_UINT64 - Size) ||
               !(((Base >= TB_LOW_BASE) && (Base + Size <= TB_LOW_END)) ||
                 ((Base >= TB_HIGH_BASE) && (Base + Size <= Top))) ||
               !Insert (Set, Base, Base + Size, FALSE)) {
      return FALSE;
    }
  }
  return TRUE;
}

STATIC BOOLEAN
Intersect (TB_MEMORY_PLAN *Plan, CONST TB_MEMORY_PLAN *Allowed,
           CONST TB_INTERVAL *Limits, UINTN Count)
{
  UINTN I;
  UINTN J;
  UINT64 Start;
  UINT64 End;
  for (I = 0; I < Count; ++I) {
    for (J = 0; J < Allowed->Count; ++J) {
      Start = MAX (Limits[I].Start, Allowed->Runs[J].Start);
      End = MIN (Limits[I].End, Allowed->Runs[J].End);
      Start = (Start + PAGE_MASK_16K) & ~PAGE_MASK_16K;
      End &= ~PAGE_MASK_16K;
      if ((Start < End) && !Insert (Plan, Start, End, TRUE)) {
        return FALSE;
      }
    }
  }
  return TRUE;
}

BOOLEAN
TbMemoryPlan (CONST UINT8 *Fdt, UINTN Bytes, UINT64 DtbPa, UINT64 Initrd, UINT64 InitrdEnd,
              UINT32 ExpectedGiB, TB_MEMORY_PLAN *Plan)
{
  TB_MEMORY_PLAN Allowed;
  INT32 Node;
  INT32 Ddr;
  INT32 Reserved;
  INT32 Len;
  INTN Entries;
  INTN I;
  CONST CHAR8 *Name;
  CONST CHAR8 *Status;
  UINT64 Base;
  UINT64 Size;
  UINTN FirstHigh;
  if (Plan == NULL) {
    return FALSE;
  }
  ZeroMem (Plan, sizeof (*Plan));
  if ((Fdt == NULL) || (Bytes < 40) || (Bytes > SIZE_2MB) ||
      ((ExpectedGiB != 8) && (ExpectedGiB != 12)) ||
      (DtbPa < TB_LOW_BASE) || (DtbPa > TB_LOW_END - Bytes) ||
      (Initrd < TB_LOW_BASE) || (InitrdEnd > TB_LOW_END) || (Initrd >= InitrdEnd) ||
      ((DtbPa < InitrdEnd) && (DtbPa + Bytes > Initrd)) ||
      (fdt_check_full (Fdt, Bytes) != 0) || (FdtTotalSize (Fdt) != Bytes) ||
      (FdtVersion (Fdt) < 17) || !CellsValid (Fdt, 0)) {
    return FALSE;
  }

  Ddr = Reserved = -1;
  ZeroMem (&Allowed, sizeof (Allowed));
  Allowed.RamGiB = ExpectedGiB;
  for (Node = FdtFirstSubnode (Fdt, 0); Node >= 0; Node = FdtNextSubnode (Fdt, Node)) {
    Name = FdtGetName (Fdt, Node, &Len);
    if (Name == NULL) {
      return FALSE;
    }
    if (AsciiStrCmp (Name, "ddr-regions") == 0) {
      if (Ddr >= 0) { return FALSE; }
      Ddr = Node;
    } else if (AsciiStrCmp (Name, "reserved-memory") == 0) {
      if (Reserved >= 0) { return FALSE; }
      Reserved = Node;
    } else if ((AsciiStrCmp (Name, "memory") == 0) || (AsciiStrnCmp (Name, "memory@", 7) == 0)) {
      Status = FdtGetProp (Fdt, Node, "status", &Len);
      if ((Status != NULL) &&
          !(((Len == 5) && (CompareMem (Status, "okay", 5) == 0)) ||
            ((Len == 3) && (CompareMem (Status, "ok", 3) == 0)))) {
        continue;
      }
      if (!ReadReg (Fdt, Node, &Allowed, FALSE)) { return FALSE; }
    }
  }
  if ((Node != -FDT_ERR_NOTFOUND) || (Ddr < 0) || (Reserved < 0) ||
      !DdrValid (Fdt, Ddr, ExpectedGiB) || !CellsValid (Fdt, Reserved)) {
    return FALSE;
  }
  // Only the identity mapping is valid for this board.
  FdtGetProp (Fdt, Reserved, "ranges", &Len);
  if ((Len != 0) && (Len != -FDT_ERR_NOTFOUND)) {
    return FALSE;
  }
  for (Node = FdtFirstSubnode (Fdt, Reserved); Node >= 0; Node = FdtNextSubnode (Fdt, Node)) {
    // Subtract all addressed entries, including reusable and disabled nodes.
    if (!ReadReg (Fdt, Node, &Allowed, TRUE)) { return FALSE; }
  }
  Entries = FdtGetNumberOfReserveMapEntries (Fdt);
  if ((Node != -FDT_ERR_NOTFOUND) || (Entries < 0)) {
    return FALSE;
  }
  for (I = 0; I < Entries; ++I) {
    if ((FdtGetReserveMapEntry (Fdt, I, &Base, &Size) != 0) || !Subtract (&Allowed, Base, Size)) {
      return FALSE;
    }
  }
  if (!Subtract (&Allowed, DtbPa, Bytes) || !Subtract (&Allowed, Initrd, InitrdEnd - Initrd) ||
      !Intersect (Plan, &Allowed, mLow, ARRAY_SIZE (mLow))) {
    return FALSE;
  }
  FirstHigh = Plan->Count;
  if (!Intersect (Plan, &Allowed, (ExpectedGiB == 8) ? mHigh8 : mHigh12,
                  (ExpectedGiB == 8) ? ARRAY_SIZE (mHigh8) : ARRAY_SIZE (mHigh12)) ||
      (Plan->Count == FirstHigh) || (Plan->Runs[FirstHigh].Start != TB_HIGH_BASE)) {
    return FALSE;
  }
  // The DarwinBoot window property must be a multiple of 2 MiB. Truncate
  // the final grant as well, so the map and the ADT agree on the ceiling.
  while (Plan->Count > FirstHigh) {
    Plan->HighEnd = Plan->Runs[Plan->Count - 1].End & ~(SIZE_2MB - 1ULL);
    if (Plan->HighEnd > Plan->Runs[Plan->Count - 1].Start) { break; }
    --Plan->Count;
  }
  if (Plan->Count == FirstHigh) { return FALSE; }
  Plan->Runs[Plan->Count - 1].End = Plan->HighEnd;
  Plan->RamGiB  = ExpectedGiB;
  return Plan->HighEnd >= TB_HIGH_BASE + SIZE_1GB;
}
