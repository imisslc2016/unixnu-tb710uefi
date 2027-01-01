#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Send one or more CDC shell commands on COM12 and print the response lines."""
import os, sys, time, serial

port = os.environ.get("TB710FU_PORT", "COM12")
s = serial.Serial(port, 115200, timeout=0.2)
# drain boot log noise
t = time.time()
while time.time() - t < 0.5:
    s.read(65536)

for cmd in sys.argv[1:]:
    print(f">>> {cmd}")
    s.write((cmd + "\n").encode("ascii"))
    s.flush()
    buf = b""
    t0 = time.time()
    idle = 0.0
    # keep reading until we have some TB710FU lines and then 1.2 s of quiet
    while time.time() - t0 < 8.0:
        d = s.read(65536)
        if d:
            buf += d
            idle = 0.0
        else:
            idle += 0.2
            if buf and idle >= 1.2:
                break
    txt = buf.decode("utf-8", "replace")
    for line in txt.replace("\r", "\n").split("\n"):
        if "TB710FU" in line or "SHELL" in line or "FRAME" in line or len(sys.argv) > 2 and sys.argv[-1] == "--all":
            print("   ", line.strip()[:220])
s.close()
