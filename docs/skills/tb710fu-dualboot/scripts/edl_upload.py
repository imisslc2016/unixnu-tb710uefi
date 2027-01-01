#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Upload the EDL loader over Sahara and stop (no GPT dump). Leaves the device in firehose mode."""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import edl_probe4 as E  # noqa: E402

if __name__ == "__main__":
    E.gpt_dump = lambda ser: 0
    try:
        rc = E.main()
    finally:
        try:
            E._logf.close()
        except Exception:
            pass
    print("upload_done rc=", rc)
    sys.exit(rc)
