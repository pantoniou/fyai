#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""A mock event generator that attaches to the project server.

It dials the unix socket of `fyai serve`, says hello, attaches the source
`slack`, and then speaks the MCP messages of the Events extension in
fyai_source_mcp frames (doc/event-attach-sdd.md): it answers server/discover,
tools/list, events/list and ping, and sends events once fyai started the
events/stream of the type. It writes what it saw, one JSON object a line, to the log, so that the
test can check it.

usage: mock_attach_source.py SOCKET LOG SCALE [MODE]

MODE is basic (the default: attach, events, rejections, the name held),
resume (detach and attach again within the grace), grace (attach again after
a grace that is over), mute (send no heartbeats), kill1 (two events,
the second waits behind the first, and the end of the generator) or kill2
(attach to a server that started again and send what was not acknowledged).
"""
import json
import socket
import sys
import time

path, logpath, scale = sys.argv[1], sys.argv[2], float(sys.argv[3])
mode = sys.argv[4] if len(sys.argv) > 4 else "basic"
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


def attach(deadline, name=NAME, held=False):
    """Attach the source; the owner may not run yet, and with `held` the
    name may still be held by the generator that just went."""
    while True:
        p = connect()
        r = p.request("attach", subtype="fyai_source_attach", name=name,
                      version="1")
        if r["subtype"] == "success":
            return p, r
        wait = "no session" in r["error"] or \
            (held and "runs already" in r["error"])
        if not wait or time.monotonic() > deadline:
            return p, r
        p.s.close()
        time.sleep(0.1)


META = "io.modelcontextprotocol/"
KIND = {
    "name": "message",
    "delivery": ["push"],
    "inputSchema": {"type": "object", "properties": {}},
    "payloadSchema": {"type": "object", "required": ["room", "text"],
                      "properties": {"room": {"type": "string"},
                                     "text": {"type": "string"}}},
    "_meta": {"io.github.pantoniou.fyai/kind": {"conversation": ["/room"]}},
}
stream = {"id": None}


def event(p, kind, ident, cursor, data):
    p.mcp({"jsonrpc": "2.0", "method": "notifications/events/event",
           "params": {"eventId": ident, "name": kind, "data": data,
                      "timestamp": "2026-01-01T00:00:00Z", "cursor": cursor,
                      "_meta": {META + "subscriptionId": stream["id"]}}})


def serve(p, until, listed=None, mute=False, stop=None):
    """Answer the owner; `listed` sends the events once the stream started;
    return when `until` says, or when `stop` does (it is asked at least
    once a second). `mute` sends no heartbeats."""
    sent = False
    while True:
        try:
            f = p.frame(1 if stop else 20)
        except socket.timeout:
            if stop and stop():
                return
            continue
        if stop and stop():
            return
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
        if method == "server/discover":
            exp = m["params"]["_meta"][META + "clientCapabilities"].get(
                "extensions", {})
            record(offered=META + "events" in exp,
                   delivery="io.github.pantoniou.fyai/delivery" in exp)
            result = {"supportedVersions": ["2026-07-28"],
                      "capabilities": {"tools": {}, "extensions": {
                          META + "events": {"listChanged": False},
                          "io.github.pantoniou.fyai/delivery": {}}},
                      "_meta": {META + "serverInfo": {"name": "mock-attach",
                                                      "version": "1"}}}
        elif method == "tools/list":
            result = {"tools": []}
        elif method == "events/list":
            result = {"events": [KIND]}
        elif method == "events/stream":
            stream["id"] = m["id"]
            record(stream=m["params"])
            p.mcp({"jsonrpc": "2.0", "method": "notifications/events/active",
                   "params": {"cursor": m["params"].get("cursor") or "0",
                              "truncated": False, "heartbeatMs": m["params"]
                              .get("heartbeatMs", 30000), "_meta": {
                                  META + "subscriptionId": m["id"]}}})
            if not sent:
                sent = True
                p.mcp({"jsonrpc": "2.0", "id": "roots-1",
                       "method": "roots/list"})
                if listed:
                    listed(p)
            continue
        else:
            result = {}
        result["resultType"] = "complete"
        p.mcp({"jsonrpc": "2.0", "id": m["id"], "result": result})


def first_events(p):
    event(p, "message", "e1", "c1", {"room": "r1", "text": "hello one"})
    event(p, "message", "e2", "c2", {"room": "r1", "text": 42})
    event(p, "bogus", "e3", "c3", {})
    event(p, "message", "e4", "c4", {"room": "bad name", "text": "x"})


def acked_id(ident):
    def check(m):
        return m["method"] == "notifications/io.github.pantoniou.fyai/" \
            "outcome" and m["params"].get("eventId") == ident and \
            m["params"].get("outcome") in ("published", "dropped")
    return check


def basic():
    p, r = attach(time.monotonic() + 30 * scale)
    assert r["subtype"] == "success", r
    record(attached=r["response"])
    serve(p, acked_id("e1"), first_events)

    # A second source of the name is refused while the first is attached.
    q = connect()
    r = q.request("again", subtype="fyai_source_attach", name=NAME)
    record(duplicate=r)
    assert r["subtype"] == "error", r
    q.s.close()

    # The name of a server that the configuration gives to fyai is not for a
    # source.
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


def resume():
    """The generator goes with an event that fyai has not published, and
    attaches again within the grace: fyai tells where it got to, the late
    acknowledgement counts, and a resend of what fyai has is dropped."""
    p, r = attach(time.monotonic() + 30 * scale)
    assert r["subtype"] == "success", r
    record(attached=r["response"])
    assert "cursor" not in r["response"], r
    serve(p, acked_id("e1"), lambda q: event(
        q, "message", "e1", "c1", {"room": "r1", "text": "hello one"}))
    # An event, and the end of the generator before fyai acknowledged it.
    event(p, "message", "e5", "c5", {"room": "r1", "text": "hello five"})
    p.s.close()
    # The late ack of e5 is for the name, wherever the generator is: it
    # tells fyai's cursor, in the answer of the attach or in an ack. Attach
    # until the cursor is c5 (the turn of e5 may still be running).
    deadline = time.monotonic() + 30 * scale
    cursor = None
    while time.monotonic() < deadline:
        q, r = attach(deadline, held=True)
        assert r["subtype"] == "success", r
        cursor = r["response"].get("cursor")
        record(reattach=r["response"])
        if cursor == "c5":
            break
        q.s.close()
        time.sleep(0.2)
    assert cursor == "c5", cursor
    # The ids that fyai saw go with the name: the resends are dropped and
    # the new event is taken.
    def resent(r):
        event(r, "message", "e1", "c1", {"room": "r1", "text": "hello one"})
        event(r, "message", "e5", "c5", {"room": "r1", "text": "hello five"})
        event(r, "message", "e6", "c6", {"room": "r1", "text": "hello six"})
    serve(q, acked_id("e6"), resent)
    q.s.close()
    record(done=True)


def grace():
    """The grace is over: the ids are gone, the cursor stays."""
    name = "short"
    p, r = attach(time.monotonic() + 30 * scale, name)
    assert r["subtype"] == "success", r
    serve(p, acked_id("s1"), lambda q: event(
        q, "message", "s1", "k1", {"room": "s1", "text": "hello short"}))
    p.s.close()
    time.sleep(4 * scale)
    q, r = attach(time.monotonic() + 20 * scale, name, held=True)
    assert r["subtype"] == "success", r
    record(after_grace=r["response"])
    assert r["response"].get("cursor") == "k1", r
    # The ring is gone: a resend of s1 is a new event.
    serve(q, acked_id("s1"), lambda x: event(
        x, "message", "s1", "k1", {"room": "s1", "text": "hello short"}))
    q.s.close()
    record(done=True)


def mute():
    """A generator that sends no heartbeats is given up: its
    connection closes."""
    name = "mute"
    p, r = attach(time.monotonic() + 30 * scale, name)
    assert r["subtype"] == "success", r
    started = time.monotonic()
    serve(p, lambda m: False, None, mute=True)     # until it closes
    record(gave_up=round(time.monotonic() - started, 1))
    assert time.monotonic() - started < 25 * scale
    # The name is free for the generator that comes back.
    q, r = attach(time.monotonic() + 20 * scale, name)
    assert r["subtype"] == "success", r
    q.s.close()
    record(done=True)


def kill1():
    """Two events: the model of the owner waits in the turn of the first, so
    the second is accepted and waits behind it. The generator ends with both
    sent and neither acknowledged."""
    p, r = attach(time.monotonic() + 30 * scale, "local")
    assert r["subtype"] == "success", r
    sent = []

    def both(q):
        event(q, "message", "e1", "c1", {"room": "r1", "text": "hello one"})
        event(q, "message", "e2", "c2", {"room": "r1", "text": "hello two"})
        sent.append(time.monotonic())

    serve(p, lambda m: False, both,
          stop=lambda: sent and time.monotonic() - sent[0] > 1.0)
    record(sent=True)
    p.s.close()


def kill2():
    """The server started again: what fyai says it has is the cursor of the
    event whose turn was stored, not of the one that waited behind it."""
    p, r = attach(time.monotonic() + 30 * scale, "local")
    assert r["subtype"] == "success", r
    record(attached=r["response"])
    serve(p, acked_id("e2"), lambda q: event(
        q, "message", "e2", "c2", {"room": "r1", "text": "hello two"}))
    p.s.close()
    record(done=True)


{"basic": basic, "resume": resume, "grace": grace, "mute": mute,
 "kill1": kill1, "kill2": kill2}[mode]()
