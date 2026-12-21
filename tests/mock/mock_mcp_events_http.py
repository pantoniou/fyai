#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""A modern MCP server over HTTP with the Events extension, for tests.

It answers server/discover, tools/list and events/list with JSON, and an
events/stream POST with a stream of server-sent events that lasts until the
server closes it: the notification `active`, then the events of the type. A
call of the tool `echo` puts on the stream of `message` a good event and one
that fails its schema, and closes that stream; fyai subscribes again, and on
that second stream the server sends a note, as it does on the stream of
`note` for the call. Each request it reads is logged, with the headers of the
modern era, to MCP_EVENTS_LOG. It writes its port to MCP_HTTP_PORT, a FIFO.

A call is answered when the trace of fyai (MCP_CLIENT_TRACE) shows that it
took both notes.

With MCP_HTTP_NO_STREAM, events/stream is refused with 405.
"""

import json
import os
import socketserver
import queue
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

log_path = os.environ["MCP_EVENTS_LOG"]
log_lock = threading.Lock()
META = "io.modelcontextprotocol/"
queues = {"message": queue.Queue(), "note": queue.Queue()}
opened = {"message": 0, "note": 0}
CLOSE = object()

MESSAGE = {
    "name": "message", "delivery": ["push"],
    "inputSchema": {"type": "object", "properties": {}},
    "payloadSchema": {
        "type": "object",
        "required": ["user", "channel", "ts", "text"],
        "properties": {
            "user": {"type": "string"},
            "channel": {"type": "string"},
            "ts": {"type": "string"},
            "text": {"type": "string"},
        },
    },
    "_meta": {"io.github.pantoniou.fyai/kind": {"principal": "/user"}},
}
NOTE = {"name": "note", "delivery": ["push"],
        "inputSchema": {"type": "object", "properties": {}},
        "payloadSchema": {"type": "string"}}


def record(value):
    with log_lock, open(log_path, "a", encoding="utf-8") as out:
        out.write(json.dumps(value, separators=(",", ":")) + "\n")


def event(name, ident, cursor, data, sub):
    return {"jsonrpc": "2.0", "method": "notifications/events/event",
            "params": {"eventId": ident, "name": name, "data": data,
                       "timestamp": "2026-01-01T00:00:00Z", "cursor": cursor,
                       "_meta": {META + "subscriptionId": sub}}}


def wait_taken(idents):
    """The events of @idents that the trace of fyai does not show as taken."""
    end = time.monotonic() + 20 * int(os.environ.get("FYAI_TIMEOUT_SCALE", "1"))
    while True:
        try:
            with open(os.environ["MCP_CLIENT_TRACE"], errors="replace") as f:
                trace = f.read()
        except FileNotFoundError:
            trace = ""
        missing = [i for i in idents if "took '%s'" % i not in trace]
        if not missing or time.monotonic() > end:
            return missing
        time.sleep(0.01)


def sse(frame):
    return ("event: message\ndata: %s\n\n" % json.dumps(frame)).encode()


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt, *args):
        pass

    def reply(self, status, body=b"", ctype="application/json"):
        self.send_response(status)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_POST(self):
        frame = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        record({"frame": frame,
                "session": self.headers.get("Mcp-Session-Id"),
                "version": self.headers.get("MCP-Protocol-Version"),
                "mcp_method": self.headers.get("Mcp-Method"),
                "mcp_name": self.headers.get("Mcp-Name")})
        method = frame.get("method")
        if method is None or "id" not in frame:
            self.reply(202)
            return
        if method == "events/stream":
            self.stream(frame)
            return
        if method == "server/discover":
            result = {"supportedVersions": ["2026-07-28"],
                      "capabilities": {"tools": {}, "extensions": {
                          META + "events": {"listChanged": False}}},
                      "_meta": {META + "serverInfo": {
                          "name": "mock-events-http", "version": "1"}}}
        elif method == "tools/list":
            result = {"tools": [{
                "name": "echo", "description": "Echo, and send events",
                "inputSchema": {"type": "object",
                                "properties": {"text": {"type": "string"}}},
            }]}
        elif method == "events/list":
            result = {"events": [MESSAGE, NOTE]}
        elif method == "tools/call":
            self.call(frame)
            return
        else:
            result = {}
        result["resultType"] = "complete"
        self.reply(200, json.dumps({"jsonrpc": "2.0", "id": frame["id"],
                                    "result": result}).encode())

    def stream(self, frame):
        name = frame["params"]["name"]
        if os.environ.get("MCP_HTTP_NO_STREAM"):
            self.reply(405, b"")
            return
        sub = frame["id"]
        opened[name] += 1
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Cache-Control", "no-cache")
        self.send_header("Connection", "close")
        self.end_headers()
        self.close_connection = True
        self.wfile.write(sse({"jsonrpc": "2.0",
            "method": "notifications/events/active", "params": {
                "cursor": frame["params"].get("cursor") or "c0",
                "truncated": False, "heartbeatMs": 30000,
                "_meta": {META + "subscriptionId": sub}}}))
        self.wfile.flush()
        if name == "message" and opened[name] == 2:
            queues["note"].put(("note-3", "cursor-5", "on the second stream"))
        while True:
            item = queues[name].get()
            if item is CLOSE:
                self.wfile.write(sse({"jsonrpc": "2.0",
                    "method": "notifications/events/terminated",
                    "params": {"reason": "test", "_meta": {
                        META + "subscriptionId": sub}}}))
                self.wfile.write(sse({"jsonrpc": "2.0", "id": sub,
                    "result": {"resultType": "complete"}}))
                self.wfile.flush()
                return
            if name == "message":
                ident, cursor, data = item
                frame_out = event("message", ident, cursor, data, sub)
            else:
                ident, cursor, data = item
                frame_out = event("note", ident, cursor, data, sub)
            self.wfile.write(sse(frame_out))
            self.wfile.flush()

    def call(self, frame):
        queues["message"].put(("C0123/1.1", "cursor-1", {
            "user": "U0OWNER", "channel": "C0123", "ts": "1.1",
            "text": "hello over http"}))
        queues["message"].put(("C0123/1.2", "cursor-2", {
            "user": "U0OWNER", "channel": "C0123", "ts": "1.2",
            "text": 42}))
        queues["message"].put(CLOSE)
        queues["note"].put(("note-2", "cursor-4", "within the call"))
        # The answer waits until fyai has taken the note of each stream, as
        # its trace says.
        missing = wait_taken(("note-2", "note-3"))
        if missing:
            record({"timeout": missing})
        self.reply(200, json.dumps({"jsonrpc": "2.0", "id": frame["id"],
            "result": {"resultType": "complete", "content": [{
                "type": "text", "text": "echo: " +
                frame["params"]["arguments"]["text"]}]}}).encode())


class Server(ThreadingHTTPServer):
    def server_bind(self):
        # HTTPServer.server_bind resolves the host name, and a slow
        # resolver stalls the start of the test.
        socketserver.TCPServer.server_bind(self)
        self.server_name, self.server_port = self.server_address[:2]


server = Server(("127.0.0.1", 0), Handler)
server.daemon_threads = True
with open(os.environ["MCP_HTTP_PORT"], "w") as port:
    port.write("%d\n" % server.server_address[1])
server.serve_forever()
