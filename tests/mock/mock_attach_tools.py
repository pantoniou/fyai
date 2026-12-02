#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""An event generator written with python/fyai_source.py that serves a tool.

usage: mock_attach_tools.py SOCKET LOG SCALE [GATE]

It attaches as the source `slack`, sends one event of a kind that binds the
arguments of its tool `reply`, and waits until the model of the conversation
calls `mcp__slack__reply`: the call must come to the handler here with the
arguments that the event bound. What the handler saw goes to the log, one JSON
object a line, for the test (doc/event-attach-sdd.md, "Tools of an attached
source"). With GATE it sends the event only after the file GATE exists.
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
state = {"calls": 0, "acked": False}

KIND = {
    "name": "message",
    "schema": {"type": "object", "required": ["room", "text"],
               "properties": {"room": {"type": "string"},
                              "text": {"type": "string"}}},
    "conversation": ["/room"],
    "actions": {"reply": {"bind": {"room": "/room"}}},
}


def record(**fields):
    with lock:
        log.write(json.dumps(fields) + "\n")
        log.flush()


def on_ack(ack):
    record(ack=dict(ack))
    with cond:
        state["acked"] = True
        cond.notify_all()


src = fyai_source.Source("slack", [KIND], on_ack=on_ack, backoff=0.1,
                         backoff_max=1,
                         log=lambda *a: record(log=" ".join(map(str, a))))


@src.tool("reply", "Reply in the room of the event.",
          {"type": "object", "required": ["room", "text"],
           "properties": {"room": {"type": "string"},
                          "text": {"type": "string"}}})
def reply(args):
    record(call=args)
    with cond:
        state["calls"] += 1
        cond.notify_all()
    return "tool-replied"


info = src.start_attach(path, timeout=30 * scale)
record(attached=info)
if len(sys.argv) > 4:
    gate_end = time.monotonic() + 40 * scale
    while not os.path.exists(sys.argv[4]) and time.monotonic() < gate_end:
        time.sleep(0.05)
src.send("message", "t1", {"room": "r1", "text": "hello tools"}, cursor="c1")
end = time.monotonic() + 40 * scale
with cond:
    while not (state["calls"] and state["acked"]):
        if time.monotonic() > end:
            record(timeout=dict(state))
            break
        cond.wait(0.1)
src.close()
record(done=True)
