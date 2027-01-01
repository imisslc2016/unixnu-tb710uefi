/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Adapted for EDK II from limingerf/UniXNU-tb710fu@a5a040f, package/Tb710fuAdsp/QcomSmem.h. */
/* Qualcomm shared memory (SMEM): the partition table at the end of the region, the private partitions two processors share, and the
 * items in them (uncached ones growing up from the partition header, cached ones down from its end). Every access is an aligned 32-bit
 * one, so the code works on a device mapping. Allocation must run with the hardware mutex held (the caller takes it); nothing here
 * waits. */
#ifndef QCOM_SMEM_H
#define QCOM_SMEM_H
#include <Uefi.h>
#ifdef __cplusplus
extern "C" {
#endif

#define QCOM_SMEM_HOST_APPS 0u
#define QCOM_SMEM_HOST_GLOBAL 0xfffeu

typedef struct {
    volatile UINT8 *base;
    UINT32 size;
} QcomSmem;

typedef struct {
    UINT32 offset, size, cacheline;  /* offset of the partition header from the SMEM base */
    UINT16 host0, host1;
} QcomSmemPartition;

enum {
    QcomSmemOk = 0,
    QcomSmemNoTable = -1,
    QcomSmemNoPartition = -2,
    QcomSmemBadPartition = -3,
    QcomSmemCorrupt = -4,
    QcomSmemExists = -5,
    QcomSmemNoSpace = -6,
    QcomSmemMissing = -7,
};

/* The partition shared by the two hosts (QCOM_SMEM_HOST_GLOBAL twice for the global one). */
int qcom_smem_partition(const QcomSmem *smem, UINT16 host, UINT16 remote, QcomSmemPartition *out);
/* Offset of the item's data from the SMEM base and its size; QcomSmemMissing when the item is not there. */
int qcom_smem_find(const QcomSmem *smem, const QcomSmemPartition *part, UINT16 item, UINT32 *offset, UINT32 *size);
/* Allocates an uncached item of size bytes (rounded up to 8). QcomSmemExists if it is there already (not an error for callers that
 * only need it to exist). Hardware mutex held by the caller. */
int qcom_smem_alloc(const QcomSmem *smem, const QcomSmemPartition *part, UINT16 item, UINT32 size);

UINT32 qcom_smem_read32(const QcomSmem *smem, UINT32 offset);
void qcom_smem_write32(const QcomSmem *smem, UINT32 offset, UINT32 value);

#ifdef __cplusplus
}
#endif
#endif
