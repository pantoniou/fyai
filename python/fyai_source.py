# SPDX-License-Identifier: MIT
"""Client library for fyai event sources (doc/event-attach-sdd.md).

Implements the MCP Events extension (`io.modelcontextprotocol/events`, revision
2026-07-28) and the fyai delivery extension
(`io.github.pantoniou.fyai/delivery`) so an event generator can list event
types, stream events with at most `window` of them in flight, learn what
became of each one, handle tool callbacks bound to events, and run in either
attach or stdio mode:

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
META = "io.modelcontextprotocol/"
EVENTS_EXT = META + "events"
DELIVERY_EXT = "io.github.pantoniou.fyai/delivery"
OUTCOME = "notifications/io.github.pantoniou.fyai/outcome"
KIND_META = "io.github.pantoniou.fyai/kind"
WINDOW = 16                     # events in flight at fyai, as fyai allows
HEARTBEAT_MS = 30000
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
    """Payload of an outcome of the delivery extension.

    Exposes `id` (the event id), `outcome`, `cursor`, `branch`, `reason`,
    and the flags `published`, `dropped`, `answered`, `duplicate`, via dict
    lookup or attribute access (returning None when absent).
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
    """MCP Events source client.

    Args:
        name: Source identifier used by routes, principals, and logs.
        kinds: List of event-kind dicts: `name`, `description`, `schema`
            (the payload schema), and the fyai members `principal`,
            `conversation`, `actions`, `render`. They are listed as the
            event types of `events/list`.
        tools: Initial MCP tool schema dicts (`name`, `description`,
            `inputSchema`); additional tools can be registered with `tool()`.
        on_ack: Called with an `Ack` when fyai reports the outcome of an
            event (published, dropped, answered, duplicate).
        on_rejected: Called with `(id, problems)` when fyai rejects an event.
        window: Events in flight at fyai, when it reports outcomes.
        on_resume: Called after attach with `(info, retired_ids)` where
            `retired_ids` are queued IDs covered by `info["cursor"]`.
        on_attached: Called with attach response `info` once connected.
        healthy: Zero-arg predicate; returning False fails MCP `ping`
            requests and stops the heartbeats, so fyai detects upstream
            health failures.
    """

    def __init__(self, name, kinds, tools=(), *, on_ack=None,
                 on_rejected=None, on_resume=None, on_attached=None,
                 healthy=None, window=WINDOW, queue_max=QUEUE_MAX, backoff=BACKOFF_FIRST,
                 backoff_max=BACKOFF_MAX, log=_log, version="1"):
        self.name = name
        self.kinds = list(kinds)
        self.tools = list(tools)
        self.handlers = {}
        self.on_ack, self.on_rejected = on_ack, on_rejected
        self.on_resume, self.on_attached = on_resume, on_attached
        self.healthy = healthy or (lambda: True)
        self.queue_max = queue_max
        self.window = window
        self.backoff, self.backoff_max = backoff, backoff_max
        self.log = log
        self.version = version
        self.cursor = None          # last cursor confirmed by fyai
        self.info = None            # response dict from the last attach
        self._lock = threading.RLock()
        self._wlock = threading.Lock()
        self._pending = OrderedDict()   # id -> event params, in send order
        self._sent = set()              # ids sent on this connection
        self._credits = None            # None: fyai reports no outcomes
        self._streams = {}              # type name -> subscription id
        self._beats = {}                # type name -> heartbeat seconds
        self._conn_done = threading.Event()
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
        """Queue an event and transmit it once its type is streamed and the
        window has room.

        `cursor` defaults to a monotonic counter string; `extra` keys: a
        `timestamp` (RFC 3339; default: now) and any others go in the `_meta`
        of the event. Events that depend on each other belong in one kind,
        with a field that tells them apart, so that they keep their order.
        Returns the assigned cursor. Raises QueueFull if the pending queue
        reaches `queue_max`.
        """
        with self._lock:
            if id in self._pending:
                return self._pending[id]["cursor"]
            if len(self._pending) >= self.queue_max:
                raise QueueFull("%d events wait for fyai" % self.queue_max)
            if cursor is None:
                self._seq += 1
                cursor = str(self._seq)
            event = {"kind": kind, "id": id, "cursor": cursor, "data": data,
                     "extra": extra}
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

    def _wire_event(self, event, sub):
        """The notification of an event on the stream @sub."""
        extra = dict(event["extra"])
        stamp = extra.pop("timestamp", None) or time.strftime(
            "%Y-%m-%dT%H:%M:%SZ", time.gmtime())
        meta = {META + "subscriptionId": sub}
        meta.update(extra)
        return {"method": "notifications/events/event", "params": {
            "eventId": event["id"], "name": event["kind"], "data":
            event["data"], "timestamp": stamp, "cursor": event["cursor"],
            "_meta": meta}}

    def _pump(self):
        """Transmit queued events whose type is streamed, while the window
        has room."""
        with self._lock:
            if self._out is None:
                return
            for event in list(self._pending.values()):
                if self._credits is not None and self._credits <= 0:
                    return
                sub = self._streams.get(event["kind"])
                if sub is None and self._streams and not any(
                        k["name"] == event["kind"] for k in self.kinds):
                    # Not a type of ours: fyai refuses it, and says why.
                    sub = next(iter(self._streams.values()))
                if sub is None or event["id"] in self._sent:
                    continue
                self._sent.add(event["id"])
                if self._credits is not None:
                    self._credits -= 1
                try:
                    self._send(self._wire_event(event, sub))
                except (_Down, OSError):
                    return

    def _reset(self):
        """Reset per-connection state so queued events resend after attach."""
        with self._lock:
            self._sent.clear()
            self._credits = None
            self._streams.clear()
            self._beats.clear()
            self._conn_done.set()
            self._conn_done = threading.Event()

    def _forget(self, ident):
        with self._lock:
            self._sent.discard(ident)
            return self._pending.pop(ident, None) is not None

    def _retire(self, cursor):
        """Retire queued events up to @cursor; return their ids."""
        done = []
        with self._lock:
            for i, event in enumerate(self._pending.values()):
                if event["cursor"] == cursor:
                    done = list(self._pending)[:i + 1]
                    break
            for ident in done:
                del self._pending[ident]
                self._sent.discard(ident)
        return done

    def _resume(self, info):
        """Retire queued events up to the server's resumed cursor."""
        cursor = info.get("cursor")
        done = []
        with self._lock:
            self.info = info
            if cursor is not None:
                self.cursor = cursor
        if cursor is not None:
            done = self._retire(cursor)
        if self.on_resume:
            self.on_resume(info, done)

    def _types(self):
        """The event types that `events/list` gives: one for each kind."""
        types = []
        for kind in self.kinds:
            extra = {k: v for k, v in kind.items()
                     if k not in ("name", "description", "schema")}
            t = {"name": kind["name"], "delivery": ["push"],
                 "inputSchema": {"type": "object", "properties": {}},
                 "payloadSchema": kind.get("schema", True)}
            if kind.get("description"):
                t["description"] = kind["description"]
            if extra:
                t["_meta"] = {KIND_META: extra}
            types.append(t)
        return types

    def _stream(self, fid, p):
        """events/stream: the answer comes when the stream ends, so none is
        sent here."""
        name = p.get("name")
        if not any(k["name"] == name for k in self.kinds):
            self._answer(fid, error={"code": -32602,
                                     "message": "unknown event type %s" %
                                     name})
            return
        caps = ((p.get("_meta") or {}).get(META + "clientCapabilities") or {})
        offered = DELIVERY_EXT in (caps.get("extensions") or {})
        beat = int(p.get("heartbeatMs") or HEARTBEAT_MS)
        cursor = p.get("cursor")
        if cursor is not None:
            with self._lock:
                self.cursor = cursor
            done = self._retire(cursor)
            if done and self.on_resume:
                self.on_resume({"cursor": cursor}, done)
        with self._lock:
            self._streams[name] = fid
            self._beats[name] = beat / 1000.0
            if offered and self._credits is None:
                self._credits = self.window - len(self._sent)
            first = len(self._streams) == 1
        self._send({"method": "notifications/events/active", "params": {
            "cursor": cursor or self.cursor or "0", "truncated": False,
            "heartbeatMs": beat, "_meta": {META + "subscriptionId": fid}}})
        if first:
            threading.Thread(target=self._beat, daemon=True,
                             args=(self._conn_done,)).start()
        self._pump()

    def _beat(self, done):
        """Send a heartbeat on each stream until the connection ends."""
        while True:
            with self._lock:
                waits = list(self._beats.values())
            if done.wait(min(waits) if waits else HEARTBEAT_MS / 1000.0):
                return
            if not self.healthy():
                continue
            with self._lock:
                streams = dict(self._streams)
            for sub in streams.values():
                try:
                    self._send({"method": "notifications/events/heartbeat",
                                "params": {"cursor": self.cursor or "0",
                                           "_meta": {META +
                                                     "subscriptionId": sub}}})
                except (_Down, OSError):
                    return

    def _outcome(self, p):
        """A report of fyai on one event."""
        what = p.get("outcome")
        ack = Ack(id=p.get("eventId"), outcome=what)
        for k in ("cursor", "branch", "reason"):
            if p.get(k) is not None:
                ack[k] = p[k]
        ack[what] = True
        if what == "answered":
            if self.on_ack:
                self.on_ack(ack)
            return
        self._forget(ack.id)
        with self._lock:
            if self._credits is not None:
                self._credits = min(self._credits + 1, self.window)
            if ack.cursor is not None:
                self.cursor = ack.cursor
        if what == "rejected":
            why = p.get("problems") or []
            if self.on_rejected:
                self.on_rejected(ack.id, why)
            else:
                self.log("fyai rejected", ack.id, why)
        elif self.on_ack:
            self.on_ack(ack)
        self._pump()

    def _answer(self, fid, result=None, error=None):
        if error is not None:
            self._send({"id": fid, "error": error})
        else:
            if isinstance(result, dict):
                result = dict(result, resultType="complete")
            self._send({"id": fid, "result": result})

    def handle(self, message):
        """Dispatch one inbound JSON-RPC / MCP message from fyai."""
        method = message.get("method")
        fid = message.get("id")
        p = message.get("params") or {}
        if method is None:
            return          # ignore unsolicited responses
        if method == OUTCOME:
            self._outcome(p)
        elif method == "notifications/cancelled":
            with self._lock:
                for name, sub in list(self._streams.items()):
                    if sub == p.get("requestId"):
                        del self._streams[name]
                        del self._beats[name]
        elif method.startswith("notifications/"):
            pass
        elif method == "server/discover":
            self._answer(fid, {
                "supportedVersions": ["2026-07-28"],
                "capabilities": {"tools": {}, "extensions": {
                    EVENTS_EXT: {"listChanged": False},
                    DELIVERY_EXT: {}}},
                "_meta": {META + "serverInfo": {"name": self.name,
                                                "version": self.version}}})
        elif method == "ping":
            if self.healthy():
                self._answer(fid, {})
            else:
                self._answer(fid, error={"code": -32000,
                                         "message": "the source is down"})
        elif method == "tools/list":
            self._answer(fid, {"tools": self.tools})
        elif method == "events/list":
            self._answer(fid, {"events": self._types()})
        elif method == "events/stream":
            self._stream(fid, p)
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
            self._conn_done.set()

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
            self._conn_done.set()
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
