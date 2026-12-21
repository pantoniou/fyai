#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""A modern MCP stdio server with the Events extension, for tests.

It declares io.modelcontextprotocol/events in server/discover, lists one
event type, `note` (a string payload, pushed), and answers events/stream by
acknowledging it with notifications/events/active. A call of the tool `echo`
puts three notifications on the stream: a good event, one whose data fails
the payload schema, and the first one again (a resend). Every request is
logged to MCP_EVENTS_LOG.
"""

import json
import os
import sys

META = "io.modelcontextprotocol/"
log_path = os.environ["MCP_EVENTS_LOG"]
stream_id = None


def out(value):
    print(json.dumps(value), flush=True)


def reply(request, result):
    result["resultType"] = "complete"
    out({"jsonrpc": "2.0", "id": request["id"], "result": result})


def event(event_id, data, cursor):
    out({"jsonrpc": "2.0", "method": "notifications/events/event",
         "params": {"eventId": event_id, "name": "note", "data": data,
                    "timestamp": "2026-01-01T00:00:00Z", "cursor": cursor,
                    "_meta": {META + "subscriptionId": stream_id}}})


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
            "capabilities": {"tools": {}, "extensions": {
                META + "events": {"listChanged": False}}},
            "_meta": {META + "serverInfo": {"name": "mock-events-std",
                                            "version": "1"}},
        })
    elif method == "tools/list":
        reply(request, {"tools": [{"name": "echo", "description": "Echo",
                                   "inputSchema": {"type": "object"}}]})
    elif method == "events/list":
        reply(request, {"events": [{
            "name": "note", "description": "A note",
            "delivery": ["push"],
            "inputSchema": {"type": "object", "properties": {}},
            "payloadSchema": {"type": "string"}}]})
    elif method == "events/stream":
        stream_id = request["id"]
        out({"jsonrpc": "2.0", "method": "notifications/events/active",
             "params": {"cursor": request["params"].get("cursor") or "c0",
                        "truncated": False, "heartbeatMs": 30000,
                        "_meta": {META + "subscriptionId": stream_id}}})
    elif method == "tools/call":
        reply(request, {"content": [{"type": "text", "text": "echoed"}]})
        event("note-1", "first", "c1")
        event("note-2", 5, "c2")
        event("note-1", "first", "c1")
    else:
        reply(request, {})
