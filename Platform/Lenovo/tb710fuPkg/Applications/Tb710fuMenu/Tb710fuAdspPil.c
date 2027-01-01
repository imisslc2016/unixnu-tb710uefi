/** @file
  Shared picker / off-mode ADSP session for the TB710FU. Adapted from Rayalexs'
  limingerf/unixnu-tb710uefi#5 (97caa21) and the working TB710FU
  XNU SMEM/GLINK implementation. No charger configuration writes.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/
#include <Uefi.h>
#include <PiDxe.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/EFIScm.h>
#include <Protocol/scm_sip_interface.h>
#include "Tb710fuTarget.h"
#include "Tb710fuCharge.h"
#include "QcomSmem.h"
#include "QcomGlink.h"

#define TB_ADSP_PAS_ID        1U
#define TB_ADSP_DTB_PAS_ID    0x24U
#define TB_ADSP_FILE          L"\\EFI\\TB710FU\\ADSP.MBN"
#define TB_ADSP_DTB_FILE      L"\\EFI\\TB710FU\\ADSP_DTB.MBN"
#define TB_GLINK_FIFO_SIZE    16384U
#define TB_IPCC_SEND_ID       0x40600CU
#define TB_IPCC_SMP2P         0x00030002U
#define TB_IPCC_ADSP_GLINK    0x00030000U
#define TB_IPCC_RECV_DISABLE   0x406018U
#define TB_IPCC_RECV_CLEAR     0x40601CU   /* WRITE-ONLY (qcom-ipcc.c) */
#define TB_IPCC_RECV_ENABLE    0x406014U   /* WRITE-ONLY (qcom_ipcc_unmask_irq) */
#define SMP2P_MAGIC     0x504D5324U   /* "$SMP" */
#define SMP2P_SIZE      340U
#define SMP2P_FEATURE_SSR_ACK 1U
#define TB_TCSR_MUTEX3  0x01F43000U
#define TB_SMEM_ADDR    0x81D00000U

#define ELF32_ET_EXEC         2U
#define ELF32_EM_HEXAGON      164U   /* adsp.mbn: Hexagon DSP ELF32 */
#define ELF32_EM_DTB          1U     /* adsp_dtb.mbn: DTB payload ELF32 */
#define ELF32_PT_LOAD         1U

typedef struct {
  UINT8   e_ident[16];
  UINT16  e_type;
  UINT16  e_machine;
  UINT32  e_version;
  UINT32  e_entry;
  UINT32  e_phoff;
  UINT32  e_shoff;
  UINT32  e_flags;
  UINT16  e_ehsize;
  UINT16  e_phentsize;
  UINT16  e_phnum;
  UINT16  e_shentsize;
  UINT16  e_shnum;
  UINT16  e_shstrndx;
} TB_ELF32_EHDR;

typedef struct {
  UINT32  p_type;
  UINT32  p_offset;
  UINT32  p_vaddr;
  UINT32  p_paddr;
  UINT32  p_filesz;
  UINT32  p_memsz;
  UINT32  p_flags;
  UINT32  p_align;
} TB_ELF32_PHDR;

typedef struct {
  UINT32            Id;
  UINT32            Base;
  UINT32            Limit;
  UINT16            Machine;
  UINT8             *Data;
  UINTN             Size;
  TB_ELF32_PHDR     *Ph;
  UINT16            Count;
  UINT32            Span;
  UINT32            HashOffset;
  UINT32            HashSize;
  EFI_FILE_PROTOCOL *File;
  UINTN             Read;
  EFI_PHYSICAL_ADDRESS Metadata;
  UINT64            Attributes;
} TB_DSP_IMAGE;

STATIC
BOOLEAN
Loadable (CONST TB_ELF32_PHDR *P)
{
  return P->p_type == ELF32_PT_LOAD && (((P->p_flags >> 24) & 7) != 2) && P->p_memsz != 0;
}

// Validate every file extent and the entire destination before touching the
// SoC. The .470 pair uses relocatable segments linked at the reserved base.
STATIC
BOOLEAN
CheckDspImage (TB_DSP_IMAGE *Image)
{
  CONST TB_ELF32_EHDR *Header = (CONST TB_ELF32_EHDR *)Image->Data;
  UINT32 First = MAX_UINT32;
  UINT32 Last = 0;
  BOOLEAN Relocatable = FALSE;
  UINTN I;

  if ((Image->Size < sizeof (*Header)) ||
      (CompareMem (Header->e_ident, "\x7f" "ELF\x01\x01", 6) != 0) ||
      (Header->e_machine != Image->Machine) || (Header->e_type != ELF32_ET_EXEC) ||
      (Header->e_phentsize != sizeof (TB_ELF32_PHDR)) || (Header->e_phnum < 2) ||
      (Header->e_phoff < sizeof (*Header)) || ((Header->e_phoff & 3) != 0) ||
      ((UINT64)Header->e_phoff + (UINT64)Header->e_phnum * Header->e_phentsize > Image->Size)) {
    return FALSE;
  }
  Image->Ph = (TB_ELF32_PHDR *)(Image->Data + Header->e_phoff);
  Image->Count = Header->e_phnum;
  Image->HashSize = 0;
  if ((Image->Ph[0].p_filesz < Header->e_phoff + Image->Count * sizeof (*Image->Ph)) ||
      (Image->Ph[0].p_filesz > Image->Size)) {
    return FALSE;
  }
  for (I = 0; I < Image->Count; I++) {
    CONST TB_ELF32_PHDR *P = &Image->Ph[I];
    if (((P->p_flags >> 24) & 7) == 2) {
      if ((Image->HashSize != 0) || (P->p_offset == 0) ||
          ((UINT64)P->p_offset + P->p_filesz > Image->Size) ||
          ((UINT64)Image->Ph[0].p_filesz + P->p_filesz > SIZE_64KB)) {
        return FALSE;
      }
      Image->HashOffset = P->p_offset;
      Image->HashSize   = P->p_filesz;
    }
    if (!Loadable (P)) {
      continue;
    }
    if (((UINT64)P->p_offset + P->p_filesz > Image->Size) ||
        (P->p_filesz > P->p_memsz) || (P->p_paddr < Image->Base) ||
        ((UINT64)P->p_paddr + P->p_memsz > (UINT64)Image->Base + Image->Limit)) {
      return FALSE;
    }
    Relocatable |= (P->p_flags & BIT27) != 0;
    First = MIN (First, P->p_paddr);
    Last  = MAX (Last, P->p_paddr + P->p_memsz);
  }
  if (!Relocatable || (Image->HashSize == 0) || (First != Image->Base) || (Last <= First)) {
    return FALSE;
  }
  Image->Span = (Last - First + SIZE_4KB - 1) & ~(SIZE_4KB - 1);
  return Image->Span <= Image->Limit;
}

