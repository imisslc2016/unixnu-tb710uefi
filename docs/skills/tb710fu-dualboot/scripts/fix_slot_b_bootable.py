#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Reset LUN4 GPT slot attributes so slot B is bootable/active again.

Why: after several failed boot attempts ABL flagged boot_b unbootable
(GPT attr byte6 bit7), so ABL refuses to start Android and falls into
bootloader fastboot ("Failed to boot into userspace fastboot; one or more
components might be unbootable").

Actions (9008 firehose):
 1. read LUN4 primary/backup GPT entries, print current boot_a/boot_b attrs
 2. force boot_b attr byte6 = 0x3F (P3, active, tries=7, succ=0, unbootable=0)
    keep all other entries as-is; recompute entries CRC + header CRC
 3. write entries/headers to primary+backup, verify readback
 4. verify B payload sha (boot_b, vendor_boot_b, vbmeta_b, dtbo_b, init_boot_b)
 5. clear LUN0 misc BCB first 832 bytes if dirty
 6. setbootablestoragedrive=2, power reset
Dry-run unless --apply [--reset].
"""
import hashlib
import os
import struct
import sys
import time
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from fh import Firehose, SECTOR  # noqa: E402

BAK = os.environ.get("TB710FU_BAK", os.path.join(HERE, "backups", "20261227", "lun4"))
B_PARTS = [
    ("boot_b", 454454, 24576),
    ("vendor_boot_b", 624118, 24576),
    ("vbmeta_b", 479082, 16),
    ("dtbo_b", 479098, 6144),
    ("init_boot_b", 674870, 2048),
]


def sha(b):
    return hashlib.sha256(b).hexdigest()


def hdr_crc(h):
    raw = bytearray(h[:92])
    raw[16:20] = b"\0\0\0\0"
    return zlib.crc32(bytes(raw)) & 0xFFFFFFFF


def fix_header(hdr, entries_blob):
    h = bytearray(hdr)
    struct.pack_into("<I", h, 88, zlib.crc32(entries_blob) & 0xFFFFFFFF)
    struct.pack_into("<I", h, 16, 0)
    struct.pack_into("<I", h, 16, hdr_crc(bytes(h)))
    return bytes(h)


def gname(e):
    return e[56:128].decode("utf-16-le", "replace").split("\x00")[0]


def show(entries, esz, tag):
    print(f"-- {tag}")
    for i in range(len(entries) // esz):
        e = entries[i * esz:(i + 1) * esz]
        if e[:16] == b"\0" * 16:
            continue
        nm = gname(e)
        if nm in ("boot_a", "boot_b", "vendor_boot_a", "vendor_boot_b",
                  "init_boot_a", "init_boot_b", "dtbo_a", "dtbo_b",
                  "vbmeta_a", "vbmeta_b"):
            at = struct.unpack_from("<Q", e, 48)[0]
            b6 = (at >> 48) & 0xFF
            print(f"   {nm:14} tg={e[:16].hex()[:8]} attr6=0x{b6:02X} "
                  f"P{b6 & 3} A{(b6 >> 2) & 1} T{(b6 >> 3) & 7} S{(b6 >> 6) & 1} U{(b6 >> 7) & 1}")


def main():
    apply = "--apply" in sys.argv
    do_reset = "--reset" in sys.argv
    fh = Firehose(log=lambda *a, **k: None)
    v, _ = fh.nop(); print("[nop]", v)
    if v != "ACK":
        return 2
    v, _ = fh.configure(); print("[configure]", v)
    if v != "ACK":
        return 3

    hdr = fh.read(4, 1, 1)
    entry_lba, num, esz, _ = struct.unpack_from("<QIII", hdr, 72)
    bak_lba = struct.unpack_from("<Q", hdr, 32)[0]
    nsec = (num * esz + SECTOR - 1) // SECTOR
    bhdr = fh.read(4, bak_lba, 1)
    bentry_lba = struct.unpack_from("<Q", bhdr, 72)[0]
    ent = fh.read(4, entry_lba, nsec)
    bent = fh.read(4, bentry_lba, nsec)
    print(f"[gpt] entry_lba={entry_lba} bak_lba={bak_lba} bentry_lba={bentry_lba} num={num} esz={esz}")
    show(ent, esz, "live primary")
    print("primary==backup entries:", ent == bent)

    new_ent = bytearray(ent)
    changed = False
    for i in range(num):
        e = new_ent[i * esz:(i + 1) * esz]
        if e[:16] == b"\0" * 16:
            continue
        if gname(e) == "boot_b":
            at = struct.unpack_from("<Q", e, 48)[0]
            old_b6 = (at >> 48) & 0xFF
            new_at = (at & ~(0xFF << 48)) | (0x3F << 48)
            struct.pack_into("<Q", new_ent, i * esz + 48, new_at)
            changed = (new_at != at)
            print(f"[fix] boot_b attr6 0x{old_b6:02X} -> 0x3F")
    if not changed:
        print("[fix] boot_b already 0x3F, nothing to change")
    show(bytes(new_ent), esz, "target primary")
    if changed and ent == bent:
        pass
    if not apply:
        print("[dry-run] pass --apply --reset")
        fh.close()
        return 0

    if changed:
        nh = fix_header(hdr, bytes(new_ent))
        nbh = fix_header(bhdr, bytes(new_ent))
        fh.program_bytes(4, entry_lba, bytes(new_ent), tag="l4-pent")
        fh.program_bytes(4, bentry_lba, bytes(new_ent), tag="l4-bent")
        fh.program_bytes(4, 1, nh, tag="l4-phdr")
        fh.program_bytes(4, bak_lba, nbh, tag="l4-bhdr")
        ge = fh.read(4, entry_lba, nsec)
        gbe = fh.read(4, bentry_lba, nsec)
        gh = fh.read(4, 1, 1)
        gbh = fh.read(4, bak_lba, 1)
        ok = (ge == bytes(new_ent) and gbe == bytes(new_ent) and gh == nh and gbh == nbh
              and hdr_crc(gh) == struct.unpack_from("<I", gh, 16)[0]
              and (zlib.crc32(ge) & 0xFFFFFFFF) == struct.unpack_from("<I", gh, 88)[0])
        print(f"[gpt] write verify={ok}")
        if not ok:
            fh.close(); return 4

    # verify B payload sha vs backups
    allok = True
    for nm, lba, nsec2 in B_PARTS:
        d = fh.read(4, lba, nsec2)
        bk = open(os.path.join(BAK, nm + ".img"), "rb").read()
        if len(bk) < len(d):
            bk = bk + b"\0" * (len(d) - len(bk))
        same = d == bk[:len(d)]
        print(f"[B] {nm:14} sha={sha(d)[:16]} backup={sha(bk[:len(d)])[:16]} same={same}")
        allok = allok and same
    print("[B] all match:", allok)

    # clear misc BCB
    l0 = fh.read(0, 1, 1)
    e0, num0, esz0, _ = struct.unpack_from("<QIII", l0, 72)
    n0 = (num0 * esz0 + SECTOR - 1) // SECTOR
    ent0 = fh.read(0, e0, n0)
    misc_lba = None
    for i in range(num0):
        e = ent0[i * esz0:(i + 1) * esz0]
        if e[:16] == b"\0" * 16:
            continue
        if gname(e) == "misc":
            misc_lba = struct.unpack_from("<Q", e, 32)[0]
    print("[misc] lba", misc_lba)
    if misc_lba is not None:
        m = fh.read(0, misc_lba, 1)
        nz = sum(1 for x in m[:832] if x)
        print(f"[misc] BCB nonzero={nz}")
        if nz:
            m2 = bytearray(m); m2[:832] = b"\0" * 832
            fh.program_bytes(0, misc_lba, bytes(m2), tag="misc-bcb")
            chk = fh.read(0, misc_lba, 1)
            print("[misc] cleared nonzero=", sum(1 for x in chk[:832] if x))

    val, _ = fh.cmd('<?xml version="1.0" ?><data>\n<setbootablestoragedrive value="2" /></data>',
                    timeout=15.0, tag="setbootlun")
    print("[setbootablestoragedrive 2]", val)
    if do_reset:
        fh.power_reset()
        time.sleep(0.5)
    fh.close()
    print("[done]")
    return 0


if __name__ == "__main__":
    sys.exit(main())
