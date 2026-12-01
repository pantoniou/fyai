#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""An event generator for a session that listens (--listen-sources), written
with python/fyai_source.py.

usage: mock_attach_listen.py SOCKET LOG SCALE

It attaches the listed source `gen` (the socket may not be there yet: the
library tries again), sends an event that wakes the model, one that the route
of its entry drops and one that its kind refuses, and then tries a name that
`sources` does not list. What it saw goes to the log, one JSON object a line.
"""
import json
import os
import sys
import threading
import time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                os.pardir, os.pardir, "python"))
import fyai_source  # noqa: E402

path, logpath, scale = sys.argv[1], sys.argv[2], float(sys.argv[3])
log = open(logpath, "a", encoding="utf-8")
lock = threading.Lock()
cond = threading.Condition()
seen = {"ack": {}, "rejected": {}}

KIND = {"name": "note",
        "schema": {"type": "object", "required": ["text"],
                   "properties": {"text": {"type": "string"}}}}


def record(**fields):
    with lock:
        log.write(json.dumps(fields) + "\n")
        log.flush()


def on_ack(ack):
    record(ack=dict(ack))
    with cond:
        seen["ack"][ack.id] = ack
        cond.notify_all()


def on_rejected(ident, why):
    record(rejected={"id": ident, "problems": why})
    with cond:
        seen["rejected"][ident] = why
        cond.notify_all()


def wait_for(table, ident):
    end = time.monotonic() + 30 * scale
    with cond:
        while ident not in seen[table]:
            if time.monotonic() > end:
                raise SystemExit("no %s of %s" % (table, ident))
            cond.wait(0.1)


src = fyai_source.Source("gen", [KIND], on_ack=on_ack, on_rejected=on_rejected,
                         backoff=0.1, backoff_max=1, log=lambda *a: None)
record(attached=src.start_attach(path, timeout=30 * scale))
src.send("note", "n1", {"text": "hello from a generator"}, cursor="c1")
src.send("note", "n2", {"text": "drop me"}, cursor="c2")
src.send("note", "n3", {"text": 5}, cursor="c3")
wait_for("rejected", "n3")
wait_for("ack", "n1")
wait_for("ack", "n2")

other = fyai_source.Source("other", [KIND], backoff=0.1, backoff_max=1,
                           log=lambda *a: None)
try:
    other.start_attach(path, timeout=30 * scale)
    record(other="attached")
except fyai_source.AttachRefused as exc:
    record(other="refused", why=str(exc))
other.close()
src.close()
record(done=True)