STATIC TB_DSP_IMAGE mDtb  = { .Id = TB_ADSP_DTB_PAS_ID, .Base = 0x9DE80000U,
                              .Limit = 0x80000U, .Machine = ELF32_EM_DTB };
STATIC TB_DSP_IMAGE mAdsp = { .Id = TB_ADSP_PAS_ID, .Base = 0x9DF00000U,
                              .Limit = 0x4080000U, .Machine = ELF32_EM_HEXAGON };
STATIC TB_DSP_STAGE mStage;

STATIC
BOOLEAN
OpenDspImage (TB_DSP_IMAGE *Image, CHAR16 *Path)
{
  UINT64 Size;
  if (EFI_ERROR (Tb710fuOpenPayload (Tb710fuBootVolume (), Path, &Image->File, &Size)) ||
      (Size < sizeof (TB_ELF32_EHDR)) || (Size > Image->Limit)) {
    return FALSE;
  }
  Image->Size = (UINTN)Size;
  Image->Data = AllocatePool (Image->Size);
  return Image->Data != NULL;
}

STATIC
VOID
DropDspImage (TB_DSP_IMAGE *Image)
{
  if (Image->File != NULL) {
    Image->File->Close (Image->File);
    Image->File = NULL;
  }
  if (Image->Data != NULL) {
    FreePool (Image->Data);
    Image->Data = NULL;
    Image->Ph = NULL;
  }
}

// Read one chunk per UI iteration. Neither PAS domain is touched until both
// files on the launching volume are complete and the layouts are validated.
STATIC
BOOLEAN
ReadDspChunk (TB_DSP_IMAGE *Image)
{
  UINTN Want = MIN (SIZE_1MB, Image->Size - Image->Read);
  UINTN Read = Want;
  if (EFI_ERROR (Image->File->Read (Image->File, &Read, Image->Data + Image->Read)) ||
      (Read != Want)) {
    return FALSE;
  }
  Image->Read += Read;
  if (Image->Read == Image->Size) {
    EFI_STATUS Status = Image->File->Close (Image->File);
    Image->File = NULL;
    return !EFI_ERROR (Status) && CheckDspImage (Image);
  }
  return TRUE;
}

// Preserve the transport result separately from the PAS service status.
// QCOM_SCM_V2_EBUSY (-12) rejects the call before the service starts.
// Never re-submit a partially accepted image or somebody else's session.
STATIC UINT32 mDtbSmc;
STATIC UINT32 mDtbStatus;
STATIC UINT32 mDtbBusyRetries;

