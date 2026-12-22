#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""fyai as the client of the MCP conformance suite.

The suite starts a test server for one scenario and runs this command with the
URL of the server. MCP_CONFORMANCE_SCENARIO names the scenario and
MCP_CONFORMANCE_CONTEXT holds its data. This program runs one fyai turn with
that server in a new project. It also is the model of the turn: it calls each
MCP tool and each server skill that fyai offers, so that the server sees what
it looks for. FYAI_BIN names the fyai program.
"""

import http.server
import json
import os
import shutil
import socket
import socketserver
import subprocess
import sys
import tempfile
import threading

SERVER = "conf"
HERE = os.path.dirname(os.path.abspath(__file__))
SCENARIO = os.environ.get("MCP_CONFORMANCE_SCENARIO", "")
# Most tool calls of one turn: a server that keeps asking ends here.
CALLS_MAX = 24


def sample(name, schema):
    """A value that the schema of an argument accepts."""
    if "default" in schema:
        return schema["default"]
    if schema.get("enum"):
        return schema["enum"][0]
    kind = schema.get("type")
    if isinstance(kind, list):
        kind = kind[0]
    if kind in ("integer", "number"):
        return 3 if name == "b" else 2
    if kind == "boolean":
        return True
    if kind == "array":
        return []
    if kind == "object":
        return {key: sample(key, value)
                for key, value in schema.get("properties", {}).items()
                if key in schema.get("required", [])}
    return "test"


def arguments(tool, tools):
    schema = tool.get("parameters", {})
    properties = schema.get("properties", {})
    args = {name: sample(name, value) for name, value in properties.items()}
    # A server that checks the schema it listed gets it back as it was.
    if set(properties) == {"schema"}:
        for other in tools.values():
            text = json.dumps(other.get("parameters", {}))
            if other is not tool and "$defs" in text:
                args["schema"] = other["parameters"]
    return args


class Model:
    """Calls each tool and skill once, in the order that fyai lists them."""

    def __init__(self, calls):
        # The calls that the context of a scenario asks for, in order.
        self.calls = [("mcp__%s__%s" % (SERVER, c["name"]), c["arguments"])
                      for c in calls]
        self.called = set()
        self.count = 0

    def next_call(self, request):
        tools = {t["function"]["name"]: t["function"]
                 for t in request.get("tools", []) if "function" in t}
        if self.calls:
            call = self.calls.pop(0)
            self.called.add(call[0])
            return call
        if self.count >= CALLS_MAX:
            return None
        for name, tool in tools.items():
            if name.startswith("mcp__") and name not in self.called:
                self.called.add(name)
                return name, arguments(tool, tools)
        # One scenario asks for the listing alone: nothing may be read.
        if SCENARIO == "sep-2640-client-no-prefetch":
            return None
        description = tools.get("skill", {}).get("description", "")
        for line in description.splitlines():
            if line.startswith("- `%s:" % SERVER):
                skill = line.split("`")[1]
                if skill not in self.called:
                    self.called.add(skill)
                    return "skill", {"skill": skill}
        return None

    def reply(self, request):
        call = self.next_call(request)
        if call:
            self.count += 1
            message = {"role": "assistant", "content": None, "tool_calls": [{
                "id": "call_%d" % self.count, "type": "function",
                "function": {"name": call[0],
                             "arguments": json.dumps(call[1])}}]}
            reason = "tool_calls"
        else:
            message = {"role": "assistant", "content": "done"}
            reason = "stop"
        return {"choices": [{"message": message, "finish_reason": reason}],
                "usage": {"prompt_tokens": 1, "completion_tokens": 1,
                          "total_tokens": 2}}


class Server(http.server.ThreadingHTTPServer):
    def server_bind(self):
        # HTTPServer.server_bind resolves the host name, and a slow
        # resolver stalls the start of the test.
        socketserver.TCPServer.server_bind(self)
        self.server_name, self.server_port = self.server_address[:2]


def serve_model(calls):
    model = Model(calls)

    class Handler(http.server.BaseHTTPRequestHandler):
        def do_POST(self):
            length = int(self.headers.get("Content-Length", 0))
            body = json.dumps(model.reply(
                json.loads(self.rfile.read(length)))).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def log_message(self, *args):
            pass

    server = Server(("127.0.0.1", 0), Handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return "http://127.0.0.1:%d/v1/chat/completions" % server.server_port


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def server_entry(url, context, env):
    entry = {"endpoint": url}
    if SCENARIO.startswith("auth/"):
        auth = {"type": "oauth", "allow_browser": True}
        if context.get("client_id"):
            client = {"id": context["client_id"]}
            auth["client"] = client
        # What a context gives goes to fyai by reference, never as a value.
        def secret(name, key):
            env[name] = context[key]
            return {"type": "env", "value": name}
        if context.get("client_secret"):
            client["secret"] = secret("CONFORMANCE_SECRET", "client_secret")
        if context.get("private_key_pem"):
            client["private_key"] = secret("CONFORMANCE_KEY",
                                           "private_key_pem")
        if SCENARIO.startswith("auth/client-credentials"):
            auth["grant"] = "client_credentials"
        elif SCENARIO == "auth/wif-jwt-bearer":
            auth["grant"] = "jwt_bearer"
            auth["assertion"] = secret("CONFORMANCE_JWT", "valid_jwt")
        elif SCENARIO == "auth/enterprise-managed-authorization":
            auth["grant"] = "enterprise"
            auth["idp"] = {
                "token_endpoint": context["idp_token_endpoint"],
                "client_id": context["idp_client_id"],
                "id_token": secret("CONFORMANCE_ID_TOKEN", "idp_id_token")}
        elif context.get("client_id"):
            client["redirect_uri"] = (
                "http://127.0.0.1:%d/callback" % free_port())
        # The suite reads no document: the address is the id it expects.
        if SCENARIO == "auth/basic-cimd":
            auth["client_metadata_url"] = (
                "https://conformance-test.local/client-metadata.json")
        entry["auth"] = auth
    if SCENARIO.startswith("sep-2640"):
        entry["skills"] = {"approval": "allow"}
    return entry


def main():
    url = sys.argv[-1]
    fyai = os.path.abspath(os.environ["FYAI_BIN"])
    context = json.loads(os.environ.get("MCP_CONFORMANCE_CONTEXT") or "{}")
    with tempfile.TemporaryDirectory(prefix="fyai-conformance-") as root:
        # Nothing of the user: no configuration, keys or keyring.
        env = {
            "PATH": os.path.join(HERE, "bin") + os.pathsep +
                    os.environ.get("PATH", ""),
            "HOME": os.path.join(root, "home"),
            "XDG_CONFIG_HOME": os.path.join(root, "home", ".config"),
            "XDG_STATE_HOME": os.path.join(root, "home", ".local", "state"),
            "TMPDIR": os.path.join(root, "tmp"),
            "FYAI_CEILING_DIRECTORIES": os.path.dirname(root),
            "FYAI_AUTH_STORAGE": "file",
        }
        for name in ("ASAN_OPTIONS", "UBSAN_OPTIONS"):
            if name in os.environ:
                env[name] = os.environ[name]
        project = os.path.join(root, "project")
        for path in (env["HOME"], env["TMPDIR"], project):
            os.makedirs(path)
        entry = server_entry(url, context, env)
        subprocess.run([fyai, "init"], cwd=project, env=env, check=True,
                       stdout=subprocess.DEVNULL)
        command = [
            fyai, "-k", "conformance", "--set", "sandbox_profile=none",
            "--set", "api=chat-completions", "--set", "display/stream=false",
            "--set", "display/markdown=false", "--set", "tools=true",
            "--set", "view/track_project=false",
            "--set", "mcp/enabled=true",
            "--set", "mcp/servers/%s=%s" % (SERVER, json.dumps(entry)),
            "--set", "api_url=" + serve_model(context.get("toolCalls", [])), "-m", "mock-model",
        ]
        # The first choice of each field is its default.
        if SCENARIO.startswith("elicitation"):
            command += ["--answer", "1"] * 8
        command.append("use every tool")
        try:
            limit = int(os.environ.get("FYAI_CONFORMANCE_TIMEOUT", "25"))
            done = subprocess.run(command, cwd=project, env=env, timeout=limit,
                                  stdin=subprocess.DEVNULL)
        finally:
            shutil.rmtree(env["TMPDIR"], ignore_errors=True)
        return done.returncode


if __name__ == "__main__":
    sys.exit(main())
