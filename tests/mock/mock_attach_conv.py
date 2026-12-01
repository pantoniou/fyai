#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""An event generator for the conversations of the project server, written
with python/fyai_source.py: it attaches as `slack`, and runs the steps that
the command line gives, in order. It never sends an event again by itself:
what fyai must not lose, fyai holds in the inbox of the member.

usage: mock_attach_conv.py SOCKET LOG SCALE STEP...

  send ID ROOM TEXT   send a `message` event, whose cursor is its id
  ack ID              wait for the acknowledgement of the event ID
  file PATH           wait until PATH exists
  gone PATH           wait until PATH has gone (not used by every test)
  close               leave the server

What the callbacks saw goes to the log, one JSON object a line.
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
steps = sys.argv[4:]
log = open(logpath, "a", encoding="utf-8")
lock = threading.Lock()
cond = threading.Condition()
acks = {}

KIND = {
    "name": "message",
    "schema": {"type": "object", "required": ["room", "text"],
               "properties": {"room": {"type": "string"},
                              "text": {"type": "string"}}},
    "conversation": ["/room"],
}
# How old an event of the kind may get, seconds, when the case sets it.
for _key in ("stale", "max_age"):
    if os.environ.get("MOCK_ATTACH_" + _key.upper()):
        KIND[_key] = int(os.environ["MOCK_ATTACH_" + _key.upper()])


def record(**fields):
    with lock:
        log.write(json.dumps(fields) + "\n")
        log.flush()


def on_ack(ack):
    record(ack=dict(ack))
    with cond:
        acks[ack.id] = ack
        cond.notify_all()


def on_rejected(ident, why):
    record(rejected={"id": ident, "problems": why})


src = fyai_source.Source("slack", [KIND], on_ack=on_ack,
                         on_rejected=on_rejected,
                         backoff=0.1, backoff_max=1,
                         log=lambda *a: record(log=" ".join(map(str, a))))
info = src.start_attach(path, timeout=30 * scale)
record(attached=info)


def deadline():
    return time.monotonic() + 60 * scale


i = 0
while i < len(steps):
    step = steps[i]
    if step == "send":
        ident, room, text = steps[i + 1:i + 4]
        src.send("message", ident, {"room": room, "text": text}, cursor=ident)
        i += 4
    elif step == "ack":
        ident = steps[i + 1]
        end = deadline()
        with cond:
            while ident not in acks:
                if time.monotonic() > end:
                    record(timeout="ack " + ident)
                    raise SystemExit("no ack of %s" % ident)
                cond.wait(0.1)
        i += 2
    elif step == "file":
        end = deadline()
        while not os.path.exists(steps[i + 1]):
            if time.monotonic() > end:
                record(timeout="file " + steps[i + 1])
                raise SystemExit("no file " + steps[i + 1])
            time.sleep(0.05)
        i += 2
    elif step == "close":
        src.close()
        i += 1
    else:
        raise SystemExit("unknown step " + step)
record(done=True)
src.close()
