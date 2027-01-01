/** TB710FU macOS-only handoff. All ranges are half open. No firmware allocations.
    SPDX-License-Identifier: BSD-2-Clause-Patent
**/
#ifndef TB710FU_MEMORY_LIB_H
#define TB710FU_MEMORY_LIB_H

#include <Uefi.h>

#define TB_MAX_RUNS       96
#define TB_LOW_BASE       0x80000000ULL
#define TB_LOW_END        0x100000000ULL
#define TB_HIGH_BASE      0x880000000ULL
#define TB_HIGH_END_8     0xA00000000ULL
#define TB_HIGH_END_12    0xAEF600000ULL
#define TB_XNU_PAGE       0x4000ULL
#define TB_XNU_RUN_LIMIT  16

typedef struct {
  UINT64  Start;
  UINT64  End;
} TB_INTERVAL;

typedef struct {
  TB_INTERVAL Runs[TB_MAX_RUNS];
  UINTN       Count;
  UINT64      HighEnd;
  UINT32      RamGiB;
} TB_MEMORY_PLAN;

// Derive the macOS grants from the original, CRC-checked ABL FDT. Addresses
// are explicit so the same code can replay a captured FDT on the host.
BOOLEAN
TbMemoryPlan (
  CONST UINT8 *Fdt, UINTN Bytes, UINT64 DtbPa, UINT64 Initrd, UINT64 InitrdEnd,
  UINT32 ExpectedGiB, TB_MEMORY_PLAN *Plan
  );

// Restrict a *private copy* of GetMemoryMap. Never call a boot service here.
BOOLEAN
TbMemoryFilter (
  CONST TB_MEMORY_PLAN *Plan, EFI_MEMORY_DESCRIPTOR *Map, UINTN Capacity,
  UINTN *Size, UINTN Stride
  );

// Patch only pre-existing, validated slots of the writable macOS ADT copy.
// Neither the Android device tree nor any ESP file is ever modified.
BOOLEAN
TbMemoryAdt (
  CONST TB_MEMORY_PLAN *Plan, UINT8 *Tree, UINTN Size, CONST CHAR8 *Arguments,
  UINTN OutsideOffset
  );

#endif
