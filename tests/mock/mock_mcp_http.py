#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""An MCP server over HTTP for tests of calls: progress and cancel.

MCP_ERA is `modern` (server/discover, no session) or `legacy` (initialize,
a session header). The tool `echo` answers at once; `progress` answers with
a stream that holds a progress notification and then the result; `hang`
sends a progress notification and then waits, until the client goes away.
`resume` cuts the stream inside a second event; a GET with the id of the first
gets the result, and a GET without it gets 405.
Every request is logged to MCP_HTTP_LOG with the method and the progress
token; a client that goes away during `hang` adds {"gone": true}. The port
is written to MCP_HTTP_PORT, a FIFO.
"""

import json
import os
import socketserver
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

ERA = os.environ.get("MCP_ERA", "modern")
log_path = os.environ["MCP_HTTP_LOG"]
lock = threading.Lock()
META = "io.modelcontextprotocol/"


def record(value):
    with lock, open(log_path, "a", encoding="utf-8") as out:
        out.write(json.dumps(value, separators=(",", ":")) + "\n")


def sse(frame):
    return ("event: message\ndata: %s\n\n" % json.dumps(frame)).encode()


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt, *args):
        pass

    def reply(self, status, body=b"", headers=()):
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        for key, value in headers:
            self.send_header(key, value)
        self.end_headers()
        self.wfile.write(body)

    def do_DELETE(self):
        self.reply(200)

    def stream(self):
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Connection", "close")
        self.end_headers()
        self.close_connection = True

    def do_GET(self):
        last = self.headers.get("Last-Event-ID")
        record({"method": "GET", "last": last})
        if last != "cut-1" or not self.server.cut:
            self.reply(405)
            return
        frame, self.server.cut = self.server.cut, None
        self.stream()
        self.wfile.write(sse(frame))

    def do_POST(self):
        frame = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        params = frame.get("params", {})
        meta = params.get("_meta", {})
        record({"method": frame.get("method"), "id": frame.get("id"),
                "token": meta.get("progressToken"),
                "session": self.headers.get("Mcp-Session-Id"),
                "requestId": params.get("requestId")})
        method = frame.get("method")
        if "id" not in frame:
            self.reply(202)
            return
        headers = []
        if method == "server/discover" and ERA == "modern":
            result = {"supportedVersions": ["2026-07-28"],
                      "capabilities": {"tools": {}}}
        elif method == "server/discover":
            self.reply(200, json.dumps({"jsonrpc": "2.0", "id": frame["id"],
                "error": {"code": -32601, "message": "no"}}).encode())
            return
        elif method == "initialize":
            result = {"protocolVersion": params.get("protocolVersion"),
                      "capabilities": {"tools": {}},
                      "serverInfo": {"name": "mock-http", "version": "1"}}
            headers = [("Mcp-Session-Id", "S1")]
        elif method == "tools/list":
            result = {"tools": [{"name": n, "description": n,
                                 "inputSchema": {"type": "object"}}
                                for n in ("echo", "progress", "hang", "resume")]}
        elif method == "tools/call":
            self.call(frame)
            return
        else:
            result = {}
        if ERA == "modern":
            result["resultType"] = "complete"
        self.reply(200, json.dumps({"jsonrpc": "2.0", "id": frame["id"],
                                    "result": result}).encode(), headers)

    def call(self, frame):
        name = frame["params"]["name"]
        token = frame["params"].get("_meta", {}).get("progressToken")
        done = {"content": [{"type": "text", "text": "%s done" % name}]}
        if ERA == "modern":
            done["resultType"] = "complete"
        if name == "echo":
            self.reply(200, json.dumps({"jsonrpc": "2.0", "id": frame["id"],
                                        "result": done}).encode())
            return
        self.stream()
        if name == "resume":
            self.server.cut = {"jsonrpc": "2.0", "id": frame["id"],
                               "result": done}
            # A second event is cut: the client resumes from the first.
            self.wfile.write(b"id: cut-1\nretry: 10\ndata:\n\n"
                             b"id: torn-2\ndata: {\"jsonrpc\":")
            return
        self.wfile.write(sse({"jsonrpc": "2.0",
            "method": "notifications/progress", "params": {
                "progressToken": token, "progress": 1, "total": 2,
                "message": "half"}}))
        self.wfile.flush()
        if name == "progress":
            self.wfile.write(sse({"jsonrpc": "2.0", "id": frame["id"],
                                  "result": done}))
            self.wfile.flush()
            return
        # hang: wait for the client to go away.
        try:
            for _ in range(200):
                threading.Event().wait(0.1)
                self.wfile.write(b": keep\n\n")
                self.wfile.flush()
        except OSError:
            record({"gone": True})


class Server(ThreadingHTTPServer):
    def server_bind(self):
        # HTTPServer.server_bind resolves the host name, and a slow
        # resolver stalls the start of the test.
        socketserver.TCPServer.server_bind(self)
        self.server_name, self.server_port = self.server_address[:2]


server = Server(("127.0.0.1", 0), Handler)
with open(os.environ["MCP_HTTP_PORT"], "w", encoding="utf-8") as f:
    f.write("%d\n" % server.server_address[1])
server.cut = None
server.serve_forever()