STATIC
BOOLEAN
TbPilCall (UINT32 Command, UINT32 Params, UINT64 Id, UINT64 Arg, UINT64 Size)
{
  UINT64 Function = 0x42000000U | (Command & 0x00FFFFFFU);
  UINT64 Session = 0;
  BOOLEAN DtbInit = (Id == TB_ADSP_DTB_PAS_ID) && (Command == TZ_PIL_INIT_ID);
  UINTN Retry;
  for (Retry = 0; Retry < 1024; Retry++) {
    register UINT64 X0 __asm__("x0") = Function, X1 __asm__("x1") = Params;
    register UINT64 X2 __asm__("x2") = Id, X3 __asm__("x3") = Arg, X4 __asm__("x4") = Size;
    register UINT64 X5 __asm__("x5") = 0, X6 __asm__("x6") = Session, X7 __asm__("x7") = 0;
    __asm__ volatile ("smc #0"
                      : "+r"(X0), "+r"(X1), "+r"(X2), "+r"(X3), "+r"(X4), "+r"(X5), "+r"(X6), "+r"(X7)
                      :: "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
    if (X0 != 1) {
      if (DtbInit) {
        mDtbSmc = (UINT32)X0;
        mDtbStatus = (X0 == 0) ? (UINT32)X1 : 0;
        if ((Function != 1) && (Session == 0) && (mDtbBusyRetries < 3) &&
            ((X0 == (UINT64)(INT64)-12) || (X0 == (UINT32)-12))) {
          ++mDtbBusyRetries;
          MicroSecondDelay (30000);
          continue;
        }
      }
      return (X0 == 0) && (X1 == 0);
    }
    Function = 1; // QCOM_SCM_INTERRUPTED
    Session = X6;
  }
  if (DtbInit) {
    mDtbSmc = 1; // Interrupted, resume budget exhausted.
    mDtbStatus = 0;
  }
  return FALSE;
}

// Do not retry a partial PAS start. Keep the failing operation visible
// through TbChargeStop and the existing one-shot reset message.
STATIC
CONST CHAR8 *
StartImage (TB_DSP_IMAGE *Image)
{
  BOOLEAN IsDtb = Image->Id == TB_ADSP_DTB_PAS_ID;
  EFI_PHYSICAL_ADDRESS Metadata = MAX_UINT32;
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR Range;
  UINTN I;
  // PAS can retain the metadata. Keep the pages until *both* authenticated
  // images have shut down, then restore the original GCD attributes.
  if (EFI_ERROR (gBS->AllocatePages (AllocateMaxAddress, EfiBootServicesData,
                                     EFI_SIZE_TO_PAGES (SIZE_64KB), &Metadata))) {
    return IsDtb ? "start-dtb-alloc" : "start-adsp-alloc";
  }
  if (EFI_ERROR (gDS->GetMemorySpaceDescriptor (Metadata, &Range))) {
    gBS->FreePages (Metadata, EFI_SIZE_TO_PAGES (SIZE_64KB));
    return IsDtb ? "start-dtb-gcd" : "start-adsp-gcd";
  }
  if ((Range.Length < SIZE_64KB) || (Metadata < Range.BaseAddress) ||
      (Metadata - Range.BaseAddress > Range.Length - SIZE_64KB)) {
    gBS->FreePages (Metadata, EFI_SIZE_TO_PAGES (SIZE_64KB));
    return IsDtb ? "start-dtb-range" : "start-adsp-range";
  }
  if (EFI_ERROR (gDS->SetMemorySpaceAttributes (Metadata, SIZE_64KB, EFI_MEMORY_UC))) {
    gBS->FreePages (Metadata, EFI_SIZE_TO_PAGES (SIZE_64KB));
    return IsDtb ? "start-dtb-attr" : "start-adsp-attr";
  }
  Image->Metadata = Metadata;
  Image->Attributes = Range.Attributes;
  ZeroMem ((VOID *)(UINTN)Metadata, SIZE_64KB);
  CopyMem ((VOID *)(UINTN)Metadata, Image->Data, Image->Ph[0].p_filesz);
  CopyMem ((VOID *)(UINTN)(Metadata + Image->Ph[0].p_filesz),
           Image->Data + Image->HashOffset, Image->HashSize);
  MemoryFence ();
  if (!TbPilCall (TZ_PIL_INIT_ID, TZ_PIL_INIT_ID_PARAM_ID, Image->Id, Metadata, 0)) {
    return IsDtb ? "start-dtb-init" : "start-adsp-init";
  }
  if (!TbPilCall (TZ_PIL_MEM_ID, TZ_PIL_MEM_ID_PARAM_ID, Image->Id, Image->Base, Image->Span)) {
    return IsDtb ? "start-dtb-mem" : "start-adsp-mem";
  }
  for (I = 0; I < Image->Count; I++) {
    TB_ELF32_PHDR *P = &Image->Ph[I];
    if (Loadable (P)) {
      CopyMem ((VOID *)(UINTN)P->p_paddr, Image->Data + P->p_offset, P->p_filesz);
      ZeroMem ((VOID *)(UINTN)(P->p_paddr + P->p_filesz), P->p_memsz - P->p_filesz);
    }
  }
  MemoryFence ();
  if (!TbPilCall (TZ_PIL_AUTH_RESET_ID, TZ_PIL_AUTH_RESET_ID_PARAM_ID, Image->Id, 0, 0)) {
    return IsDtb ? "start-dtb-auth" : "start-adsp-auth";
  }
  return NULL;
}

#define TB_RSC_DRV2_BASE      0x17A20000U
#define TB_RSC_TCS_BASE_OFF   0xD00U
#define TB_RSC_TCS_STRIDE     672U        /* RSC_DRV_TCS_OFFSET ver_3_0 */
#define TB_RSC_CMD_STRIDE_V3  24U
#define TB_RSC_CMD_STRIDE_V2  20U
#define TB_TCS_AMC_ENABLE     BIT16
#define TB_TCS_AMC_TRIGGER    BIT24
#define TB_CMD_MSGID_WRITE    BIT16
#define TB_CMD_MSGID_RESP     BIT8
#define TB_CMD_STATUS_COMPL   BIT16

typedef struct {
  UINT32  IrqEnable;
  UINT32  IrqStatus;
  UINT32  IrqClear;
  UINT32  Ctrl;
  UINT32  CmdEnable;
  UINT32  MsgId;
  UINT32  Addr;
  UINT32  Data;
  UINT32  Status;
  UINT32  CmdStride;
} TB_RSC_REGS;

STATIC
VOID
TbRscInitRegs (
  OUT TB_RSC_REGS *R
  )
{
  UINT32  DrvId = MmioRead32 (TB_RSC_DRV2_BASE + 0U);
  UINTN   Tcs = TB_RSC_DRV2_BASE + TB_RSC_TCS_BASE_OFF; /* ACTIVE_TCS id=0 */

  R->CmdStride = ((DrvId >> 16U) & 0xFFU) >= 3U
                   ? TB_RSC_CMD_STRIDE_V3 : TB_RSC_CMD_STRIDE_V2;
  R->IrqEnable = (UINT32)(Tcs + 0x00U);   /* RSC_DRV_IRQ_ENABLE */
  R->IrqStatus = (UINT32)(Tcs + 0x04U);   /* RSC_DRV_IRQ_STATUS */
  R->IrqClear  = (UINT32)(Tcs + 0x08U);   /* RSC_DRV_IRQ_CLEAR */
  R->Ctrl      = (UINT32)(Tcs + 0x24U);   /* ver_3_0 RSC_DRV_CONTROL */
  R->CmdEnable = (UINT32)(Tcs + 0x2CU);   /* ver_3_0 RSC_DRV_CMD_ENABLE */
  R->MsgId     = (UINT32)(Tcs + 0x34U);   /* ver_3_0 RSC_DRV_CMD_MSGID */
  R->Addr      = (UINT32)(Tcs + 0x38U);   /* ver_3_0 RSC_DRV_CMD_ADDR */
  R->Data      = (UINT32)(Tcs + 0x3CU);   /* ver_3_0 RSC_DRV_CMD_DATA */
  R->Status    = (UINT32)(Tcs + 0x40U);   /* ver_3_0 RSC_DRV_CMD_STATUS */
  if (R->CmdStride == TB_RSC_CMD_STRIDE_V2) {
    R->IrqEnable = (UINT32)(Tcs + 0x00U);
    R->IrqStatus = (UINT32)(Tcs + 0x04U);
    R->IrqClear  = (UINT32)(Tcs + 0x08U);
    R->Ctrl      = (UINT32)(Tcs + 0x14U);
    R->CmdEnable = (UINT32)(Tcs + 0x1CU);
    R->MsgId     = (UINT32)(Tcs + 0x30U);
    R->Addr      = (UINT32)(Tcs + 0x34U);
    R->Data      = (UINT32)(Tcs + 0x38U);
    R->Status    = (UINT32)(Tcs + 0x3CU);
  }
}

STATIC
EFI_STATUS
TbRpmhVoteActive (
  IN CONST TB_RSC_REGS *R,
  IN UINT32             Addr,
  IN UINT32             Data
  )
{
  UINT32  Ctrl;
  UINT32  Timeout;
  UINT32  Irq = MmioRead32 (R->IrqEnable);

  // Do not re-trigger or cancel another client's command.
  if ((MmioRead32 (R->CmdEnable) != 0) ||
      ((MmioRead32 (R->Ctrl) & TB_TCS_AMC_TRIGGER) != 0)) {
    return EFI_NOT_READY;
  }
  /* 1. Clear AMC trigger then enable (HW requirement before re-arming). */
  Ctrl = MmioRead32 (R->Ctrl);
  MmioWrite32 (R->Ctrl, Ctrl & ~TB_TCS_AMC_TRIGGER);
  for (Timeout = 0; Timeout < 10000U; Timeout++) {
    if ((MmioRead32 (R->Ctrl) & ~TB_TCS_AMC_TRIGGER) ==
        (Ctrl & ~TB_TCS_AMC_TRIGGER)) {
      break;
    }
  }
  if (Timeout == 10000U) return EFI_TIMEOUT;
  Ctrl = MmioRead32 (R->Ctrl);
  MmioWrite32 (R->Ctrl, Ctrl & ~TB_TCS_AMC_ENABLE);
  for (Timeout = 0; Timeout < 10000U; Timeout++) {
    if ((MmioRead32 (R->Ctrl) & TB_TCS_AMC_ENABLE) == 0U) {
      break;
    }
  }
  if (Timeout == 10000U) return EFI_TIMEOUT;

  /* 2. Enable TCS0 IRQ and program cmd slot 0 (WRITE, LEN=8, RESP_REQ). */
  MmioWrite32 (R->IrqClear, BIT0);
  MmioWrite32 (R->IrqEnable, Irq | BIT0);
  MmioWrite32 (R->MsgId, TB_CMD_MSGID_WRITE | TB_CMD_MSGID_RESP | 8U);
  MmioWrite32 (R->Addr, Addr);
  MmioWrite32 (R->Data, Data);
  MmioWrite32 (R->CmdEnable, BIT0);

  /* 3. Arm AMC and trigger. */
  MmioWrite32 (R->Ctrl, TB_TCS_AMC_ENABLE);
  for (Timeout = 0; Timeout < 10000U; Timeout++) {
    if ((MmioRead32 (R->Ctrl) & TB_TCS_AMC_ENABLE) != 0U) {
      break;
    }
  }
  if (Timeout == 10000U) return EFI_TIMEOUT;
  MmioWrite32 (R->Ctrl, TB_TCS_AMC_ENABLE | TB_TCS_AMC_TRIGGER);

  /* 4. Wait for IRQ_STATUS bit0 (matches Linux tcs_tx_done), then reclaim TCS. */
  for (Timeout = 0; Timeout < 1000000U; Timeout++) {
    if ((MmioRead32 (R->IrqStatus) & BIT0) != 0U) {
      Ctrl = MmioRead32 (R->Ctrl);
      MmioWrite32 (R->Ctrl, Ctrl & ~TB_TCS_AMC_TRIGGER);
      MmioWrite32 (R->Ctrl, Ctrl & ~(TB_TCS_AMC_TRIGGER | TB_TCS_AMC_ENABLE));
      MmioWrite32 (R->CmdEnable, 0U);
      MmioWrite32 (R->IrqClear, BIT0);
      MmioWrite32 (R->IrqEnable, Irq);
      return EFI_SUCCESS;
    }
  }
  return EFI_TIMEOUT;
}

STATIC
BOOLEAN
PowerDomains (VOID)
{
  TB_RSC_REGS R;
  UINTN Index;
  STATIC CONST struct { CONST CHAR8 *Name; UINT32 Addr; UINT32 Data; } Votes[] = {
    { "lcx.lvl", 0x30030U, 0x180U },
    { "lmx.lvl", 0x30040U, 0x180U },
    { "cx.lvl",  0x30000U, 0x80U  },
    { "xo.lvl",  0x300D0U, 0x80U  },
    /* coreboot bluey CL90851/90852: BCM LP0 vote 0x60004001 required for LPASS;
       SM8650 cmd-db address for LP0 is 0x50050 (verified from debugfs). */
    { "LP0(bcm)", 0x50050U, 0x60004001U },
  };
  TbRscInitRegs (&R);
  for (Index = 0; Index < ARRAY_SIZE (Votes); Index++) {
    if (EFI_ERROR (TbRpmhVoteActive (&R, Votes[Index].Addr, Votes[Index].Data))) {
      return FALSE;
    }
  }
  return TRUE;
}

#define TB_QMP_BASE         0x0C300000U
#define TB_IPCC_AOP_QMP     0x00000000U
#define QMP_MAGIC           0x4D41494CU    /* "mail" */
#define QMP_VERSION         1U
#define QMP_STATE_UP        0x0000FFFFU
#define QMP_MSG_LEN         64U
/* Descriptor word indices (byte offset / 4) */
#define Q_UCORE_LINK        3U   /* 0x0c */
#define Q_UCORE_LINK_ACK    4U   /* 0x10 */
#define Q_UCORE_CH          5U   /* 0x14 */
#define Q_UCORE_CH_ACK      6U   /* 0x18 */
#define Q_MCORE_LINK        9U   /* 0x24 */
#define Q_MCORE_LINK_ACK    10U  /* 0x28 */
#define Q_MCORE_CH          11U  /* 0x2c */
#define Q_MCORE_CH_ACK      12U  /* 0x30 */
#define Q_MCORE_MBOX_SIZE   13U  /* 0x34 */
#define Q_MCORE_MBOX_OFF    14U  /* 0x38 */

STATIC
BOOLEAN
AdspLoadState (BOOLEAN On)
{
  volatile UINT32 *Q = (volatile UINT32 *)(UINTN)TB_QMP_BASE;
  UINT32           Off;
  UINT32           Size;
  UINT32           Wait;
  UINT32           Words[QMP_MSG_LEN / 4U];
  CONST CHAR8     *Msg = On ? "{class: image, res: load_state, name: adsp, val: on}" :
                              "{class: image, res: load_state, name: adsp, val: off}";
  UINT32           MsgLen;
  UINT32           Index;
  Off = Q[Q_MCORE_MBOX_OFF];
  Size = Q[Q_MCORE_MBOX_SIZE];
  if ((Q[0] != QMP_MAGIC) || (Q[1] != QMP_VERSION) || ((Off & 3) != 0) ||
      (Off < 0x40U) || (Size < QMP_MSG_LEN) || (Off > 0x400U - QMP_MSG_LEN - 4) ||
      (Size > 0x400U - Off) || (MmioRead32 (TB_QMP_BASE + Off) != 0)) {
    return FALSE;
  }
  /* qmp_open(): ack UCORE link, raise MCORE link, kick, wait ack */
  Q[Q_UCORE_LINK_ACK] = Q[Q_UCORE_LINK];
  Q[Q_MCORE_LINK] = QMP_STATE_UP;
  MmioWrite32 (TB_IPCC_SEND_ID, TB_IPCC_AOP_QMP);
  for (Wait = 0; Wait < 1000U; Wait++) {
    if (Q[Q_MCORE_LINK_ACK] == QMP_STATE_UP) {
      break;
    }
    MicroSecondDelay (1000U);
  }
  if (Q[Q_MCORE_LINK_ACK] != QMP_STATE_UP) {
    return FALSE;
  }
  Q[Q_MCORE_CH] = QMP_STATE_UP;
  MmioWrite32 (TB_IPCC_SEND_ID, TB_IPCC_AOP_QMP);
  for (Wait = 0; Wait < 1000U; Wait++) {
    if (Q[Q_UCORE_CH] == QMP_STATE_UP) {
      break;
    }
    MicroSecondDelay (1000U);
  }
  if (Q[Q_UCORE_CH] != QMP_STATE_UP) {
    return FALSE;
  }
  Q[Q_UCORE_CH_ACK] = Q[Q_UCORE_CH];
  MmioWrite32 (TB_IPCC_SEND_ID, TB_IPCC_AOP_QMP);
  for (Wait = 0; Wait < 1000U; Wait++) {
    if (Q[Q_MCORE_CH_ACK] == QMP_STATE_UP) {
      break;
    }
    MicroSecondDelay (1000U);
  }
  if (Q[Q_MCORE_CH_ACK] != QMP_STATE_UP) {
    return FALSE;
  }
  /* qmp_send(): 32-bit only message RAM; first word = length (64), then data */
  MsgLen = (UINT32)AsciiStrLen (Msg);
  if ((MsgLen >= QMP_MSG_LEN) || (Off != Q[Q_MCORE_MBOX_OFF]) ||
      (Size != Q[Q_MCORE_MBOX_SIZE]) || (MmioRead32 (TB_QMP_BASE + Off) != 0)) {
    return FALSE;
  }
  ZeroMem (Words, sizeof (Words));
  CopyMem (Words, Msg, MsgLen);
  for (Index = 0; Index < QMP_MSG_LEN / 4U; Index++) {
    MmioWrite32 (TB_QMP_BASE + Off + 4U + Index * 4U, Words[Index]);
  }
  MmioWrite32 (TB_QMP_BASE + Off, QMP_MSG_LEN);
  MemoryFence ();
  MmioWrite32 (TB_IPCC_SEND_ID, TB_IPCC_AOP_QMP);
  for (Wait = 0; Wait < 1000U; Wait++) {
    if (MmioRead32 (TB_QMP_BASE + Off) == 0U) {
      break;
    }
    MicroSecondDelay (1000U);
  }
  return Wait < 1000U;
}

STATIC QcomSmem mSmem = { (volatile UINT8 *)(UINTN)TB_SMEM_ADDR, SIZE_2MB };
STATIC QcomSmemPartition mPart;
STATIC QcomGlink mGlink;
STATIC QcomGlinkChannel *mBatteryChannel;
STATIC UINT8 mBatteryBuffers[4][560];
STATIC TB_CHARGE_STATE mGauge;
STATIC UINT32 mWaitStart;
STATIC UINT32 mLastKick;
STATIC volatile UINT32 *mMaster;
STATIC volatile UINT32 *mSlave;
STATIC volatile UINT32 *mDesc;
STATIC CONST CHAR8 *mStopReason;

STATIC
BOOLEAN
LockSmem (VOID)
{
  UINTN Try;
  for (Try = 0; Try < 1000; Try++) {
    MmioWrite32 (TB_TCSR_MUTEX3, 1);
    if (MmioRead32 (TB_TCSR_MUTEX3) == 1) {
      MemoryFence ();
      return TRUE;
    }
    MicroSecondDelay (10);
  }
  return FALSE;
}

STATIC
VOID
UnlockSmem (VOID)
{
  MemoryFence ();
  MmioWrite32 (TB_TCSR_MUTEX3, 0);
}

STATIC
UINT8 *
SmemItem (UINT16 Item, UINT32 Size, BOOLEAN Create)
{
  UINT32 Offset;
  UINT32 Actual;
  if (Create) {
    INTN Rc;
    if (!LockSmem ()) {
      return NULL;
    }
    Rc = qcom_smem_alloc (&mSmem, &mPart, Item, Size);
    UnlockSmem ();
    if ((Rc != QcomSmemOk) && (Rc != QcomSmemExists)) {
      return NULL;
    }
  }
  if ((qcom_smem_find (&mSmem, &mPart, Item, &Offset, &Actual) != QcomSmemOk) ||
      (Actual < Size) || ((Offset & 3) != 0) || ((UINT64)Offset + Actual > mSmem.size)) {
    return NULL;
  }
  return (UINT8 *)(mSmem.base + Offset);
}

// SMP2P v1 in the APSS <-> ADSP private partition. Reject malformed headers,
// ambiguous names, the wrong direction and a stop ACK from an old session.
STATIC
volatile UINT32 *
KernelWord (BOOLEAN Outbound)
{
  volatile UINT32 *Words = (volatile UINT32 *)SmemItem (Outbound ? 429 : 443, SMP2P_SIZE, FALSE);
  volatile UINT32 *Found = NULL;
  CONST CHAR8 *Name = Outbound ? "master-kernel" : "slave-kernel";
  UINT32 Counts;
  UINTN I;
  if ((Words == NULL) || (Words[0] != SMP2P_MAGIC) || ((Words[1] & 0xFFU) != 1U) ||
      (Words[2] != (Outbound ? (2U << 16) : 2U))) {
    return NULL;
  }
  Counts = Words[3];
  if (((Counts & 0xFFFFU) > 16U) || ((Counts >> 16) > (Counts & 0xFFFFU))) {
    return NULL;
  }
  for (I = 0; I < (Counts >> 16); I++) {
    volatile UINT32 *Entry = Words + 5 + I * 5;
    UINT32 Label[4] = { Entry[0], Entry[1], Entry[2], Entry[3] };
    if (CompareMem (Label, Name, AsciiStrLen (Name) + 1) == 0) {
      if (Found != NULL) {
        return NULL;
      }
      Found = Entry + 4;
    }
  }
  return Found;
}

STATIC
BOOLEAN
PeerIdle (VOID)
{
  UINT32 Offset;
  UINT32 Size;
  INTN Rc;
  volatile UINT32 *Word;
  if (qcom_smem_partition (&mSmem, 0, 2, &mPart) != QcomSmemOk) {
    return FALSE;
  }
  Rc = qcom_smem_find (&mSmem, &mPart, 443, &Offset, &Size);
  if (Rc == QcomSmemMissing) {
    return TRUE;
  }
  Word = KernelWord (FALSE);
  return (Rc == QcomSmemOk) && (Word != NULL) && (*Word == 0);
}

STATIC
BOOLEAN
PrepareSmp2p (VOID)
{
  UINT8 *Out;
  Out = SmemItem (429, SMP2P_SIZE, TRUE);
  if (Out == NULL) {
    return FALSE;
  }
  ZeroMem (Out, SMP2P_SIZE);
  *(UINT32 *)(Out + 0U) = SMP2P_MAGIC;
  Out[4] = 1U;                          /* version = 1 */
  Out[5] = SMP2P_FEATURE_SSR_ACK;       /* features[23:0] = 1 */
  *(UINT16 *)(Out + 8U) = 0U;           /* local_pid = APSS */
  *(UINT16 *)(Out + 10U) = 2U;          /* remote_pid = ADSP */
  *(UINT16 *)(Out + 12U) = 16U;         /* total_entries */
  *(UINT16 *)(Out + 14U) = 3U;          /* master-kernel, rdbg, sleepstate */
  *(UINT32 *)(Out + 16U) = 0U;          /* flags */
  CopyMem (Out + 20U,  "master-kernel", 13U);
  mMaster = (volatile UINT32 *)(Out + 36U);
  *mMaster = 0U;                        /* stop bit clear */
  CopyMem (Out + 40U,  "rdbg", 4U);
  *(UINT32 *)(Out + 56U) = 0U;
  CopyMem (Out + 60U,  "sleepstate", 10U);
  *(UINT32 *)(Out + 76U) = 1U;          /* bit0 = apps awake (topaz Pas.c) */
  MemoryFence ();
  MmioWrite32 (TB_IPCC_SEND_ID, TB_IPCC_SMP2P);
  return TRUE;
}

STATIC
VOID
GlinkKick (VOID *Context)
{
  MemoryFence ();
  MmioWrite32 (TB_IPCC_SEND_ID, TB_IPCC_ADSP_GLINK);
}

STATIC
VOID
BatteryMessage (
  VOID *Context, QcomGlinkChannel *Channel, CONST UINT8 *Data, UINT32 Length
  )
{
  TbGaugeReply (&mGauge, Data, Length);
}

STATIC
VOID
StartLink (VOID)
{
  STATIC CONST QcomGlinkClient Client = { NULL, BatteryMessage };
  volatile UINT32 *Desc;
  UINT8 *Tx;
  UINT8 *Rx;

  MmioWrite32 (TB_IPCC_SEND_ID, TB_IPCC_SMP2P);
  Desc = (volatile UINT32 *)SmemItem (478, 32, TRUE);
  Tx = SmemItem (479, TB_GLINK_FIFO_SIZE, TRUE);
  if ((Desc == NULL) || (Tx == NULL)) {
    return;
  }
  mDesc = Desc;
  // RX is owned by ADSP. Do not preallocate item 480 on its behalf.
  Rx = SmemItem (480, TB_GLINK_FIFO_SIZE, FALSE);
  QcomGlinkFifo Out = { &Desc[1], &Desc[0], Tx, TB_GLINK_FIFO_SIZE };
  QcomGlinkFifo In  = { &Desc[3], &Desc[2], Rx, Rx ? TB_GLINK_FIFO_SIZE : 0 };
  qcom_glink_init (&mGlink, Out, In, GlinkKick, NULL);
  mBatteryChannel = qcom_glink_channel (
      &mGlink, "PMIC_RTR_ADSP_APPS", sizeof (mBatteryBuffers[0]),
      ARRAY_SIZE (mBatteryBuffers), &mBatteryBuffers[0][0], &Client, NULL, 0);
  MmioWrite32 (TB_IPCC_RECV_ENABLE, TB_IPCC_ADSP_GLINK);
  MmioWrite32 (TB_IPCC_RECV_ENABLE, TB_IPCC_SMP2P);
  qcom_glink_poll (&mGlink);
}

TB_DSP_STAGE
TbChargeStage (VOID)
{
  return mStage;
}

// The remote's READY bits alone do not establish a battery channel.
TB_GAUGE_PROGRESS
TbChargeProgress (VOID)
{
  TB_GAUGE_PROGRESS P;
  P.Descriptor = (mDesc != NULL);
  P.Link = P.Descriptor && (mStage == TbDspRunning) &&
           (mBatteryChannel != NULL) && mBatteryChannel->up && !mGlink.broken;
  P.Capacity = P.Link && mGauge.LinkCapacity;
  P.DtbSmc = mDtbSmc;
  P.DtbStatus = mDtbStatus;
  P.DtbBusyRetries = mDtbBusyRetries;
  return P;
}

TB_USB_PROBE
TbChargeProbeUsb (BOOLEAN Begin)
{
  if (!TbChargeProgress ().Capacity) {
    return TbUsbFailed;
  }
  if (Begin) {
    mGauge.Probe = TbUsbRequested;
  }
  return mGauge.Probe;
}

BOOLEAN
TbChargeStart (VOID)
{
  if (mStage != TbDspIdle) {
    return (mStage == TbDspReading) || (mStage == TbDspWaiting) || (mStage == TbDspRunning);
  }
  if (!OpenDspImage (&mDtb, TB_ADSP_DTB_FILE) || !OpenDspImage (&mAdsp, TB_ADSP_FILE)) {
    DropDspImage (&mDtb);
    DropDspImage (&mAdsp);
    mStage = TbDspUnavailable;
    return FALSE;
  }
  mStage = TbDspReading;
  return TRUE;
}

STATIC
VOID
AdvanceLoad (UINT32 Now)
{
  if (!ReadDspChunk (mDtb.File != NULL ? &mDtb : &mAdsp)) {
    mStage = TbDspUnavailable;
  } else if (mAdsp.File != NULL) {
    return;
  } else {
    // Both ranges lie inside PIL_Reserved on both boards. Never adopt
    // another loader's live DSP or overwrite its SMP2P entry.
    mStage = TbDspUnsafe;
    if (!PeerIdle ()) {
      mStopReason = "foreign-smp2p";
    } else if (!PowerDomains ()) {
      mStopReason = "rpmh-on";
    } else if (!AdspLoadState (TRUE)) {
      mStopReason = "qmp-on";
    } else if (!PrepareSmp2p ()) {
      mStopReason = "smp2p-init";
    } else {
      mStopReason = StartImage (&mDtb);
      if (mStopReason == NULL) {
        mStopReason = StartImage (&mAdsp);
      }
      if (mStopReason == NULL) {
        mWaitStart = Now;
        mLastKick = Now - 200U;
        mStage = TbDspWaiting;
      }
    }
  }
  DropDspImage (&mDtb);
  DropDspImage (&mAdsp);
}

#define TB_SMP_FATAL      BIT0
#define TB_SMP_READY      (BIT1 | BIT2)
#define TB_SMP_STOP_ACK   BIT3
#define TB_SMP_TIMEOUT_MS 5000U

STATIC
BOOLEAN
PeerReady (VOID)
{
  volatile UINT32 *Slave = KernelWord (FALSE);
  if ((Slave == NULL) || (*Slave != TB_SMP_READY)) {
    return FALSE;
  }
  mSlave = Slave;
  return TRUE;
}

STATIC
VOID
AdvanceLink (UINT32 Now)
{
  if (PeerReady ()) {
    mLastKick = Now;
    StartLink ();
    mStage = TbDspRunning;
  } else if (Now - mWaitStart >= TB_SMP_TIMEOUT_MS) {
    mStage = TbDspUnsafe;
    mStopReason = "smp2p-ready";
  } else if (Now - mLastKick >= 200U) {
    MmioWrite32 (TB_IPCC_SEND_ID, TB_IPCC_SMP2P);
    mLastKick = Now;
  }
}

// qcom_q6v5_request_stop: set the APSS stop bit, wait for a new ACK from
// the peer (not a retained bit), then lower the request, including on error.
STATIC
CONST CHAR8 *
RequestStop (OUT UINT32 *AckWord)
{
  CONST CHAR8 *Error = "stop-timeout";
  UINT32 Master;
  UINTN Wait;
  *AckWord = 0;
  if (mSlave == NULL) {
    return "smp2p-ready";
  }
  if ((mMaster == NULL) || (KernelWord (TRUE) != mMaster) || (KernelWord (FALSE) != mSlave)) {
    return "stop-entry";
  }
  if (*mMaster != 0) {
    return "stop-busy";
  }
  if (*mSlave != TB_SMP_READY) {
    return "stop-state";
  }
  *mMaster = BIT0;
  MemoryFence ();
  MmioWrite32 (TB_IPCC_SEND_ID, TB_IPCC_SMP2P);
  for (Wait = 0; Wait < TB_SMP_TIMEOUT_MS; Wait++) {
    UINT32 Value = *mSlave;
    if ((Value & TB_SMP_FATAL) != 0) {
      Error = "stop-fatal";
      break;
    }
    if ((Value & TB_SMP_STOP_ACK) != 0) {
      // The ADSP DT maps stop-ack to a rising edge on bit 3. SMP2P
      // dispatches individual bits. The pre-request 0x6 check above
      // excludes a stale ACK, and fatal always takes precedence.
      *AckWord = Value;
      Error = NULL;
      break;
    }
    MicroSecondDelay (1000);
  }
  if (KernelWord (TRUE) != mMaster) {
    return "stop-entry";
  }
  Master = *mMaster;
  *mMaster = Master & ~BIT0;
  MemoryFence ();
  MmioWrite32 (TB_IPCC_SEND_ID, TB_IPCC_SMP2P);
  if (Master != BIT0) {
    return "stop-busy";
  }
  if (KernelWord (FALSE) != mSlave) {
    return "stop-entry";
  }
  if ((*mSlave & TB_SMP_FATAL) != 0) {
    return "stop-fatal";
  }
  return Error;
}

// Called only after PAS has stopped BOTH images. UniXNU checks item 443
// before loading its firmware. A retained ready/ack would look like a live
// remote. Revalidate the same entries and reset only this session's word
// and four FIFO cursors, never a partition, name, payload or a live peer.
STATIC
BOOLEAN
ClearStoppedLink (UINT32 AckWord)
{
  UINTN I;
  BOOLEAN Ok = FALSE;
  QcomSmemPartition Part;
  // Both PAS calls have completed. Only retire extra flags that were
  // actually present in this session's ACK. A new flag or fatal after
  // the ACK must leave the peer word and FIFO cursors untouched.
  if (((AckWord & (TB_SMP_STOP_ACK | TB_SMP_FATAL)) != TB_SMP_STOP_ACK) ||
      !LockSmem ()) {
    return FALSE;
  }
  if ((qcom_smem_partition (&mSmem, 0, 2, &Part) != QcomSmemOk) ||
      (Part.offset != mPart.offset) || (Part.size != mPart.size) ||
      (Part.cacheline != mPart.cacheline) ||
      (KernelWord (TRUE) != mMaster) || (KernelWord (FALSE) != mSlave) ||
      (*mMaster != 0) || ((*mSlave & ~(TB_SMP_READY | AckWord)) != 0)) {
    goto Done;
  }
  if (mDesc != NULL) {
    if ((volatile UINT32 *)SmemItem (478, 32, FALSE) != mDesc) {
      goto Done;
    }
    for (I = 0; I < 4; I++) {
      if ((mDesc[I] >= TB_GLINK_FIFO_SIZE) || ((mDesc[I] & 7U) != 0)) {
        goto Done;
      }
    }
    for (I = 0; I < 4; I++) {
      mDesc[I] = 0;
    }
  }
  *mSlave = 0;
  MemoryFence ();
  Ok = (*mSlave == 0) && (*mMaster == 0) &&
       ((mDesc == NULL) || ((mDesc[0] | mDesc[1] | mDesc[2] | mDesc[3]) == 0));
Done:
  UnlockSmem ();
  return Ok;
}

STATIC
BOOLEAN
FreeMetadata (TB_DSP_IMAGE *Image)
{
  if (EFI_ERROR (gDS->SetMemorySpaceAttributes (Image->Metadata, SIZE_64KB, Image->Attributes)) ||
      EFI_ERROR (gBS->FreePages (Image->Metadata, EFI_SIZE_TO_PAGES (SIZE_64KB)))) {
    return FALSE;
  }
  Image->Metadata = 0;
  return TRUE;
}

STATIC
CONST CHAR8 *
StopRunningDsp (VOID)
{
  TB_RSC_REGS R;
  CONST CHAR8 *Error;
  UINT32 AckWord;
  // A selection may arrive between AUTH_RESET and the first ready signal.
  // Do not negotiate a new GLINK channel just to shut the DSP down.
  if (mStage == TbDspWaiting) {
    UINTN Wait;
    for (Wait = 0; Wait < TB_SMP_TIMEOUT_MS && !PeerReady (); Wait++) {
      if (Wait % 200 == 0) {
        MmioWrite32 (TB_IPCC_SEND_ID, TB_IPCC_SMP2P);
      }
      MicroSecondDelay (1000);
    }
  }
  Error = RequestStop (&AckWord);
  if (Error != NULL) {
    return Error;
  }
  // QcomPkg calls PAS_SHUTDOWN (service 2, command 6) UNLOCK_XPU.
  if (!TbPilCall (TZ_PIL_UNLOCK_XPU_ID, TZ_PIL_UNLOCK_XPU_ID_PARAM_ID, TB_ADSP_PAS_ID, 0, 0)) {
    return "pas-adsp";
  }
  if (!TbPilCall (TZ_PIL_UNLOCK_XPU_ID, TZ_PIL_UNLOCK_XPU_ID_PARAM_ID, TB_ADSP_DTB_PAS_ID, 0, 0)) {
    return "pas-dtb";
  }
  MemoryFence ();
  if (mDesc != NULL) {
    MmioWrite32 (TB_IPCC_RECV_DISABLE, TB_IPCC_ADSP_GLINK);
    MmioWrite32 (TB_IPCC_RECV_DISABLE, TB_IPCC_SMP2P);
    MmioWrite32 (TB_IPCC_RECV_CLEAR, TB_IPCC_ADSP_GLINK);
    MmioWrite32 (TB_IPCC_RECV_CLEAR, TB_IPCC_SMP2P);
  }
  if (!ClearStoppedLink (AckWord)) {
    return "smem";
  }
  if (!AdspLoadState (FALSE)) {
    return "qmp-off";
  }
  // Drop the LP0 BCM vote (commit, invalid, 0/0) and the two LPASS
  // proxy rails. Do not zero the application processor's shared CX/XO.
  TbRscInitRegs (&R);
  if (EFI_ERROR (TbRpmhVoteActive (&R, 0x50050U, BIT30)) ||
      EFI_ERROR (TbRpmhVoteActive (&R, 0x30040U, 0)) ||
      EFI_ERROR (TbRpmhVoteActive (&R, 0x30030U, 0))) {
    return "rpmh-off";
  }
  if (!FreeMetadata (&mAdsp) || !FreeMetadata (&mDtb)) {
    return "metadata";
  }
  MemoryFence ();
  return (*mSlave == 0) ? NULL : "smp2p-active";
}

CONST CHAR8 *
TbChargeStop (VOID)
{
  if (mStage == TbDspReading) {
    DropDspImage (&mDtb);
    DropDspImage (&mAdsp);
  } else if ((mStage == TbDspWaiting) || (mStage == TbDspRunning)) {
    BOOLEAN Ready = TbChargeProgress ().Capacity;
    // There is a single cooperative poller. Detach before asking for STOP.
    mBatteryChannel = NULL;
    TbGaugeLinkDown (&mGauge);
    mStopReason = StopRunningDsp ();
    // In a degraded menu, all real stop operations still run. Latch a
    // missing session even if arming or performing the reset itself fails.
    if ((mStopReason == NULL) && !Ready) {
      mStopReason = "gauge-not-ready";
    }
  }
  mStage = (mStopReason == NULL) ? TbDspStopped : TbDspUnsafe;
  return mStopReason;
}

VOID
TbChargePoll (UINT32 Now, TB_CHARGE_VIEW *View)
{
  UINT32 Request[6];
  if (mStage == TbDspReading) {
    AdvanceLoad (Now);
  }
  if (mStage == TbDspWaiting) {
    AdvanceLink (Now);
  } else if ((mStage == TbDspRunning) && (mDesc == NULL) &&
             (Now - mWaitStart < TB_SMP_TIMEOUT_MS) && (Now - mLastKick >= 200U)) {
    // An SMEM allocation can briefly contend with the remote. Try again
    // without ever starting a second PAS session or resetting a live FIFO.
    mLastKick = Now;
    if ((KernelWord (FALSE) == mSlave) && (*mSlave == TB_SMP_READY)) {
      StartLink ();
    }
  }
  if ((mBatteryChannel == NULL) || mGlink.broken) {
    TbGaugeLinkDown (&mGauge);
    TbGaugeView (&mGauge, Now, View);
    return;
  }
  if (mGlink.rx.data == NULL) {
    UINT8 *Rx = SmemItem (480, TB_GLINK_FIFO_SIZE, FALSE);
    if (Rx != NULL) {
      qcom_glink_set_rx (&mGlink, Rx, TB_GLINK_FIFO_SIZE);
    }
  }
  mGauge.Now = Now;
  qcom_glink_poll (&mGlink);
  if (mBatteryChannel->up && !mGlink.broken) {
    if (TbGaugeRequest (&mGauge, Request)) {
      if (qcom_glink_send (&mGlink, mBatteryChannel, Request, sizeof (Request)) == QcomGlinkOk) {
        mGauge.Sent = Now;
        mGauge.Pending = TRUE;
      }
    }
    qcom_glink_poll (&mGlink);
  }
  if (!mBatteryChannel->up || mGlink.broken) {
    TbGaugeLinkDown (&mGauge);
  }
  TbGaugeView (&mGauge, Now, View);
}
