# SPDX-License-Identifier: MIT
"""Client library for fyai event sources (doc/event-attach-sdd.md).

Implements the MCP `fyai/events` protocol extension so an event generator can
list event kinds, emit events with credit-based flow control, handle tool
callbacks bound to events, and run in either attach or stdio mode:

    src = Source("slack", [KIND], tools=[...])

    @src.tool("reply", "Post a reply", {"type": "object", ...})
    def reply(args):
        ...
        return "replied"

    src.send("message", "C0123/1.1", {"user": "U1", "text": "hi"})

    src.run_attach(project="/path/to/project")   # attach to `fyai serve`
    src.run_stdio()                               # or: fyai starts the process

`run_attach` connects to the project server Unix socket (`fyai -b BRANCH
serve`) or a standalone listener (`fyai --listen-sources PATH`, via
`socket_path` or `FYAI_SOCKET`), completes the `fyai_hello` and
`fyai_source_attach` handshake, and exchanges MCP messages in
`fyai_source_mcp` frames. The source name must appear in the session's
`sources` config unless `sources_attach` is `any`. On disconnect, `run_attach`
reconnects with exponential backoff (500 ms doubling to 30 s) and replays
unacknowledged queued events past the server's resumed cursor. No state is
persisted on disk; generators that require crash recovery should persist
events until `on_ack`, `on_rejected`, or `on_resume` retires them.

`run_stdio` serves the same MCP protocol over stdin/stdout for fyai-spawned
sources and logs to stderr.

Uses only the Python standard library and threads. `send`, `close`, and tool
handlers are thread-safe. Lifecycle callbacks run on the reader thread and
should not block; tool handlers execute on dedicated daemon threads.
"""
import json
import os
import socket
import sys
import threading
import time
from collections import OrderedDict

__all__ = ["Source", "AttachRefused", "QueueFull", "find_socket"]

PROTOCOL = 1                    # fyai_hello protocol version
EVENTS_VERSION = 1              # fyai/events extension version
BACKOFF_FIRST = 0.5             # initial reconnect delay in seconds
BACKOFF_MAX = 30.0
QUEUE_MAX = 10000

# Error substrings indicating a transient attach refusal (no active source
# session yet, or a stale connection still holds the name).
_TRANSIENT = ("no session", "runs already")


class AttachRefused(Exception):
    """Permanent attach refusal from the server (for example, name conflict
    with a configured server or disallowed source name)."""


class QueueFull(RuntimeError):
    """Raised by `Source.send` when the unacknowledged event queue is full."""


class Ack(dict):
    """Payload of `notifications/fyai/ack`.

    Exposes `id`, `cursor`, `credits`, `branch`, and optional flags
    `dropped`, `answered`, and `published` via dict lookup or attribute
    access (returning None when absent).
    """

    def __getattr__(self, name):
        try:
            return self[name]
        except KeyError:
            return None


def find_socket(project=None):
    """Locate the project server Unix socket.

    Returns `FYAI_SOCKET` when `project` is None and the variable is set;
    otherwise searches `project` (or walks upward from cwd) for
    `.fyai/unix/remote.sock`. Raises FileNotFoundError if none exists.
    """
    env = os.environ.get("FYAI_SOCKET")
    if project is None and env:
        return env
    here = os.path.abspath(project or os.getcwd())
    while True:
        path = os.path.join(here, ".fyai", "unix", "remote.sock")
        if os.path.exists(path):
            return path
        parent = os.path.dirname(here)
        if parent == here or project is not None:
            break
        here = parent
    raise FileNotFoundError("no project server socket under %s" %
                            (project or os.getcwd()))


def _log(*args):
    print("fyai_source:", *args, file=sys.stderr, flush=True)


class _Down(Exception):
    """Internal signal that the connection to fyai closed or failed."""


