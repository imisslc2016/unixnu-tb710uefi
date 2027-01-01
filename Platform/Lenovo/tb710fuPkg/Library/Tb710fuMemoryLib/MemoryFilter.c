/** Filter the loader's private view only. Do not promote, allocate or free
    pages. The final map may be refreshed after a stale ExitBootServices key.
    SPDX-License-Identifier: BSD-2-Clause-Patent
**/
#include <Library/BaseMemoryLib.h>
#include <Library/Tb710fuMemoryLib.h>

BOOLEAN
TbMemoryFilter (CONST TB_MEMORY_PLAN *Plan, EFI_MEMORY_DESCRIPTOR *Map,
                UINTN Capacity, UINTN *Size, UINTN Stride)
{
  UINTN Offset;
  UINTN Used;
  UINTN I;
  UINT64 Base;
  UINT64 End;
  UINT64 First;
  UINT64 Last;
  EFI_MEMORY_DESCRIPTOR *Entry;
  EFI_MEMORY_DESCRIPTOR *Part;
  BOOLEAN Found;

  if ((Plan == NULL) || (Plan->Count == 0) || (Plan->Count > TB_MAX_RUNS) ||
      (Map == NULL) || (Size == NULL) || (*Size == 0) || (*Size > Capacity) ||
      (Stride < sizeof (*Map)) || ((Stride & 7) != 0) || (*Size % Stride != 0)) {
    return FALSE;
  }
  Used = *Size;
  for (Offset = 0; Offset < *Size; Offset += Stride) {
    Entry = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)Map + Offset);
    if ((Entry->Type != EfiConventionalMemory) &&
        (Entry->Type != EfiLoaderCode) && (Entry->Type != EfiLoaderData)) {
      continue;
    }
    Base = Entry->PhysicalStart;
    if ((Entry->NumberOfPages == 0) || ((Base & EFI_PAGE_MASK) != 0) ||
        (Entry->NumberOfPages > (MAX_UINT64 - Base) / EFI_PAGE_SIZE)) {
      return FALSE;
    }
    End = Base + Entry->NumberOfPages * EFI_PAGE_SIZE;
    if (((Entry->Attribute & EFI_MEMORY_RUNTIME) != 0) ||
        ((Base < TB_LOW_END) &&
         ((Entry->Type != EfiConventionalMemory) ||
          ((Entry->Attribute & (EFI_MEMORY_RP | EFI_MEMORY_WP | EFI_MEMORY_RO)) != 0)))) {
      Entry->Type = EfiReservedMemoryType;
      continue;
    }

    // DarwinBoot finds runs by address, independent of descriptor order.
    // Keep the full firmware-specific stride when a descriptor is split.
    Found = FALSE;
    for (I = 0; I < Plan->Count; ++I) {
      First = MAX (Base, Plan->Runs[I].Start);
      Last  = MIN (End, Plan->Runs[I].End);
      if (First >= Last) { continue; }
      Part = Entry;
      if (Found) {
        if (Stride > Capacity - Used) { return FALSE; }
        Part = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)Map + Used);
        CopyMem (Part, Entry, Stride);
        Used += Stride;
      }
      Part->PhysicalStart = First;
      Part->NumberOfPages = (Last - First) / EFI_PAGE_SIZE;
      Found = TRUE;
    }
    if (!Found) {
      Entry->Type = EfiReservedMemoryType;
    }
  }
  *Size = Used;
  return TRUE;
}
