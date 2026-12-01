#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Try to attach one source for each name, with python/fyai_source.py.

usage: mock_attach_names.py SOCKET NAME...

It prints a line for each name: `NAME ok` after the attach was accepted, or
`NAME refused: REASON`. A name that attached is closed before the next, so a
name is free for the one after it.
"""
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                os.pardir, os.pardir, "python"))
import fyai_source  # noqa: E402

KIND = {"name": "note", "schema": {"type": "object"}}

path = sys.argv[1]
for name in sys.argv[2:]:
    src = fyai_source.Source(name, [KIND], backoff=0.1, backoff_max=1,
                             log=lambda *a: None)
    try:
        src.start_attach(path, timeout=30)
        print("%s ok" % name, flush=True)
    except fyai_source.AttachRefused as exc:
        print("%s refused: %s" % (name, exc), flush=True)
    src.close()
