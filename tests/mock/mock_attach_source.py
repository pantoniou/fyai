#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""A mock event generator that attaches to the project server.

It dials the unix socket of `fyai serve`, says hello, attaches the source
`slack`, and then speaks the MCP messages of the fyai/events extension in
fyai_source_mcp frames (doc/event-attach-sdd.md): it answers initialize,
tools/list, fyai/events/list and ping, and sends events once the kinds were
listed. It writes what it saw, one JSON object a line, to the log, so that the
test can check it.

usage: mock_attach_source.py SOCKET LOG SCALE
"""
import json
import socket
import sys
import time

path, logpath, scale = sys.argv[1], sys.argv[2], float(sys.argv[3])
NAME = "slack"
log = open(logpath, "a", encoding="utf-8")


def record(**fields):
    log.write(json.dumps(fields) + "\n")
    log.flush()


class Peer:
    def __init__(self):
        self.s = socket.socket(socket.AF_UNIX)
        self.s.settimeout(20 * scale)
        self.s.connect(path)
        self.buf = b""

    def send(self, value):
        self.s.sendall((json.dumps(value) + "\n").encode())

    def frame(self, timeout=20):
        self.s.settimeout(timeout * scale)
        while b"\n" not in self.buf:
            chunk = self.s.recv(4096)
            if not chunk:
                return None
            self.buf += chunk
        line, self.buf = self.buf.split(b"\n", 1)
        return json.loads(line)

    def request(self, rid, **fields):
        self.send({"type": "control_request", "request_id": rid,
                   "request": fields})
        while True:
            f = self.frame()
            assert f is not None, "the server closed"
            if f.get("type") == "control_response" and \
                    f["response"]["request_id"] == rid:
                return f["response"]

    def mcp(self, message):
        self.send({"type": "fyai_source_mcp", "message": message})


def connect():
    p = Peer()
    r = p.request("hello", subtype="fyai_hello", version="x", protocol=1,
                  features=[])
    assert r["subtype"] == "success", r
    return p


def attach(deadline, name=NAME):
    """Attach the source; the owner may not run yet."""
    while True:
        p = connect()
        r = p.request("attach", subtype="fyai_source_attach", name=name,
                      version="1")
        if r["subtype"] == "success":
            return p, r
        if "no session" not in r["error"] or time.monotonic() > deadline:
            return p, r
        p.s.close()
        time.sleep(0.1)


KIND = {
    "name": "message",
    "schema": {"type": "object", "required": ["room", "text"],
               "properties": {"room": {"type": "string"},
                              "text": {"type": "string"}}},
    "conversation": ["/room"],
}


def event(p, kind, ident, cursor, data):
    p.mcp({"jsonrpc": "2.0", "method": "notifications/fyai/event",
           "params": {"kind": kind, "id": ident, "cursor": cursor,
                      "data": data}})


def serve(p, until):
    """Answer the owner and send the events; return when `until` says."""
    sent = False
    while True:
        f = p.frame()
        if f is None:
            record(closed=True)
            return
        if f.get("type") != "fyai_source_mcp":
            continue
        m = f["message"]
        record(got=m)
        method = m.get("method")
        if method is None:
            continue
        if method.startswith("notifications/"):
            if until(m):
                return
            continue
        if method == "initialize":
            offered = "fyai/events" in m["params"].get(
                "capabilities", {}).get("experimental", {})
            result = {"protocolVersion": "2024-11-05",
                      "capabilities": {"tools": {}, "experimental": {
                          "fyai/events": {"version": 1}} if offered else {}},
                      "serverInfo": {"name": "mock-attach", "version": "1"}}
            record(offered=offered)
        elif method == "tools/list":
            result = {"tools": []}
        elif method == "fyai/events/list":
            result = {"kinds": [KIND]}
        else:
            result = {}
        p.mcp({"jsonrpc": "2.0", "id": m["id"], "result": result})
        if method == "fyai/events/list" and not sent:
            sent = True
            event(p, "message", "e1", "c1", {"room": "r1", "text": "hello one"})
            event(p, "message", "e2", "c2", {"room": "r1", "text": 42})
            event(p, "bogus", "e3", "c3", {})
            event(p, "message", "e4", "c4", {"room": "bad name", "text": "x"})


def acked(m):
    return m["method"] == "notifications/fyai/ack" and \
        m["params"].get("id") == "e1"


p, r = attach(time.monotonic() + 30 * scale)
assert r["subtype"] == "success", r
record(attached=r["response"])
serve(p, acked)

# A second source of the name is refused while the first is attached.
q = connect()
r = q.request("again", subtype="fyai_source_attach", name=NAME)
record(duplicate=r)
assert r["subtype"] == "error", r
q.s.close()

# The name of a server that the configuration gives to fyai is not for a source.
q, r = attach(time.monotonic() + 20 * scale, "fixed")
record(configured=r)
assert r["subtype"] == "error", r
q.s.close()

# The first goes; the name is free again.
p.s.close()
deadline = time.monotonic() + 20 * scale
while True:
    q, r = attach(deadline)
    if r["subtype"] == "success" or time.monotonic() > deadline:
        break
    q.s.close()
    time.sleep(0.1)
record(reattached=r)
assert r["subtype"] == "success", r
q.s.close()
record(done=True)
