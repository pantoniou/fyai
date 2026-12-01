#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""An event generator written with python/fyai_source.py, attached to the
project server (doc/event-attach-sdd.md, section 10).

usage: mock_attach_lib.py SOCKET LOG SCALE

It sends a good event, a bad one, one of an unknown kind and one for a room
that is no branch name; sends one more and goes before fyai acknowledged it;
and attaches again with a queue that holds that event and a new one: the
library forgets the first, as the cursor of the attach says fyai has it, and
sends the second. What the callbacks saw goes to the log, one JSON object a
line, for the test.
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
seen = {"ack": {}, "rejected": {}}
cond = threading.Condition()

KIND = {
    "name": "message",
    "schema": {"type": "object", "required": ["room", "text"],
               "properties": {"room": {"type": "string"},
                              "text": {"type": "string"}}},
    "conversation": ["/room"],
}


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


def on_resume(info, ids):
    record(resume={"info": info, "forgotten": ids})


def wait_for(table, ident):
    end = time.monotonic() + 30 * scale
    with cond:
        while ident not in seen[table]:
            if time.monotonic() > end:
                raise SystemExit("no %s of %s" % (table, ident))
            cond.wait(0.1)


def make(**kw):
    return fyai_source.Source("slack", [KIND], on_ack=on_ack,
                              on_rejected=on_rejected, on_resume=on_resume,
                              backoff=0.1, backoff_max=1,
                              log=lambda *a: record(log=" ".join(map(str, a))),
                              **kw)


a = make()
info = a.start_attach(path, timeout=30 * scale)
record(attached=info)
a.send("message", "e1", {"room": "r1", "text": "hello one"}, cursor="c1")
a.send("message", "e2", {"room": "r1", "text": 42}, cursor="c2")
a.send("bogus", "e3", {}, cursor="c3")
a.send("message", "e4", {"room": "bad name", "text": "x"}, cursor="c4")
for ident in ("e2", "e3", "e4"):
    wait_for("rejected", ident)
wait_for("ack", "e1")

# One more, and the end of the generator before fyai acknowledged it.
a.send("message", "e5", {"room": "r1", "text": "hello five"}, cursor="c5")
a.close()

# Attach with no events until fyai tells the cursor c5: the turn of e5 may
# still be running, and fyai counts a late acknowledgement for the name.
end = time.monotonic() + 30 * scale
while True:
    probe = make()
    info = probe.start_attach(path, timeout=30 * scale)
    probe.close()
    if info.get("cursor") == "c5" or time.monotonic() > end:
        break
    time.sleep(0.2)
assert info.get("cursor") == "c5", info

# The queue of a generator that started again: e5, which fyai has, and e6.
b = make()
b.send("message", "e5", {"room": "r1", "text": "hello five"}, cursor="c5")
b.send("message", "e6", {"room": "r1", "text": "hello six"}, cursor="c6")
info = b.start_attach(path, timeout=30 * scale)
record(reattached=info, queued=b.queued)
wait_for("ack", "e6")
b.close()
record(done=True)
