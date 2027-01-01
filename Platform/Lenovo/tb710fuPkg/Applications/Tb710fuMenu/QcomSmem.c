/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Adapted for EDK II from limingerf/UniXNU-tb710fu@a5a040f, package/Tb710fuAdsp/QcomSmem.c. */
#include "QcomSmem.h"

#define TOC_MAGIC 0x434f5424u   /* "$TOC" */
#define PART_MAGIC 0x54525024u  /* "$PRT" */
#define CANARY 0xa5a5u
#define TOC_HEADER 32u
#define TOC_ENTRY 48u
#define PART_HEADER 32u
#define ENTRY 16u

UINT32 qcom_smem_read32(const QcomSmem *smem, UINT32 offset) {return *(volatile UINT32 *)(smem->base + offset);}
void qcom_smem_write32(const QcomSmem *smem, UINT32 offset, UINT32 value)
{
    *(volatile UINT32 *)(smem->base + offset) = value;
#if defined(__aarch64__)
    __asm__ volatile("dmb oshst" ::: "memory");
#endif
}
static UINT32 rd(const QcomSmem *s, UINT32 at) {return qcom_smem_read32(s, at);}
static int fits(UINT64 at, UINT64 length, UINT64 size) {return at <= size && length <= size - at;}
static UINT32 align_up(UINT32 value, UINT32 to) {return (value + to - 1) & ~(to - 1);}

int qcom_smem_partition(const QcomSmem *smem, UINT16 host, UINT16 remote, QcomSmemPartition *out)
{
    if (!smem || !smem->base || smem->size < 0x2000 || (smem->size & 0xfff)) return QcomSmemNoTable;
    const UINT32 toc = smem->size - 0x1000;
    if (rd(smem, toc) != TOC_MAGIC || rd(smem, toc + 4) != 1) return QcomSmemNoTable;
    const UINT32 count = rd(smem, toc + 8);
    if (count > (0x1000 - TOC_HEADER) / TOC_ENTRY) return QcomSmemNoTable;
    for (UINT32 i = 0; i < count; ++i) {
        const UINT32 e = toc + TOC_HEADER + i * TOC_ENTRY;
        const UINT32 offset = rd(smem, e), size = rd(smem, e + 4), hosts = rd(smem, e + 12), cacheline = rd(smem, e + 16);
        const UINT16 h0 = (UINT16)hosts, h1 = (UINT16)(hosts >> 16);
        if (!offset || !size) continue;
        if (!((h0 == host && h1 == remote) || (h0 == remote && h1 == host))) continue;
        if (!fits(offset, size, toc) || size < PART_HEADER + 2 * ENTRY || (offset & 7)) return QcomSmemBadPartition;
        if (cacheline & (cacheline - 1)) return QcomSmemBadPartition;
        if (rd(smem, offset) != PART_MAGIC || rd(smem, offset + 4) != hosts || rd(smem, offset + 8) != size) return QcomSmemBadPartition;
        const UINT32 free_uncached = rd(smem, offset + 12), free_cached = rd(smem, offset + 16);
        if (free_uncached < PART_HEADER || free_uncached > free_cached || free_cached > size) return QcomSmemBadPartition;
        *out = (QcomSmemPartition){offset, size, cacheline ? cacheline : 8u, h0, h1};
        return QcomSmemOk;
    }
    return QcomSmemNoPartition;
}

/* Walks the uncached list; returns the offset (relative to the partition) where it ends, or the item's entry when found. */
static int walk_uncached(const QcomSmem *smem, const QcomSmemPartition *p, UINT16 item, UINT32 *at_out, int *found)
{
    const UINT32 end = rd(smem, p->offset + 12);
    UINT32 at = PART_HEADER;
    *found = 0;
    while (at < end) {
        if (!fits(at, ENTRY, end)) return QcomSmemCorrupt;
        const UINT32 w0 = rd(smem, p->offset + at), size = rd(smem, p->offset + at + 4), pads = rd(smem, p->offset + at + 8);
        if ((w0 & 0xffff) != CANARY) return QcomSmemCorrupt;
        const UINT32 padding_header = pads >> 16;
        if ((UINT64)at + ENTRY + padding_header + size > end) return QcomSmemCorrupt;
        if ((w0 >> 16) == item) {*found = 1; *at_out = at; return QcomSmemOk;}
        at += ENTRY + padding_header + size;
    }
    if (at != end) return QcomSmemCorrupt;
    *at_out = at;
    return QcomSmemOk;
}

int qcom_smem_find(const QcomSmem *smem, const QcomSmemPartition *p, UINT16 item, UINT32 *offset, UINT32 *size)
{
    UINT32 at;
    int found, rc = walk_uncached(smem, p, item, &at, &found);
    if (rc) return rc;
    if (found) {
        const UINT32 bytes = rd(smem, p->offset + at + 4), pads = rd(smem, p->offset + at + 8);
        if ((pads & 0xffff) > bytes) return QcomSmemCorrupt;
        *offset = p->offset + at + ENTRY + (pads >> 16);
        *size = bytes - (pads & 0xffff);
        return QcomSmemOk;
    }
    /* Cached items: each entry sits at the end of its cache line slot, its data right below it. */
    const UINT32 header = align_up(ENTRY, p->cacheline), last = rd(smem, p->offset + 16);
    if (p->size < header) return QcomSmemCorrupt;
    UINT32 e = p->size - header;
    while (e > last) {
        const UINT32 w0 = rd(smem, p->offset + e), bytes = rd(smem, p->offset + e + 4), pads = rd(smem, p->offset + e + 8);
        if ((w0 & 0xffff) != CANARY || bytes > e || (pads & 0xffff) > bytes) return QcomSmemCorrupt;
        if ((w0 >> 16) == item) {*offset = p->offset + e - bytes; *size = bytes - (pads & 0xffff); return QcomSmemOk;}
        if (e < bytes + header) return QcomSmemCorrupt;
        e -= bytes + header;
    }
    return QcomSmemMissing;
}

int qcom_smem_alloc(const QcomSmem *smem, const QcomSmemPartition *p, UINT16 item, UINT32 size)
{
    UINT32 at;
    int found, rc = walk_uncached(smem, p, item, &at, &found);
    if (rc) return rc;
    if (found) return QcomSmemExists;
    UINT32 offset, bytes;
    if (qcom_smem_find(smem, p, item, &offset, &bytes) == QcomSmemOk) return QcomSmemExists;
    const UINT32 aligned = align_up(size, 8), need = ENTRY + aligned;
    if (!size || aligned < size || (UINT64)at + need > rd(smem, p->offset + 16)) return QcomSmemNoSpace;
    qcom_smem_write32(smem, p->offset + at, CANARY | (UINT32)item << 16);
    qcom_smem_write32(smem, p->offset + at + 4, aligned);
    qcom_smem_write32(smem, p->offset + at + 8, aligned - size);  /* padding_data, padding_header 0 */
    qcom_smem_write32(smem, p->offset + at + 12, 0);
    for (UINT32 i = 0; i < aligned; i += 4) qcom_smem_write32(smem, p->offset + at + ENTRY + i, 0);
    /* The entry is complete before the free mark moves over it. */
    qcom_smem_write32(smem, p->offset + 12, at + need);
    return QcomSmemOk;
}
