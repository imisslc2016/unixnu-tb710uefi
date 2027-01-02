/** @file
  The DXE driver, resident launcher and external menu share three small records
  in the board's reserved UEFI_Log range. These are not UEFI variables.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/
#ifndef TB710FU_ANDROID_HANDOFF_H
#define TB710FU_ANDROID_HANDOFF_H

#include <Uefi.h>

#define TB_ANDROID_LOAD_ADDR     0x90000000ULL
// Earlier launchers clean exactly 36 MiB at this address. Keep that range
// reserved even for a smaller kernel. RAM_Low0 ends at PIL_Reserved.
#define TB_ANDROID_LEGACY_BYTES  0x2400000U
#define TB_ANDROID_LOAD_MAX      (0x9B000000ULL - TB_ANDROID_LOAD_ADDR)
#define TB_ANDROID_REQ_MAGIC     0x544E4441524F414CULL
#define TB_MENU_PROFILE          (0x5442373100010000ULL | (TB710FU_MACOS << 8) | TB710FU_RAM_GIB)

typedef struct {
  UINT64  Profile;
  UINT64  Dtb;
  UINT64  InitrdStart;
  UINT64  InitrdEnd;
  UINT64  DtbBytes;
  UINT32  DtbCrc;
  UINT32  InitrdCrc;
} TB_ANDROID_HANDOFF;

typedef struct {
  UINT64  Entry;
  UINT64  Dtb;
  UINT64  Magic;
  UINT64  Base;        // Prefilled by an extended launcher, zero on v1.
  UINT64  ImageBytes;  // Zero for requests from older menus.
} TB_ANDROID_REQUEST;

#define TB_HANDOFF  ((TB_ANDROID_HANDOFF *)(UINTN)0x81CE4200ULL)
#define TB_REQUEST  ((TB_ANDROID_REQUEST *)(UINTN)0x81CE4400ULL)

STATIC
BOOLEAN
TbAndroidRangesFit (
  IN UINT64  Dtb,
  IN UINT64  DtbBytes,
  IN UINT64  InitrdStart,
  IN UINT64  InitrdEnd,
  IN UINT64  Span
  )
{
  // Only inspect ABL's low DDR buffers. Reject wrap, overlap with the
  // complete kernel reservation, and overlapping DTB/initrd buffers.
  return (Span >= TB_ANDROID_LEGACY_BYTES) && (Span <= TB_ANDROID_LOAD_MAX) &&
         (Dtb >= 0x80000000ULL) && ((Dtb & 7) == 0) &&
         (DtbBytes >= 40) && (DtbBytes <= SIZE_2MB) &&
         (Dtb <= 0x100000000ULL - DtbBytes) &&
         (InitrdStart >= 0x80000000ULL) && (InitrdEnd <= 0x100000000ULL) &&
         (InitrdEnd > InitrdStart) && (InitrdEnd - InitrdStart <= SIZE_128MB) &&
         ((Dtb + DtbBytes <= InitrdStart) || (Dtb >= InitrdEnd)) &&
         ((Dtb + DtbBytes <= TB_ANDROID_LOAD_ADDR) ||
          (Dtb >= TB_ANDROID_LOAD_ADDR + Span)) &&
         ((InitrdEnd <= TB_ANDROID_LOAD_ADDR) ||
          (InitrdStart >= TB_ANDROID_LOAD_ADDR + Span));
}

STATIC inline
BOOLEAN
TbAndroidRangesValid (
  IN UINT64  Dtb,
  IN UINT64  DtbBytes,
  IN UINT64  InitrdStart,
  IN UINT64  InitrdEnd
  )
{
  // At DXE/menu startup the user has not selected an Image yet.
  return TbAndroidRangesFit (Dtb, DtbBytes, InitrdStart, InitrdEnd, TB_ANDROID_LEGACY_BYTES);
}

// Linux Documentation/arch/arm64/booting.rst. The direct handoff executes
// a B imm26 in code0 or code1, never a PE stub or an Android boot header.
// Validate the destination against file bytes, not the larger BSS extent.
STATIC inline
BOOLEAN
TbAndroidImageLayout (
  IN  CONST UINT32  *Head,
  IN  UINT64        Bytes,
  OUT UINTN         *Offset,
  OUT UINTN         *Span
  )
{
  UINT32  Branch;
  UINTN   Target;
  UINT64  ImageSize;

  if ((Bytes < 64 + 4) || (Bytes > TB_ANDROID_LOAD_MAX) ||
      (Head[0x38 / 4] != 0x644D5241U)) {
    return FALSE;
  }

  *Offset = ((Head[0] & 0xFC000000U) == 0x14000000U) ? 0 : 4;
  Branch  = Head[*Offset / 4];
  // A backward branch from either instruction cannot reach the payload.
  if ((Branch & 0xFE000000U) != 0x14000000U) {
    return FALSE;
  }
  Target    = *Offset + ((Branch & 0x01FFFFFFU) << 2);
  ImageSize = Head[4] | ((UINT64)Head[5] << 32);
  if ((Target < 64) || (Target + 4 > Bytes) ||
      ((ImageSize != 0) && (Target + 4 > ImageSize)) || (ImageSize > TB_ANDROID_LOAD_MAX)) {
    return FALSE;
  }

  // image_size includes zero-fill sections. A file may also carry a trailer.
  *Span = ALIGN_VALUE (MAX (MAX (Bytes, ImageSize), TB_ANDROID_LEGACY_BYTES), EFI_PAGE_SIZE);
  return TRUE;
}

#endif