class Source:
    """MCP `fyai/events` source client.

    Args:
        name: Source identifier used by routes, principals, and logs.
        kinds: List of event-kind dicts returned by `fyai/events/list`.
        tools: Initial MCP tool schema dicts (`name`, `description`,
            `inputSchema`); additional tools can be registered with `tool()`.
        on_ack: Called with an `Ack` when fyai acknowledges an event.
        on_rejected: Called with `(id, problems)` when fyai rejects an event.
        on_resume: Called after attach with `(info, retired_ids)` where
            `retired_ids` are queued IDs covered by `info["cursor"]`.
        on_attached: Called with attach response `info` once connected.
        healthy: Zero-arg predicate; returning False fails MCP `ping`
            requests so fyai detects upstream health failures.
    """

    def __init__(self, name, kinds, tools=(), *, on_ack=None,
                 on_rejected=None, on_resume=None, on_attached=None,
                 healthy=None, queue_max=QUEUE_MAX, backoff=BACKOFF_FIRST,
                 backoff_max=BACKOFF_MAX, log=_log, version="1"):
        self.name = name
        self.kinds = list(kinds)
        self.tools = list(tools)
        self.handlers = {}
        self.on_ack, self.on_rejected = on_ack, on_rejected
        self.on_resume, self.on_attached = on_resume, on_attached
        self.healthy = healthy or (lambda: True)
        self.queue_max = queue_max
        self.backoff, self.backoff_max = backoff, backoff_max
        self.log = log
        self.version = version
        self.cursor = None          # last cursor confirmed by fyai
        self.info = None            # response dict from the last attach
        self._lock = threading.RLock()
        self._wlock = threading.Lock()
        self._pending = OrderedDict()   # id -> event params, in send order
        self._sent = set()              # ids sent on this connection
        self._credits = 0
        self._listed = False
        self._seq = 0
        self._out = None                # active frame writer, or None
        self._stop = threading.Event()
        self._attached = threading.Event()
        # Active tool-call count; close() waits for in-flight handlers.
        self._calls = 0
        self._calls_done = threading.Condition()
        self._tls = threading.local()
        self._error = None
        self._thread = None
        self._sock = None

    # ---- public generator API ----

    def tool(self, name, description="", schema=None):
        """Decorator registering an MCP tool handler named `name`.

        The handler executes on a dedicated thread with the argument dict and
        returns a string or full MCP result dict; raised exceptions become
        MCP error results.

        Once attached, fyai exposes the tool as `mcp__<source>__<tool>`.
        Event kinds can bind tool arguments from event fields via `actions`
        (e.g. `{"reply": {"bind": {"channel": "/channel"}}}`).
        """
        def register(fn):
            self.tools.append({"name": name, "description": description,
                               "inputSchema": schema or
                               {"type": "object", "properties": {}}})
            self.handlers[name] = fn
            return fn
        return register

    def send(self, kind, id, data, cursor=None, **extra):
        """Queue an event and transmit it once kinds are listed and credits
        are available.

        `cursor` defaults to a monotonic counter string; `extra` keys (such
        as `time`) are merged into the event params. Returns the assigned
        cursor. Raises QueueFull if the pending queue reaches `queue_max`.
        """
        with self._lock:
            if id in self._pending:
                return self._pending[id]["cursor"]
            if len(self._pending) >= self.queue_max:
                raise QueueFull("%d events wait for fyai" % self.queue_max)
            if cursor is None:
                self._seq += 1
                cursor = str(self._seq)
            event = {"kind": kind, "id": id, "cursor": cursor, "data": data}
            event.update(extra)
            self._pending[id] = event
        self._pump()
        return cursor

    @property
    def queued(self):
        """List of pending unacknowledged event IDs in send order."""
        with self._lock:
            return list(self._pending)

    # ---- MCP protocol ----

    def _send(self, message):
        message["jsonrpc"] = "2.0"
        with self._wlock:
            out = self._out
            if out is None:
                raise _Down()
            out(message)

    def _pump(self):
        """Transmit queued events while credits are available."""
        with self._lock:
            if not self._listed or self._out is None:
                return
            for event in list(self._pending.values()):
                if self._credits <= 0:
                    return
                if event["id"] in self._sent:
                    continue
                self._sent.add(event["id"])
                self._credits -= 1
                try:
                    self._send({"method": "notifications/fyai/event",
                                "params": event})
                except (_Down, OSError):
                    return

    def _reset(self):
        """Reset per-connection state so queued events resend after attach."""
        with self._lock:
            self._sent.clear()
            self._credits = 0
            self._listed = False

    def _forget(self, ident):
        with self._lock:
            self._sent.discard(ident)
            return self._pending.pop(ident, None) is not None

    def _resume(self, info):
        """Retire queued events up to the server's resumed cursor."""
        cursor = info.get("cursor")
        done = []
        with self._lock:
            self.info = info
            if cursor is not None:
                self.cursor = cursor
                for i, event in enumerate(self._pending.values()):
                    if event["cursor"] == cursor:
                        done = list(self._pending)[:i + 1]
                        break
            for ident in done:
                del self._pending[ident]
                self._sent.discard(ident)
        if self.on_resume:
            self.on_resume(info, done)

    def _answer(self, fid, result=None, error=None):
        if error is not None:
            self._send({"id": fid, "error": error})
        else:
            self._send({"id": fid, "result": result})

    def handle(self, message):
        """Dispatch one inbound JSON-RPC / MCP message from fyai."""
        method = message.get("method")
        fid = message.get("id")
        p = message.get("params") or {}
        if method is None:
            return          # ignore unsolicited responses
        if method == "notifications/fyai/ack":
            ack = Ack(p)
            self._forget(ack.id)
            with self._lock:
                self._credits += int(ack.credits or 0)
                if ack.cursor is not None:
                    self.cursor = ack.cursor
            if self.on_ack:
                self.on_ack(ack)
            self._pump()
        elif method == "notifications/fyai/rejected":
            self._forget(p.get("id"))
            why = p.get("problems") or []
            if self.on_rejected:
                self.on_rejected(p.get("id"), why)
            else:
                self.log("fyai rejected", p.get("id"), why)
        elif method.startswith("notifications/"):
            pass
        elif method == "initialize":
            offer = ((p.get("capabilities") or {}).get("experimental") or
                     {}).get("fyai/events")
            with self._lock:
                self._credits = int((offer or {}).get("credits", 0))
            caps = {"tools": {}}
            if offer:
                caps["experimental"] = {"fyai/events": {
                    "version": EVENTS_VERSION, "listChanged": False,
                    "health": True}}
            self._answer(fid, {
                "protocolVersion": p.get("protocolVersion", "2025-06-18"),
                "capabilities": caps,
                "serverInfo": {"name": self.name, "version": self.version}})
        elif method == "ping":
            if self.healthy():
                self._answer(fid, {})
            else:
                self._answer(fid, error={"code": -32000,
                                         "message": "the source is down"})
        elif method == "tools/list":
            self._answer(fid, {"tools": self.tools})
        elif method == "fyai/events/list":
            self._answer(fid, {"kinds": self.kinds, "nextCursor": None})
            with self._lock:
                self._listed = True
            self._pump()
        elif method == "tools/call":
            with self._calls_done:
                self._calls += 1
            threading.Thread(target=self._call, daemon=True,
                             args=(fid, p.get("name"),
                                   p.get("arguments") or {})).start()
        else:
            self._answer(fid, error={"code": -32601,
                                     "message": "unknown method %s" % method})

    def _call(self, fid, name, args):
        self._tls.in_call = True
        try:
            self._run_call(fid, name, args)
        finally:
            with self._calls_done:
                self._calls -= 1
                self._calls_done.notify_all()

    def _run_call(self, fid, name, args):
        def text(s, error=False):
            return {"content": [{"type": "text", "text": str(s)}],
                    "isError": error}
        fn = self.handlers.get(name)
        if fn is None:
            result = text("unknown tool %s" % name, True)
        else:
            try:
                result = fn(args)
                if not isinstance(result, dict):
                    result = text("" if result is None else result)
            except Exception as exc:        # report handler exceptions as MCP errors
                result = text("%s: %s" % (type(exc).__name__, exc), True)
        try:
            self._answer(fid, result)
        except (_Down, OSError):
            pass

    # ---- stdio transport ----

    def run_stdio(self, stdin=None, stdout=None):
        """Serve newline-delimited MCP JSON-RPC messages over stdin/stdout
        until EOF. Used when fyai spawns the source process directly.
        """
        stdin = stdin or sys.stdin
        stdout = stdout or sys.stdout

        def out(message):
            stdout.write(json.dumps(message, ensure_ascii=False) + "\n")
            stdout.flush()
        with self._lock:
            self._out = out
        self._reset()
        try:
            for line in stdin:
                if line.strip():
                    self.handle(json.loads(line))
        finally:
            with self._lock:
                self._out = None

    # ---- Unix socket attach transport ----

    def _connect(self, path):
        """Connect to `path`, complete hello/attach, and return
        `(sock, reader, info)`.
        """
        sock = socket.socket(socket.AF_UNIX)
        try:
            sock.connect(path)
            reader = _Frames(sock)
            self._request(sock, reader, "hello", subtype="fyai_hello",
                          version="fyai_source.py", protocol=PROTOCOL,
                          features=[])
            info = self._request(sock, reader, "attach",
                                 subtype="fyai_source_attach", name=self.name,
                                 version=self.version)
        except BaseException:
            sock.close()
            raise
        return sock, reader, info

    @staticmethod
    def _request(sock, reader, rid, **fields):
        """Send a control request and return its response payload.

        Raises _Down on disconnect or transient refusal, or AttachRefused
        on permanent refusal.
        """
        sock.sendall((json.dumps({"type": "control_request",
                                  "request_id": rid, "request": fields}) +
                      "\n").encode())
        while True:
            frame = reader.next()
            if frame is None:
                raise _Down()
            if frame.get("type") != "control_response":
                continue
            r = frame.get("response") or {}
            if r.get("request_id") != rid:
                continue
            if r.get("subtype") == "success":
                return r.get("response") or {}
            why = str(r.get("error", "refused"))
            if any(t in why for t in _TRANSIENT):
                raise _Down(why)
            raise AttachRefused(why)

    def _serve(self, sock, reader, info):
        """Process MCP frames on an attached socket until close or EOF."""
        def out(message):
            sock.sendall((json.dumps({"type": "fyai_source_mcp",
                                      "name": self.name, "message": message},
                                     ensure_ascii=False) + "\n").encode())
        self._reset()
        with self._lock:
            self._out = out
            self._sock = sock
        self._resume(info)
        if self.on_attached:
            self.on_attached(info)
        self._attached.set()
        try:
            while not self._stop.is_set():
                frame = reader.next()
                if frame is None:
                    return
                kind = frame.get("type")
                if kind == "fyai_source_close":
                    return
                if kind == "fyai_source_mcp" and "message" in frame:
                    self.handle(frame["message"])
        finally:
            with self._lock:
                self._out = None
                self._sock = None
            self._attached.clear()

    def run_attach(self, socket_path=None, project=None):
        """Attach to the fyai socket and serve until `close()` is called.

        Retries disconnects and transient errors with exponential backoff
        (`backoff` doubling to `backoff_max`), resetting the delay after any
        successful session. Raises AttachRefused on permanent refusal.
        """
        wait = self.backoff
        while not self._stop.is_set():
            served = False
            try:
                path = socket_path or find_socket(project)
                sock, reader, info = self._connect(path)
                served = True
                try:
                    self._serve(sock, reader, info)
                finally:
                    sock.close()
            except AttachRefused as exc:
                self._error = exc
                self._attached.set()
                raise
            except (_Down, OSError, ValueError) as exc:
                if not self._stop.is_set():
                    self.log("not attached:", exc or "connection ended")
            if served:
                wait = self.backoff
            self._stop.wait(wait)
            if not served:
                wait = min(wait * 2, self.backoff_max)

    def start_attach(self, socket_path=None, project=None, timeout=30):
        """Run `run_attach` on a daemon thread and block up to `timeout`
        seconds for the initial attach. Returns the attach response dict;
        raises AttachRefused on permanent refusal or TimeoutError on
        timeout.
        """
        def run():
            try:
                self.run_attach(socket_path, project)
            except AttachRefused:
                pass
        self._thread = threading.Thread(target=run, daemon=True)
        self._thread.start()
        if not self._attached.wait(timeout):
            raise TimeoutError("not attached after %s s" % timeout)
        if self._error:
            raise self._error
        return self.info

    def wait_attached(self, timeout=None):
        """Block until attached (up to `timeout` seconds); return True if attached."""
        return self._attached.wait(timeout) and self._error is None

    def close(self, drain=5):
        """Stop the source and close its socket.

        Waits up to `drain` seconds for in-flight tool handlers to finish
        sending their responses before shutting down the socket.
        """
        mine = 1 if getattr(self._tls, "in_call", False) else 0
        with self._calls_done:
            self._calls_done.wait_for(lambda: self._calls <= mine, drain)
        self._stop.set()
        with self._lock:
            sock = self._sock
        if sock is not None:
            try:
                sock.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
        if self._thread and self._thread is not threading.current_thread():
            self._thread.join(5)


class _Frames:
    """Newline-delimited JSON frame reader for a stream socket."""

    def __init__(self, sock):
        self.sock = sock
        self.buf = b""

    def next(self):
        while b"\n" not in self.buf:
            chunk = self.sock.recv(65536)
            if not chunk:
                return None
            self.buf += chunk
        line, self.buf = self.buf.split(b"\n", 1)
        return json.loads(line)
