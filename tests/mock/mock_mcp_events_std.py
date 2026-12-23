#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""A modern MCP stdio server with the Events extension, for tests.

It declares io.modelcontextprotocol/events in server/discover, lists one
event type, `note` (a string payload, pushed), and answers events/stream by
acknowledging it with notifications/events/active. A call of the tool `echo`
puts three notifications on the stream: a good event, one whose data fails
the payload schema, and the first one again (a resend). Every request is
logged to MCP_EVENTS_LOG. With MCP_EVENTS_DELIVERY set it also declares the
delivery extension.
"""

import json
import os
import sys

META = "io.modelcontextprotocol/"
log_path = os.environ["MCP_EVENTS_LOG"]
stream_id = None
MODE = os.environ.get("MCP_EVENTS_MODE", "push")
called = False
pending = []
FLOOD = [("flood-%d" % i, "e%d" % i, "c%d" % i) for i in range(1, 21)]
sent_flood = 0


def out(value):
    print(json.dumps(value), flush=True)


def reply(request, result):
    result["resultType"] = "complete"
    out({"jsonrpc": "2.0", "id": request["id"], "result": result})


streams = {}		# the id of the stream of each type, in twokinds mode


def event(event_id, data, cursor, stamp="2026-01-01T00:00:00Z", name="note"):
    out({"jsonrpc": "2.0", "method": "notifications/events/event",
         "params": {"eventId": event_id, "name": name, "data": data,
                    "timestamp": stamp, "cursor": cursor,
                    "_meta": {META + "subscriptionId":
                              streams.get(name, stream_id)}}})


def next_request():
    """Read, log and return the next request of the client."""
    while True:
        request = json.loads(sys.stdin.readline())
        with open(log_path, "a", encoding="utf-8") as f:
            f.write(json.dumps(request) + "\n")
        if "id" in request:
            return request


for line in sys.stdin:
    request = json.loads(line)
    with open(log_path, "a", encoding="utf-8") as f:
        f.write(json.dumps(request) + "\n")
    method = request["method"]
    if method.startswith("notifications/"):
        continue
    if method == "server/discover":
        reply(request, {
            "instructions": "EVENTS_INSTRUCTIONS",
            "supportedVersions": ["2026-07-28"],
            "capabilities": {"tools": {}, "extensions": dict({
                META + "events": {"listChanged": False}}, **(
                    {"io.github.pantoniou.fyai/delivery": {}}
                    if os.environ.get("MCP_EVENTS_DELIVERY") else {}))},
            "_meta": {META + "serverInfo": {"name": "mock-events-std",
                                            "version": "1"}},
        })
    elif method == "tools/list":
        reply(request, {"tools": [{"name": "echo", "description": "Echo",
                                   "inputSchema": {"type": "object"}}]})
    elif method == "events/list" and MODE in ("twokinds", "relist"):
        reply(request, {"events": [{
            "name": name, "description": name, "delivery": ["push"],
            "inputSchema": {"type": "object", "properties": {}},
            "payloadSchema": {"type": "string"}} for name in ("note", "other")]})
    elif method == "events/list":
        reply(request, {"events": [{
            "name": "note", "description": "A note",
            "delivery": ["poll"] if MODE == "poll" else ["push"],
            "inputSchema": {"type": "object", "properties": {}},
            "payloadSchema": {"type": "string"},
            **({"_meta": {"io.github.pantoniou.fyai/kind": {
                "overflow": "latest"}}}
               if os.environ.get("MCP_EVENTS_HINT") else {})}]})
    elif method == "events/stream":
        stream_id = request["id"]
        streams[request["params"]["name"]] = stream_id
        if MODE == "flood":
            # Resend what follows the cursor of the client.
            cur = request["params"].get("cursor")
            start = int(cur[1:]) if cur and cur.startswith("c") else 0
            out({"jsonrpc": "2.0", "method": "notifications/events/active",
                 "params": {"cursor": cur or "c0", "truncated": False,
                            "heartbeatMs": 30000,
                            "_meta": {META + "subscriptionId": stream_id}}})
            if sent_flood:
                for ident, data, c in FLOOD[start:sent_flood]:
                    event(ident, data, c)
            continue
        out({"jsonrpc": "2.0", "method": "notifications/events/active",
             "params": {"cursor": request["params"].get("cursor") or "c0",
                        "truncated": False, "heartbeatMs": 30000,
                        "_meta": {META + "subscriptionId": stream_id}}})
    elif method == "events/poll":
        reply(request, {"events": [], "cursor": "p0", "truncated": False,
                        "hasMore": False, "nextPollMs": 1000})
    elif method == "tools/call":
        if MODE == "relist":
            # The kinds change, and change again before the first relist is
            # answered: note goes, third comes, and then fourth.
            changed = {"jsonrpc": "2.0",
                       "method": "notifications/events/list_changed",
                       "params": {}}

            def kinds(*names):
                return {"events": [{
                    "name": n, "description": n, "delivery": ["push"],
                    "inputSchema": {"type": "object", "properties": {}},
                    "payloadSchema": {"type": "string"}} for n in names]}

            def subscribed(name):
                sub = next_request()
                assert sub["method"] == "events/stream", sub
                assert sub["params"]["name"] == name, sub
                streams[name] = sub["id"]

            out(changed)
            first = next_request()
            out(changed)
            reply(first, kinds("other", "third"))
            subscribed("third")
            second = next_request()
            reply(second, kinds("other", "third", "fourth"))
            subscribed("fourth")
            event("third-1", "t", "t1", name="third")
            event("fourth-1", "f", "f1", name="fourth")
        elif MODE == "poll":
            # The events wait for the next poll; answer it before the call.
            again = next_request()
            reply(again, {"events": [
                {"eventId": "note-1", "name": "note", "data": "first",
                 "timestamp": "2026-01-01T00:00:00Z", "cursor": "p1"},
                {"eventId": "note-2", "name": "note", "data": 5,
                 "timestamp": "2026-01-01T00:00:00Z", "cursor": "p2"},
                {"eventId": "note-1", "name": "note", "data": "first",
                 "timestamp": "2026-01-01T00:00:00Z", "cursor": "p1"}],
                "cursor": "p2", "truncated": False, "hasMore": False,
                "nextPollMs": 1000})
        elif MODE == "flood":
            sent_flood = len(FLOOD)
            for ident, data, c in FLOOD:
                event(ident, data, c)
            if os.environ.get("MCP_EVENTS_BAD"):
                # Fails the payload schema: it must replace nothing.
                event("flood-bad", 5, "c21")
        elif MODE == "twokinds":
            event("note-1", "n", "n1")
            event("other-1", "o", "o1", name="other")
        elif MODE == "order":
            # Sent out of order: the later event first.
            event("note-1", "late", "c1", "2026-01-01T00:00:02Z")
            event("note-2", "early", "c2", "2026-01-01T01:00:01+01:00")
        elif MODE == "order-date":
            # No such day: it has no time, and the order of arrival stays.
            event("note-1", "late", "c1", "2026-02-31T00:00:00Z")
            event("note-2", "early", "c2", "2026-03-01T00:00:00Z")
        elif MODE == "terminate":
            event("note-1", "first", "c1")
            event("note-2", 5, "c2")
            event("note-1", "first", "c1")
            out({"jsonrpc": "2.0",
                 "method": "notifications/events/terminated",
                 "params": {"reason": "test",
                            "_meta": {META + "subscriptionId": stream_id}}})
            # The client subscribes again; answer that before the call.
            again = next_request()
            stream_id = again["id"]
            out({"jsonrpc": "2.0", "method": "notifications/events/active",
                 "params": {"cursor": "c0", "truncated": False,
                            "heartbeatMs": 30000,
                            "_meta": {META + "subscriptionId": stream_id}}})
        else:
            event("note-1", "first", "c1")
            event("note-2", 5, "c2")
            event("note-1", "first", "c1")
        reply(request, {"content": [{"type": "text", "text": "echoed"}]})
    else:
        reply(request, {})
