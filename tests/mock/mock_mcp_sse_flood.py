#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""An MCP server over HTTP that floods the answer of a call, for tests.

A call of the tool `flood` is answered by a stream of server-sent events:
MCP_FLOOD_COUNT progress notifications of about 1 KiB each, then the result
"done". A GET is refused with 405. It writes its port to MCP_HTTP_PORT, a
FIFO.
"""

import json
import os
import socketserver
import sys
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

COUNT = int(os.environ.get("MCP_FLOOD_COUNT", "150000"))
PAD = "x" * 1000


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def empty(self, code):
        self.send_response(code)
        self.send_header("Content-Length", "0")
        self.end_headers()

    def do_GET(self):
        self.empty(405)

    def do_DELETE(self):
        self.empty(200)

    def do_POST(self):
        length = int(self.headers["Content-Length"])
        body = json.loads(self.rfile.read(length))
        method, rid = body.get("method"), body.get("id")
        if rid is None:
            self.empty(202)
            return

        def answer(result):
            data = json.dumps({"jsonrpc": "2.0", "id": rid,
                               "result": result}).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        if method == "initialize":
            answer({"protocolVersion": "2025-06-18",
                    "capabilities": {"tools": {}},
                    "serverInfo": {"name": "flood", "version": "1"}})
        elif method == "tools/list":
            answer({"tools": [{"name": "flood", "description": "Flood",
                               "inputSchema": {"type": "object"}}]})
        elif method == "tools/call":
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Cache-Control", "no-cache")
            self.end_headers()
            for k in range(COUNT):
                note = {"jsonrpc": "2.0", "method": "notifications/progress",
                        "params": {"progressToken": "t", "progress": k,
                                   "message": PAD}}
                self.wfile.write(("data: %s\n\n" % json.dumps(note)).encode())
            result = {"jsonrpc": "2.0", "id": rid,
                      "result": {"content": [{"type": "text",
                                              "text": "flood over"}]}}
            self.wfile.write(("data: %s\n\n" % json.dumps(result)).encode())
            self.wfile.flush()
            self.close_connection = True
        else:
            answer({})


class Server(ThreadingHTTPServer):
    def server_bind(self):
        # HTTPServer.server_bind resolves the host name, and a slow
        # resolver stalls the start of the test.
        socketserver.TCPServer.server_bind(self)
        self.server_name, self.server_port = self.server_address[:2]


server = Server(("127.0.0.1", 0), Handler)
with open(os.environ["MCP_HTTP_PORT"], "w") as f:
    f.write("%d\n" % server.server_address[1])
server.serve_forever()
