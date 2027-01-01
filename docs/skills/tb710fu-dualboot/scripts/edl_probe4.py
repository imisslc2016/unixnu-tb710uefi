#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Read-only 9008 probe v3: reset -> HELLO_RSP(f5=0) -> upload loader -> firehose configure -> GPT.

No program/erase/write command exists in this script.
"""
import json
import os
import struct
import sys
import time
import hashlib

import serial
import serial.tools.list_ports

BASE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(BASE, "probe")
os.makedirs(OUT, exist_ok=True)
LOADER = os.environ.get("TB710FU_LOADER", "xbl_s_devprg_ns.melf")
SECTOR = 4096
LUN = 4

_log_path = os.path.join(OUT, "probe4.log")
_logf = open(_log_path, "w", encoding="utf-8")


def log(msg=""):
    line = str(msg)
    print(line, flush=True)
    _logf.write(line + "\n")
    _logf.flush()


def find_port():
    for p in serial.tools.list_ports.comports():
        desc = (p.description or "") + " " + (p.name or "")
        if "QDLoader" in desc or "9008" in desc or (p.vid == 0x05C6 and p.pid == 0x9008):
            return p.device
    return None


def open_port(port):
    s = serial.Serial()
    s.port = port
    s.baudrate = 115200
    s.timeout = 0.05
    s.write_timeout = 15
    s.open()
    return s


class Session:
    def __init__(self, ser):
        self.ser = ser
        self.buf = bytearray()

    def read_pkt(self, timeout=5.0):
        end = time.time() + timeout
        while len(self.buf) < 8:
            if time.time() > end:
                return None
            try:
                d = self.ser.read(4096)
            except Exception as e:
                log(f"[ser] read exc: {e!r}")
                return None
            if d:
                self.buf += d
        cmd, ln = struct.unpack("<II", self.buf[:8])
        if ln < 8 or ln > 0x4000:
            log(f"[ser] bad hdr cmd=0x{cmd:x} len=0x{ln:x}; drop {len(self.buf)}B")
            self.buf.clear()
            return self.read_pkt(max(0.2, end - time.time()))
        while len(self.buf) < ln:
            if time.time() > end:
                return None
            try:
                d = self.ser.read(4096)
            except Exception as e:
                log(f"[ser] read exc: {e!r}")
                return None
            if d:
                self.buf += d
        pkt = bytes(self.buf[:ln])
        del self.buf[:ln]
        return cmd, ln, pkt[8:]

    def write(self, data):
        self.ser.write(data)
        self.ser.flush()


def hello_rsp(sess, version=3, vmin=1, mode=0):
    pkt = struct.pack("<12I", 0x2, 0x30, version, vmin, 0, mode, 1, 2, 3, 4, 5, 6)
    sess.write(pkt)
    log(f"[sahara] tx HELLO_RSP ver={version} min={vmin} field5=0 mode={mode}")


def serve_upload(sess, loader):
    sent = 0
    t0 = time.time()
    got_any = False
    while True:
        pkt = sess.read_pkt(timeout=8.0 if not got_any else 6.0)
        if pkt is None:
            log(f"[sahara] timeout waiting next request at sent={sent}/{len(loader)}")
            return False
        cmd, ln, body = pkt
        got_any = True
        if cmd == 0x12 and len(body) >= 24:
            image_id, offset, length = struct.unpack("<QQQ", body[:24])
            data = loader[offset:offset + length]
            if len(data) < length:
                data += b"\xff" * (length - len(data))
            sess.write(data)
            prev = sent
            sent += length
            if sent < 4096 or (sent // 262144) != (prev // 262144) or sent >= len(loader):
                log(f"[sahara] RD64 id=0x{image_id:x} off=0x{offset:x} len=0x{length:x} sent={sent}/{len(loader)} ({time.time()-t0:.1f}s)")
        elif cmd == 0x3 and len(body) >= 12:
            image_id, offset, length = struct.unpack("<III", body[:12])
            data = loader[offset:offset + length]
            if len(data) < length:
                data += b"\xff" * (length - len(data))
            sess.write(data)
            sent += length
            log(f"[sahara] RD32 id=0x{image_id:x} off=0x{offset:x} len=0x{length:x} sent={sent}/{len(loader)}")
        elif cmd == 0x1:
            log("[sahara] HELLO_REQ again")
            hello_rsp(sess)
        elif cmd == 0x4:
            image_id, status = struct.unpack("<II", body[:8]) if len(body) >= 8 else (-1, -1)
            log(f"[sahara] END_TRANSFER image_id=0x{image_id:x} status=0x{status:x}")
            if status != 0:
                return False
            sess.write(struct.pack("<II", 0x5, 0x8))
            log("[sahara] tx DONE_REQ")
            r = sess.read_pkt(timeout=8.0)
            log(f"[sahara] after DONE -> {None if r is None else (hex(r[0]), hex(r[1]), r[2][:32].hex())}")
            return True
        elif cmd == 0xB:
            log("[sahara] CMD_READY")
        else:
            log(f"[sahara] unexpected cmd=0x{cmd:x} len=0x{ln:x} body={body[:48].hex()}")
            return False


def reset_and_reopen():
    port = find_port()
    if not port:
        log("ERROR: no 9008 port for reset")
        return None
    try:
        s = open_port(port)
        s.write(struct.pack("<II", 0x7, 0x8))
        s.flush()
        log("[reset] sent RESET_REQ")
        time.sleep(0.05)
        try:
            s.close()
        except Exception:
            pass
    except Exception as e:
        log(f"[reset] write/open exc: {e!r}")
    t0 = time.time()
    gone = False
    while time.time() - t0 < 20.0:
        p = find_port()
        if not p:
            gone = True
            time.sleep(0.03)
            continue
        if not gone and time.time() - t0 < 5.0:
            time.sleep(0.03)
            continue
        try:
            s2 = open_port(p)
        except Exception as e:
            time.sleep(0.03)
            continue
        log(f"[reset] port back as {p} after {time.time()-t0:.2f}s (gone={gone})")
        return s2
    log("[reset] port did not come back")
    return None


def read_until(ser, marker, timeout=15.0):
    end = time.time() + timeout
    buf = bytearray()
    while marker not in buf:
        if time.time() > end:
            raise TimeoutError(f"read_until timeout; got {bytes(buf)[:200]!r}")
        d = ser.read(4096)
        if d:
            buf += d
    return bytes(buf)


def read_exact(ser, n, timeout=60.0):
    end = time.time() + timeout
    buf = bytearray()
    while len(buf) < n:
        if time.time() > end:
            raise TimeoutError(f"read_exact wanted {n}, got {len(buf)}")
        d = ser.read(min(65536, n - len(buf)))
        if d:
            buf += d
    return bytes(buf)


def firehose_connect(timeout=30.0):
    cfg_t = ('<?xml version="1.0" encoding="UTF-8" ?><data><configure MemoryName="ufs" Verbose="0" '
             'AlwaysValidate="0" MaxDigestTableSizeInBytes="2048" MaxPayloadSizeToTargetInBytes="1048576" '
             'ZLPAwareHost="1" SkipStorageInit="{ski}" SkipWrite="0"/></data>')
    end = time.time() + timeout
    attempt = 0
    while time.time() < end:
        attempt += 1
        port = find_port()
        if not port:
            time.sleep(0.3)
            continue
        try:
            ser = open_port(port)
        except Exception as e:
            log(f"[fh] open {port} failed: {e!r}")
            time.sleep(0.3)
            continue
        ok = False
        for ski in ("0", "1"):
            log(f"[fh] attempt {attempt} port={port} configure SkipStorageInit={ski}")
            try:
                ser.write(cfg_t.format(ski=ski).encode())
                ser.flush()
                resp = read_until(ser, b"</data>", timeout=5.0).decode("utf-8", "replace")
            except Exception as e:
                log(f"[fh] configure exc: {e!r}")
                break
            log(f"[fh] resp: {resp[:600]}")
            if 'value="ACK"' in resp:
                ok = True
                break
        if ok:
            return ser
        ser.close()
        time.sleep(0.5)
    return None


def fh_read(ser, lun, lba, count, sector=SECTOR, timeout=120.0):
    xml = ('<?xml version="1.0" ?><data><read '
           f'SECTOR_SIZE_IN_BYTES="{sector}" num_partition_sectors="{count}" '
           f'physical_partition_number="{lun}" start_sector="{lba}"/>\n</data>')
    ser.write(xml.encode())
    ser.flush()
    r1 = read_until(ser, b"</data>", timeout=15.0).decode("utf-8", "replace")
    if 'value="ACK"' not in r1:
        raise RuntimeError(f"read respond not ACK: {r1[:400]}")
    data = read_exact(ser, count * sector, timeout=timeout)
    r2 = read_until(ser, b"</data>", timeout=15.0).decode("utf-8", "replace")
    if 'value="ACK"' not in r2:
        raise RuntimeError(f"read final not ACK: {r2[:400]}")
    return data


def guid_str(b):
    return "%08X-%04X-%04X-%s-%s" % (
        struct.unpack("<I", b[0:4])[0], struct.unpack("<H", b[4:6])[0],
        struct.unpack("<H", b[6:8])[0], b[8:10].hex().upper(), b[10:16].hex().upper())


def gpt_dump(ser):
    hdr = fh_read(ser, LUN, 1, 1, SECTOR)
    with open(os.path.join(OUT, f"gpt_header_lun{LUN}.bin"), "wb") as f:
        f.write(hdr)
    if hdr[:8] != b"EFI PART":
        log(f"ERROR: bad GPT signature: {hdr[:16].hex()}")
        return 5
    cur_lba, backup_lba, first_usable, last_usable = struct.unpack("<QQQQ", hdr[24:56])
    entry_lba, num_entries, entry_size, entries_crc = struct.unpack("<QIII", hdr[72:92])
    disk_guid = guid_str(hdr[56:72])
    log(f"[gpt] LUN{LUN} disk_guid={disk_guid} current_lba={cur_lba} backup_lba={backup_lba} "
        f"first_usable={first_usable} last_usable={last_usable}")
    log(f"[gpt] entries_lba={entry_lba} num_entries={num_entries} entry_size={entry_size} entries_crc=0x{entries_crc:08x}")

    total_bytes = num_entries * entry_size
    nsec = (total_bytes + SECTOR - 1) // SECTOR
    entries = fh_read(ser, LUN, entry_lba, nsec, SECTOR)
    with open(os.path.join(OUT, f"gpt_entries_lun{LUN}.bin"), "wb") as f:
        f.write(entries)

    parts = []
    for i in range(num_entries):
        e = entries[i * entry_size:(i + 1) * entry_size]
        if len(e) < 128 or e[:16] == b"\x00" * 16:
            continue
        first_lba, last_lba, attrs = struct.unpack("<QQQ", e[32:56])
        name = e[56:128].decode("utf-16-le", "replace").split("\x00")[0]
        parts.append(dict(index=i, name=name, type_guid=guid_str(e[:16]), part_guid=guid_str(e[16:32]),
                          first_lba=first_lba, last_lba=last_lba, sectors=last_lba - first_lba + 1,
                          size_bytes=(last_lba - first_lba + 1) * SECTOR, attrs=attrs))
    parts.sort(key=lambda x: x["first_lba"])

    log("")
    log(" idx  name                      start_lba     end_lba    sectors       size_GiB  type_guid")
    for p in parts:
        log(f"{p['index']:4d}  {p['name']:<24s} {p['first_lba']:>10d} {p['last_lba']:>10d} {p['sectors']:>10d} "
            f"{p['size_bytes']/1024**3:>10.2f}  {p['type_guid']}")

    gaps = []
    cursor = first_usable
    for p in parts:
        if p["first_lba"] > cursor:
            gaps.append((cursor, p["first_lba"] - 1))
        cursor = max(cursor, p["last_lba"] + 1)
    if cursor <= last_usable:
        gaps.append((cursor, last_usable))
    log("")
    log("[gpt] unallocated gaps inside usable range:")
    for a, b in gaps:
        log(f"  start_lba={a} end_lba={b} sectors={b - a + 1} size_GiB={(b - a + 1) * SECTOR / 1024**3:.3f}")
    log(f"[gpt] usable sectors={(last_usable - first_usable + 1)} "
        f"size_GiB={(last_usable - first_usable + 1) * SECTOR / 1024**3:.2f}")

    summary = dict(lun=LUN, sector_size=SECTOR, disk_guid=disk_guid,
                   current_lba=cur_lba, backup_lba=backup_lba, first_usable=first_usable,
                   last_usable=last_usable, entry_lba=entry_lba, num_entries=num_entries,
                   entry_size=entry_size, entries_crc=entries_crc,
                   total_bytes=(backup_lba + 1) * SECTOR, partitions=parts,
                   gaps=[dict(start_lba=a, end_lba=b, sectors=b - a + 1,
                              size_GiB=(b - a + 1) * SECTOR / 1024**3) for a, b in gaps])
    with open(os.path.join(OUT, f"gpt_lun{LUN}.json"), "w", encoding="utf-8") as f:
        json.dump(summary, f, ensure_ascii=False, indent=2)
    log(f"[done] saved {os.path.join(OUT, f'gpt_lun{LUN}.json')}")
    return 0


def old_main():
    with open(LOADER, "rb") as f:
        loader = f.read()
    log(f"[loader] size={len(loader)} sha256={hashlib.sha256(loader).hexdigest()}")

    ser = reset_and_reopen()
    if ser is None:
        log("ERROR: reset/reopen failed")
        return 2
    sess = Session(ser)
    # drain any stale bytes briefly
    pre = sess.read_pkt(0.3)
    log(f"[pre] {None if pre is None else (hex(pre[0]), hex(pre[1]), pre[2][:48].hex())}")
    if pre is not None and pre[0] == 0x1 and len(pre[2]) >= 48:
        vv = struct.unpack("<12I", pre[2][:48])
        log(f"[pre] HELLO: ver={vv[2]} min={vv[3]} max=0x{vv[4]:x} mode={vv[5]}")
        hello_rsp(sess, vv[2], vv[3], 0)
    else:
        hello_rsp(sess)
    pkt = sess.read_pkt(5.0)
    if pkt is None:
        log("[sahara] no response to HELLO_RSP; retry once")
        hello_rsp(sess)
        pkt = sess.read_pkt(5.0)
    if pkt is None:
        log("ERROR: device silent after HELLO_RSP")
        return 3
    log(f"[sahara] first rx cmd=0x{pkt[0]:x} len=0x{pkt[1]:x} body={pkt[2][:48].hex()}")
    # put the first packet back for serve_upload
    sess.buf[:0] = struct.pack("<II", pkt[0], pkt[1]) + pkt[2]

    if not serve_upload(sess, loader):
        log("ERROR: loader upload failed")
        return 4
    log("[sahara] loader uploaded; waiting firehose enumeration")
    try:
        ser.close()
    except Exception:
        pass
    time.sleep(1.2)

    fser = firehose_connect(30.0)
    if not fser:
        log("ERROR: firehose configure no ACK")
        return 6
    try:
        return gpt_dump(fser)
    finally:
        try:
            fser.close()
        except Exception:
            pass


def main():
    with open(LOADER, "rb") as f:
        loader = f.read()
    log(f"[loader] size={len(loader)} sha256={hashlib.sha256(loader).hexdigest()}")
    port = find_port()
    if not port:
        log("ERROR: no 9008 port")
        return 2
    log(f"[port] {port}")
    ser = open_port(port)
    sess = Session(ser)

    def serve_from_first(first=None):
        if first is not None:
            sess.buf[:0] = struct.pack("<II", first[0], first[1]) + first[2]
        return serve_upload(sess, loader)

    ok = False
    pkt = sess.read_pkt(0.6)
    if pkt is not None:
        log(f"[A] pending cmd=0x{pkt[0]:x} len=0x{pkt[1]:x} body={pkt[2][:48].hex()}")
        if pkt[0] == 0x1 and len(pkt[2]) >= 48:
            vv = struct.unpack("<12I", pkt[2][:48])
            log(f"[A] HELLO: ver={vv[2]} min={vv[3]} max=0x{vv[4]:x} mode={vv[5]}")
            hello_rsp(sess, vv[2], vv[3], 0)
            pkt = sess.read_pkt(4.0)
            if pkt is not None and pkt[0] in (0x12, 0x3):
                log(f"[A] rx cmd=0x{pkt[0]:x} len=0x{pkt[1]:x} body={pkt[2][:48].hex()}")
                ok = serve_from_first(pkt)
            elif pkt is not None:
                log(f"[A] after hello_rsp rx cmd=0x{pkt[0]:x} len=0x{pkt[1]:x} body={pkt[2][:48].hex()}")
        elif pkt[0] in (0x12, 0x3):
            ok = serve_from_first(pkt)
        elif pkt[0] == 0x4:
            log("[A] device already ended transfer; need power cycle")
    if not ok:
        log("[B] send HELLO_RSP(v3,min1,f5=0,mode0)")
        hello_rsp(sess)
        pkt = sess.read_pkt(5.0)
        if pkt is None:
            log("[B] silent")
        else:
            log(f"[B] rx cmd=0x{pkt[0]:x} len=0x{pkt[1]:x} body={pkt[2][:48].hex()}")
            if pkt[0] in (0x12, 0x3):
                ok = serve_from_first(pkt)
            elif pkt[0] == 0x4:
                log("[B] END_TRANSFER error again; device needs fresh power cycle into 9008")
    if not ok:
        log("ERROR: loader upload failed")
        try: ser.close()
        except Exception: pass
        return 4
    log("[sahara] loader uploaded; waiting firehose enumeration")
    try: ser.close()
    except Exception: pass
    time.sleep(1.2)
    fser = firehose_connect(30.0)
    if not fser:
        log("ERROR: firehose configure no ACK")
        return 6
    try:
        return gpt_dump(fser)
    finally:
        try: fser.close()
        except Exception: pass


if __name__ == "__main__":
    rc = 9
    try:
        rc = main()
    except Exception as e:
        import traceback
        log("EXCEPTION: " + repr(e))
        log(traceback.format_exc())
    finally:
        _logf.close()
    sys.exit(rc)
