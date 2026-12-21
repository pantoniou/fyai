#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Tests of python/fyai_source.py against a fake project server.

The fake server speaks what `fyai serve` and its owner speak to a generator
(doc/event-attach-sdd.md): fyai_hello, fyai_source_attach, then MCP messages in
fyai_source_mcp frames. It runs on a unix socket in a temporary directory.

usage: fyai_source_test.py [unittest options]
"""
import json
import os
import socket
import sys
import tempfile
import threading
import time
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                os.pardir, "python"))
import fyai_source  # noqa: E402

KIND = {"name": "message", "schema": {"type": "object"}}
WAIT = 10


class Conn:
    """One connection of a generator to the fake server."""

    def __init__(self, sock):
        self.sock = sock
        self.buf = b""
        self.frames = []        # what the generator sent, parsed
        self.cond = threading.Condition()
        self.closed = False
        threading.Thread(target=self._read, daemon=True).start()

    def _read(self):
        while True:
            try:
                chunk = self.sock.recv(65536)
            except OSError:
                chunk = b""
            with self.cond:
                if not chunk:
                    self.closed = True
                    self.cond.notify_all()
                    return
                self.buf += chunk
                while b"\n" in self.buf:
                    line, self.buf = self.buf.split(b"\n", 1)
                    self.frames.append(json.loads(line))
                self.cond.notify_all()

    def send(self, value):
        self.sock.sendall((json.dumps(value) + "\n").encode())

    def mcp(self, message):
        message["jsonrpc"] = "2.0"
        self.send({"type": "fyai_source_mcp", "name": "t", "message": message})

    def wait(self, pred, timeout=WAIT):
        """The first frame that @pred accepts."""
        end = time.monotonic() + timeout
        with self.cond:
            while True:
                for f in self.frames:
                    if pred(f):
                        return f
                if time.monotonic() > end or self.closed:
                    raise AssertionError("no such frame in %r" % self.frames)
                self.cond.wait(0.05)

    def messages(self):
        return [f["message"] for f in self.frames
                if f.get("type") == "fyai_source_mcp"]

    def events(self):
        return [m["params"] for m in self.messages()
                if m.get("method") == "notifications/events/event"]

    def wait_events(self, count):
        end = time.monotonic() + WAIT
        while len(self.events()) < count:
            if time.monotonic() > end:
                raise AssertionError("%d events: %r" %
                                     (len(self.events()), self.events()))
            time.sleep(0.02)

    def wait_answer(self, mid):
        return self.wait(lambda f: f.get("type") == "fyai_source_mcp" and
                         f["message"].get("id") == mid)["message"]

    def close(self):
        try:
            self.sock.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        self.sock.close()


class Server:
    """The fake server: a queue of attach answers, then the connections."""

    def __init__(self, directory):
        self.path = os.path.join(directory, "remote.sock")
        self.listener = socket.socket(socket.AF_UNIX)
        self.listener.bind(self.path)
        self.listener.listen(8)
        self.answers = []       # per attach: a dict (success) or a string
        self.conns = []
        self.attached = []      # the connections that attached
        self.cond = threading.Condition()
        threading.Thread(target=self._accept, daemon=True).start()

    def _accept(self):
        while True:
            try:
                sock, _ = self.listener.accept()
            except OSError:
                return
            conn = Conn(sock)
            self.conns.append(conn)
            threading.Thread(target=self._serve, args=(conn,),
                             daemon=True).start()

    def _respond(self, conn, rid, answer):
        if isinstance(answer, str):
            r = {"subtype": "error", "request_id": rid, "error": answer}
        else:
            r = {"subtype": "success", "request_id": rid, "response": answer}
        conn.send({"type": "control_response", "response": r})

    def _serve(self, conn):
        def request(subtype):
            return conn.wait(lambda f: f.get("type") == "control_request" and
                             f["request"]["subtype"] == subtype)
        try:
            f = request("fyai_hello")
            self._respond(conn, f["request_id"], {"version": "x"})
            f = request("fyai_source_attach")
        except AssertionError:
            return
        answer = self.answers.pop(0) if self.answers else {"name": "t"}
        if isinstance(answer, dict):
            answer = dict({"name": f["request"]["name"]}, **answer)
        self._respond(conn, f["request_id"], answer)
        if isinstance(answer, str):
            return
        with self.cond:
            self.attached.append(conn)
            self.cond.notify_all()

    def wait_attached(self, count):
        end = time.monotonic() + WAIT
        with self.cond:
            while len(self.attached) < count:
                if time.monotonic() > end:
                    raise AssertionError("attached %d" % len(self.attached))
                self.cond.wait(0.05)
        return self.attached[count - 1]

    def start(self, conn, delivery=True, heartbeat_ms=30000, cursor=None):
        """What the owner does after an attach: discover, list the types,
        stream the type of the kind."""
        conn.mcp({"id": 1, "method": "server/discover", "params": {}})
        conn.wait_answer(1)
        conn.mcp({"id": 2, "method": "events/list", "params": {}})
        listed = conn.wait_answer(2)
        ext = {"io.modelcontextprotocol/events": {}}
        if delivery:
            ext["io.github.pantoniou.fyai/delivery"] = {}
        conn.mcp({"id": 3, "method": "events/stream", "params": {
            "name": "message", "arguments": {}, "cursor": cursor,
            "heartbeatMs": heartbeat_ms, "_meta": {
                "io.modelcontextprotocol/clientCapabilities":
                    {"extensions": ext}}}})
        conn.wait(lambda f: f.get("type") == "fyai_source_mcp" and
                  f["message"].get("method") == "notifications/events/active")
        return listed

    def close(self):
        self.listener.close()
        for c in self.conns:
            c.close()


def outcome(conn, ident, what, **more):
    """What the owner tells a source about one event."""
    params = {"eventId": ident, "outcome": what}
    params.update(more)
    conn.mcp({"method": "notifications/io.github.pantoniou.fyai/outcome",
              "params": params})


class Base(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.server = Server(self.tmp.name)
        self.sources = []

    def tearDown(self):
        for s in self.sources:
            s.close()
        self.server.close()
        self.tmp.cleanup()

    def source(self, **kw):
        kw.setdefault("backoff", 0.05)
        kw.setdefault("backoff_max", 0.2)
        kw.setdefault("log", lambda *a: None)
        s = fyai_source.Source("t", [KIND], **kw)
        self.sources.append(s)
        return s


class Attach(Base):
    def test_attach_negotiates(self):
        seen = []
        s = self.source(on_attached=seen.append)
        info = s.start_attach(self.server.path, timeout=WAIT)
        self.assertEqual(info["name"], "t")
        self.assertEqual(seen, [info])
        conn = self.server.wait_attached(1)
        # The attach and its hello are the frames of the protocol.
        hello = conn.wait(lambda f: f["request"]["subtype"] == "fyai_hello"
                          if f.get("type") == "control_request" else False)
        self.assertEqual(hello["request"]["protocol"], 1)
        att = conn.wait(lambda f: f.get("type") == "control_request" and
                        f["request"]["subtype"] == "fyai_source_attach")
        self.assertEqual(att["request"]["name"], "t")
        # discover, tools and the types are answered as a source answers.
        conn.mcp({"id": 1, "method": "server/discover", "params": {}})
        r = conn.wait_answer(1)["result"]
        self.assertEqual(r["_meta"]["io.modelcontextprotocol/serverInfo"]
                         ["name"], "t")
        self.assertIn("io.modelcontextprotocol/events",
                      r["capabilities"]["extensions"])
        self.assertIn("io.github.pantoniou.fyai/delivery",
                      r["capabilities"]["extensions"])
        conn.mcp({"id": 2, "method": "tools/list", "params": {}})
        self.assertEqual(conn.wait_answer(2)["result"]["tools"], [])
        conn.mcp({"id": 3, "method": "events/list", "params": {}})
        types = conn.wait_answer(3)["result"]["events"]
        self.assertEqual([t["name"] for t in types], ["message"])
        self.assertEqual(types[0]["payloadSchema"], KIND["schema"])
        self.assertEqual(types[0]["delivery"], ["push"])
        conn.mcp({"id": 4, "method": "ping"})
        self.assertEqual(conn.wait_answer(4)["result"]["resultType"],
                         "complete")

    def test_unhealthy_ping_is_an_error(self):
        state = {"up": True}
        s = self.source(healthy=lambda: state["up"])
        s.start_attach(self.server.path, timeout=WAIT)
        conn = self.server.wait_attached(1)
        state["up"] = False
        conn.mcp({"id": 9, "method": "ping"})
        self.assertIn("error", conn.wait_answer(9))

    def test_refused_for_good(self):
        self.server.answers = ["a configured server has the name"]
        s = self.source()
        with self.assertRaises(fyai_source.AttachRefused):
            s.start_attach(self.server.path, timeout=WAIT)

    def test_transient_refusals_are_retried(self):
        self.server.answers = [
            "no session of this server runs event sources",
            "the source 't' runs already", {"name": "t"}]
        s = self.source()
        s.start_attach(self.server.path, timeout=WAIT)
        self.assertEqual(len(self.server.conns), 3)

    def test_find_socket(self):
        os.makedirs(os.path.join(self.tmp.name, "p", ".fyai", "unix"))
        want = os.path.join(self.tmp.name, "p", ".fyai", "unix", "remote.sock")
        open(want, "w").close()
        sub = os.path.join(self.tmp.name, "p", "a", "b")
        os.makedirs(sub)
        old = os.getcwd()
        try:
            os.chdir(sub)
            os.environ.pop("FYAI_SOCKET", None)
            self.assertEqual(os.path.realpath(fyai_source.find_socket()),
                             os.path.realpath(want))
            self.assertEqual(os.path.realpath(fyai_source.find_socket(
                os.path.join(self.tmp.name, "p"))), os.path.realpath(want))
            with self.assertRaises(FileNotFoundError):
                fyai_source.find_socket(sub)
        finally:
            os.chdir(old)


class Events(Base):
    def test_window_holds_events(self):
        s = self.source(window=2)
        s.start_attach(self.server.path, timeout=WAIT)
        conn = self.server.wait_attached(1)
        for i in range(3):
            s.send("message", "e%d" % i, {"n": i})
        self.assertEqual(conn.events(), [])          # no stream yet
        self.server.start(conn)
        conn.wait_events(2)
        time.sleep(0.2)
        self.assertEqual([e["eventId"] for e in conn.events()], ["e0", "e1"])
        self.assertEqual(conn.events()[0]["_meta"]
                         ["io.modelcontextprotocol/subscriptionId"], 3)
        # An outcome frees a place: the third goes.
        outcome(conn, "e0", "published", cursor="1")
        conn.wait_events(3)
        self.assertEqual([e["eventId"] for e in conn.events()],
                         ["e0", "e1", "e2"])
        self.assertEqual(conn.events()[0]["cursor"], "1")
        self.assertEqual(conn.events()[0]["name"], "message")
        self.assertEqual(s.queued, ["e1", "e2"])

    def test_no_delivery_extension_no_window(self):
        s = self.source(window=1)
        s.start_attach(self.server.path, timeout=WAIT)
        conn = self.server.wait_attached(1)
        for i in range(3):
            s.send("message", "e%d" % i, {})
        self.server.start(conn, delivery=False)
        conn.wait_events(3)

    def test_outcome_and_rejected_callbacks(self):
        acks, rejects = [], []
        s = self.source(on_ack=acks.append,
                        on_rejected=lambda i, why: rejects.append((i, why)))
        s.start_attach(self.server.path, timeout=WAIT)
        conn = self.server.wait_attached(1)
        self.server.start(conn)
        s.send("message", "a", {}, cursor="c1")
        s.send("message", "b", {})
        conn.wait_events(2)
        outcome(conn, "a", "published", cursor="c1", branch="rooms/r1")
        outcome(conn, "b", "rejected", problems=["unknown kind"])
        end = time.monotonic() + WAIT
        while (not acks or not rejects) and time.monotonic() < end:
            time.sleep(0.02)
        self.assertEqual(acks[0].id, "a")
        self.assertEqual(acks[0].cursor, "c1")
        self.assertEqual(acks[0].branch, "rooms/r1")
        self.assertTrue(acks[0].published)
        self.assertIsNone(acks[0].dropped)
        self.assertEqual(rejects, [("b", ["unknown kind"])])
        self.assertEqual(s.queued, [])
        self.assertEqual(s.cursor, "c1")

    def test_dropped_and_answered(self):
        acks = []
        s = self.source(on_ack=acks.append)
        s.start_attach(self.server.path, timeout=WAIT)
        conn = self.server.wait_attached(1)
        self.server.start(conn)
        s.send("message", "a", {})
        conn.wait_events(1)
        outcome(conn, "a", "answered")
        outcome(conn, "a", "dropped", reason="route")
        end = time.monotonic() + WAIT
        while len(acks) < 2 and time.monotonic() < end:
            time.sleep(0.02)
        self.assertTrue(acks[0].answered)
        self.assertEqual(s.queued, [] if acks[1].dropped else ["a"])
        self.assertTrue(acks[1].dropped)
        self.assertEqual(acks[1].reason, "route")
        self.assertEqual(s.queued, [])

    def test_queue_is_bounded(self):
        s = self.source(queue_max=2)
        s.send("message", "a", {})
        s.send("message", "b", {})
        self.assertEqual(s.send("message", "a", {}), "1")     # no duplicate
        with self.assertRaises(fyai_source.QueueFull):
            s.send("message", "c", {})
        self.assertEqual(s.queued, ["a", "b"])

    def test_retired_ids_leave_the_sent_set(self):
        s = self.source()
        s.start_attach(self.server.path, timeout=WAIT)
        conn = self.server.wait_attached(1)
        self.server.start(conn)
        for i in "abc":
            s.send("message", i, {})
        conn.wait_events(3)
        self.assertEqual(s._sent, {"a", "b", "c"})
        outcome(conn, "a", "published")
        outcome(conn, "b", "rejected", problems=["unknown kind"])
        outcome(conn, "c", "duplicate")
        end = time.monotonic() + WAIT
        while (s.queued or s._sent) and time.monotonic() < end:
            time.sleep(0.02)
        self.assertEqual(s.queued, [])
        self.assertEqual(s._sent, set())

    def test_heartbeats(self):
        s = self.source()
        s.start_attach(self.server.path, timeout=WAIT)
        conn = self.server.wait_attached(1)
        self.server.start(conn, heartbeat_ms=50)
        beats = lambda: [m for m in conn.messages() if m.get("method") ==
                         "notifications/events/heartbeat"]
        end = time.monotonic() + WAIT
        while len(beats()) < 2 and time.monotonic() < end:
            time.sleep(0.02)
        self.assertGreaterEqual(len(beats()), 2)
        self.assertEqual(beats()[0]["params"]["_meta"]
                         ["io.modelcontextprotocol/subscriptionId"], 3)

    def test_cursor_of_the_stream_retires_events(self):
        s = self.source()
        s.start_attach(self.server.path, timeout=WAIT)
        conn = self.server.wait_attached(1)
        for i in (1, 2, 3):
            s.send("message", "e%d" % i, {}, cursor="c%d" % i)
        self.server.start(conn, cursor="c2")
        conn.wait_events(1)
        # An event sent after that comes next: e1 and e2 are not on their way.
        s.send("message", "e4", {}, cursor="c4")
        conn.wait_events(2)
        self.assertEqual([e["eventId"] for e in conn.events()], ["e3", "e4"])
        self.assertEqual(s.queued, ["e3", "e4"])


class Tools(Base):
    def test_close_waits_for_a_tool_that_runs(self):
        # The handler returns after the close was asked for: its answer is
        # sent, not lost with the connection.
        started, release = threading.Event(), threading.Event()
        s = self.source()

        @s.tool("slow")
        def slow(args):
            started.set()
            release.wait(WAIT)
            return "late"

        s.start_attach(self.server.path, timeout=WAIT)
        conn = self.server.wait_attached(1)
        conn.mcp({"id": 7, "method": "tools/call", "params": {
            "name": "slow", "arguments": {}}})
        self.assertTrue(started.wait(WAIT))
        closer = threading.Thread(target=s.close, daemon=True)
        closer.start()
        time.sleep(0.2)
        self.assertTrue(closer.is_alive(), "close did not wait for the tool")
        release.set()
        closer.join(WAIT)
        r = conn.wait_answer(7)["result"]
        self.assertEqual(r["content"][0]["text"], "late")

    def test_tool_round_trip(self):
        s = self.source()

        @s.tool("reply", "Post a reply", {"type": "object"})
        def reply(args):
            return "replied to " + args["channel"]

        @s.tool("fail")
        def fail(args):
            raise ValueError("no luck")

        @s.tool("raw")
        def raw(args):
            return {"content": [{"type": "text", "text": "r"}],
                    "isError": False}

        s.start_attach(self.server.path, timeout=WAIT)
        conn = self.server.wait_attached(1)
        conn.mcp({"id": 1, "method": "tools/list", "params": {}})
        names = [t["name"] for t in conn.wait_answer(1)["result"]["tools"]]
        self.assertEqual(names, ["reply", "fail", "raw"])
        conn.mcp({"id": 2, "method": "tools/call", "params": {
            "name": "reply", "arguments": {"channel": "C1"}}})
        r = conn.wait_answer(2)["result"]
        self.assertEqual(r["content"][0]["text"], "replied to C1")
        self.assertFalse(r["isError"])
        conn.mcp({"id": 3, "method": "tools/call", "params": {
            "name": "fail", "arguments": {}}})
        r = conn.wait_answer(3)["result"]
        self.assertTrue(r["isError"])
        self.assertIn("no luck", r["content"][0]["text"])
        conn.mcp({"id": 4, "method": "tools/call", "params": {
            "name": "nope", "arguments": {}}})
        self.assertTrue(conn.wait_answer(4)["result"]["isError"])
        conn.mcp({"id": 5, "method": "tools/call", "params": {
            "name": "raw", "arguments": {}}})
        self.assertEqual(conn.wait_answer(5)["result"]["content"][0]["text"],
                         "r")


class Reconnect(Base):
    def test_reattach_after_the_connection_ends(self):
        s = self.source()
        s.start_attach(self.server.path, timeout=WAIT)
        first = self.server.wait_attached(1)
        first.close()
        second = self.server.wait_attached(2)
        self.assertIsNot(first, second)
        self.assertTrue(s.wait_attached(WAIT))

    def test_backoff_grows_and_resets(self):
        # The server is not there: each attempt is followed by a wait, which
        # doubles up to the most. The test reads the waits that the source
        # asks for; it does not time them, which a loaded host skews.
        class Waits(threading.Event):
            def __init__(self, limit):
                super().__init__()
                self.limit, self.asked = limit, []

            def wait(self, timeout=None):
                self.asked.append(timeout)
                if len(self.asked) >= self.limit:
                    self.set()
                return self.is_set()

        s = self.source(backoff=0.05, backoff_max=0.4)
        s._stop = Waits(6)
        os.unlink(self.server.path)
        s.run_attach(os.path.join(self.tmp.name, "x"))
        # 0.05, 0.1, 0.2, 0.4, 0.4: grows, and stops at the most.
        self.assertEqual(s._stop.asked, [0.05, 0.1, 0.2, 0.4, 0.4, 0.4])

    def test_resend_after_the_cursor(self):
        resumed = []
        s = self.source(on_resume=lambda info, ids: resumed.append((info, ids)))
        s.start_attach(self.server.path, timeout=WAIT)
        first = self.server.wait_attached(1)
        self.server.start(first)
        for i in (1, 2, 3):
            s.send("message", "e%d" % i, {"n": i}, cursor="c%d" % i)
        first.wait_events(3)
        # fyai has e1 and e2 when the connection goes (the ack was lost), and
        # says so in the answer of the next attach; e3 is sent again.
        self.server.answers = [{"cursor": "c2", "branch": "r"}]
        first.close()
        second = self.server.wait_attached(2)
        self.server.start(second)
        second.wait_events(1)
        time.sleep(0.2)
        self.assertEqual([e["eventId"] for e in second.events()], ["e3"])
        info, ids = resumed[-1]
        self.assertEqual(info["cursor"], "c2")
        self.assertEqual(ids, ["e1", "e2"])
        self.assertEqual(s.queued, ["e3"])
        self.assertEqual(s.cursor, "c2")

    def test_unknown_cursor_sends_everything_again(self):
        s = self.source()
        s.start_attach(self.server.path, timeout=WAIT)
        first = self.server.wait_attached(1)
        self.server.start(first)
        s.send("message", "a", {}, cursor="c1")
        s.send("message", "b", {}, cursor="c2")
        first.wait_events(2)
        self.server.answers = [{"cursor": "elsewhere"}]
        first.close()
        second = self.server.wait_attached(2)
        self.server.start(second)
        second.wait_events(2)
        self.assertEqual([e["eventId"] for e in second.events()], ["a", "b"])

    def test_window_starts_over_after_a_reattach(self):
        s = self.source(window=1)
        s.start_attach(self.server.path, timeout=WAIT)
        first = self.server.wait_attached(1)
        self.server.start(first)
        s.send("message", "a", {})
        s.send("message", "b", {})
        first.wait_events(1)
        first.close()
        second = self.server.wait_attached(2)
        self.server.start(second)
        second.wait_events(1)
        time.sleep(0.2)
        self.assertEqual([e["eventId"] for e in second.events()], ["a"])


class Stdio(unittest.TestCase):
    """The same source as an MCP server that fyai starts."""

    def test_stdio(self):
        acks = []
        s = fyai_source.Source("t", [KIND], on_ack=acks.append,
                               log=lambda *a: None)

        @s.tool("echo")
        def echo(args):
            return args["text"]

        in_r, in_w = os.pipe()
        out_r, out_w = os.pipe()
        stdin, stdout = os.fdopen(in_r), os.fdopen(out_w, "w")
        replies = os.fdopen(out_r)
        feed = os.fdopen(in_w, "w")
        t = threading.Thread(target=s.run_stdio, args=(stdin, stdout),
                             daemon=True)
        t.start()

        def say(message):
            message["jsonrpc"] = "2.0"
            feed.write(json.dumps(message) + "\n")
            feed.flush()

        def next_message():
            return json.loads(replies.readline())

        say({"id": 1, "method": "server/discover", "params": {}})
        self.assertIn("io.modelcontextprotocol/events",
                      next_message()["result"]["capabilities"]["extensions"])
        s.send("message", "a", {"x": 1})
        s.send("message", "b", {"x": 2})
        say({"id": 2, "method": "events/stream", "params": {
            "name": "message", "arguments": {}, "_meta": {
                "io.modelcontextprotocol/clientCapabilities": {"extensions": {
                    "io.github.pantoniou.fyai/delivery": {}}}}}})
        got = [next_message(), next_message(), next_message()]
        self.assertEqual([m["method"] for m in got], [
            "notifications/events/active", "notifications/events/event",
            "notifications/events/event"])
        self.assertEqual(got[1]["params"]["eventId"], "a")
        say({"method": "notifications/io.github.pantoniou.fyai/outcome",
             "params": {"eventId": "a", "outcome": "published",
                        "cursor": "1"}})
        say({"id": 3, "method": "tools/call", "params": {
            "name": "echo", "arguments": {"text": "hi"}}})
        self.assertEqual(next_message()["result"]["content"][0]["text"], "hi")
        feed.close()
        t.join(WAIT)
        self.assertFalse(t.is_alive())
        self.assertEqual(acks[0].id, "a")
        for f in (stdin, stdout, replies):
            f.close()


if __name__ == "__main__":
    unittest.main()
