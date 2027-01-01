#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Minimal Firehose client over the 9008 COM port (read/program/reset)."""
import struct
import time

import serial
import serial.tools.list_ports

SECTOR = 4096
MAX_PAYLOAD = 1 << 20  # 1 MiB, matches configure MaxPayloadSizeToTargetInBytes


def find_port():
    for p in serial.tools.list_ports.comports():
        desc = (p.description or "") + " " + (p.name or "")
        if "QDLoader" in desc or "9008" in desc or (p.vid == 0x05C6 and p.pid == 0x9008):
            return p.device
    return None


class FirehoseError(RuntimeError):
    pass


class Firehose:
    def __init__(self, port=None, log=print):
        self.port = port or find_port()
        if not self.port:
            raise FirehoseError("no 9008 COM port")
        self.ser = serial.Serial(port=self.port, baudrate=115200, timeout=0.05, write_timeout=120)
        self.buf = bytearray()
        self.log = log
        self.buf += self.ser.read(65536) or b""

    def close(self):
        try:
            self.ser.close()
        except Exception:
            pass

    # ---- low level framing ----
    def _fill(self, deadline):
        try:
            d = self.ser.read(65536)
        except Exception as e:
            self.log(f"[pipe] read exc {e!r}")
            return False
        if d:
            self.buf += d
            return True
        return time.time() < deadline

    def read_doc(self, timeout):
        end = time.time() + timeout
        while True:
            i = self.buf.find(b"</data>")
            if i >= 0:
                j = i + len(b"</data>")
                doc = bytes(self.buf[:j])
                del self.buf[:j]
                return doc
            if time.time() > end:
                raise FirehoseError(f"read_doc timeout pending={len(self.buf)}")
            self._fill(end)

    def read_exact(self, n, timeout):
        end = time.time() + timeout
        while len(self.buf) < n:
            if time.time() > end:
                raise FirehoseError(f"read_exact {n} got {len(self.buf)}")
            self._fill(end)
        data = bytes(self.buf[:n])
        del self.buf[:n]
        return data

    def cmd(self, xml, timeout=20.0, tag="cmd", quiet=False):
        if xml:
            self.ser.write(xml.encode())
            self.ser.flush()
        end = time.time() + timeout
        while time.time() < end:
            doc = self.read_doc(max(0.2, end - time.time()))
            s = doc.decode("utf-8", "replace")
            if "<response" in s:
                val = s.split('value="')[1].split('"')[0] if 'value="' in s else "?"
                if val != "ACK" and not quiet:
                    self.log(f"[{tag}] response={val} raw={s[:400]}")
                return val, s
            if "<log" in s:
                if not quiet:
                    v = s.split('value="')[1].split('"')[0] if 'value="' in s else s[:150]
                    self.log(f"[{tag}] log: {v}")
                continue
            if not quiet:
                self.log(f"[{tag}] other: {s[:200]}")
        raise FirehoseError(f"[{tag}] no response")

    # ---- commands ----
    def nop(self):
        return self.cmd('<?xml version="1.0" ?><data><nop /></data>', timeout=8.0, tag="nop")

    def configure(self, max_payload=MAX_PAYLOAD):
        xml = ('<?xml version="1.0" encoding="UTF-8" ?><data><configure MemoryName="ufs" Verbose="0" '
               'AlwaysValidate="0" MaxDigestTableSizeInBytes="2048" '
               f'MaxPayloadSizeToTargetInBytes="{max_payload}" '
               'ZLPAwareHost="1" SkipStorageInit="0" SkipWrite="0"/></data>')
        return self.cmd(xml, timeout=20.0, tag="configure")

    def read(self, lun, lba, count, timeout=None):
        xml = ('<?xml version="1.0" ?><data><read '
               f'SECTOR_SIZE_IN_BYTES="{SECTOR}" num_partition_sectors="{count}" '
               f'physical_partition_number="{lun}" start_sector="{lba}"/>\n</data>')
        val, raw = self.cmd(xml, timeout=20.0, tag="read")
        if val != "ACK":
            raise FirehoseError(f"read NAK {raw[:300]}")
        nbytes = count * SECTOR
        if timeout is None:
            timeout = max(30.0, nbytes / (4 * 1024 * 1024))
        data = self.read_exact(nbytes, timeout)
        val2, raw2 = self.cmd("", timeout=30.0, tag="read-end")
        if val2 != "ACK":
            raise FirehoseError(f"read end {val2} {raw2[:200]}")
        return data

    def erase(self, lun, lba, sectors):
        xml = ('<?xml version="1.0" ?><data><erase '
               f'SECTOR_SIZE_IN_BYTES="{SECTOR}" num_partition_sectors="{sectors}" '
               f'physical_partition_number="{lun}" start_sector="{lba}"/>\n</data>')
        return self.cmd(xml, timeout=600.0, tag="erase")

    def program_chunks(self, lun, start_sector, total_sectors, chunks, tag="program", progress=64 << 20):
        """chunks: iterable of bytes; sum must equal total_sectors*SECTOR (multiple of SECTOR)."""
        total = total_sectors * SECTOR
        xml = ('<?xml version="1.0" ?><data><program '
               f'SECTOR_SIZE_IN_BYTES="{SECTOR}" num_partition_sectors="{total_sectors}" '
               f'physical_partition_number="{lun}" start_sector="{start_sector}"/>\n</data>')
        val, raw = self.cmd(xml, timeout=30.0, tag=tag + "-start")
        if val != "ACK":
            raise FirehoseError(f"program start NAK {raw[:300]}")
        sent = 0
        t0 = time.time()
        next_report = progress
        pending = bytearray()
        for c in chunks:
            if not c:
                continue
            pending += c
            while len(pending) >= MAX_PAYLOAD:
                blk = bytes(pending[:MAX_PAYLOAD])
                del pending[:MAX_PAYLOAD]
                self.ser.write(blk)
                sent += len(blk)
                if sent >= next_report:
                    el = max(time.time() - t0, 1e-6)
                    self.log(f"[{tag}] {sent / 2**20:.0f}/{total / 2**20:.0f} MiB "
                             f"{sent / 2**20 / el:.1f} MiB/s")
                    next_report += progress
        if pending:
            if len(pending) % SECTOR:
                pending += bytes(SECTOR - len(pending) % SECTOR)
            self.ser.write(bytes(pending))
            sent += len(pending)
        self.ser.flush()
        if sent != total:
            raise FirehoseError(f"[{tag}] sent {sent} != expected {total}")
        # final response
        end = time.time() + 600.0
        while time.time() < end:
            doc = self.read_doc(max(1.0, end - time.time()))
            s = doc.decode("utf-8", "replace")
            if "<response" in s:
                v = s.split('value="')[1].split('"')[0] if 'value="' in s else "?"
                if v != "ACK":
                    raise FirehoseError(f"[{tag}] final {v}: {s[:400]}")
                el = time.time() - t0
                self.log(f"[{tag}] ACK {total / 2**20:.1f} MiB in {el:.1f}s ({total / 2**20 / max(el, 1e-6):.1f} MiB/s)")
                return el
            if "<log" in s:
                self.log(f"[{tag}] log: {s[:200]}")
        raise FirehoseError(f"[{tag}] no final response")

    def program_bytes(self, lun, start_sector, data, tag="program"):
        if len(data) % SECTOR:
            data = data + bytes(SECTOR - len(data) % SECTOR)
        return self.program_chunks(lun, start_sector, len(data) // SECTOR, [data], tag=tag)

    def power_reset(self):
        try:
            self.cmd('<?xml version="1.0" ?><data><power value="reset"/></data>', timeout=5.0, tag="reset", quiet=True)
        except Exception:
            pass


def crc_check_header(hdr):
    import zlib
    raw = bytearray(hdr[:92])
    raw[16:20] = b"\0\0\0\0"
    return (zlib.crc32(bytes(raw)) & 0xFFFFFFFF) == struct.unpack_from("<I", hdr, 16)[0]
