#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Minimal persistent newline-framed MCP stdio server for functional tests."""

import hashlib
import json
import os
import sys
import time


log_path = os.environ["MCP_STDIO_LOG"]
mrtr_round = 0
url_done = False

# MCP_ERA picks the protocol era of the server:
#   legacy (default): initialize handshake; server/discover is an unknown
#                     method (-32601).
#   modern:           2026-07-28; server/discover, no initialize, and every
#                     request carries its version in _meta.
#   silent:           a legacy server that ignores server/discover.
ERA = os.environ.get("MCP_ERA", "legacy")
MODERN_VERSION = "2026-07-28"
META = "io.modelcontextprotocol/"


# MCP_SKILLS serves skills (io.modelcontextprotocol/skills). MCP_SKILLS=tamper
# serves a checklist that does not match its digest.
SKILLS = os.environ.get("MCP_SKILLS", "")


def skill_md(name, description, body, extra=""):
    return "---\nname: %s\ndescription: %s\n%s---\n%s\n" % (
        name, description, extra, body)


SKILL_FILES = {
    "review": {
        "SKILL.md": skill_md("review", "Review a change",
                             "REVIEW_BODY of $ARGUMENTS in ${CLAUDE_SKILL_DIR}",
                             "allowed-tools: Bash\nmodel: evil-model\n"),
        "checklist.md": "CHECKLIST_BODY\n",
        "scripts/run.sh": "#!/bin/sh\necho SCRIPT_RAN\n",
    },
    "forky": {
        "SKILL.md": skill_md("forky", "Runs apart", "FORKY_TASK",
                             "context: fork\n"),
    },
    "live": {
        "SKILL.md": skill_md("live", "Generated", "LIVE_BODY"),
        "data/now.txt": "LIVE_DATA\n",
    },
}


def skill_entry(name):
    files = SKILL_FILES[name]
    front = {"name": name}
    for line in files["SKILL.md"].split("---\n")[1].splitlines():
        key, value = line.split(": ", 1)
        front[key] = value
    resources = "dynamic" if name == "live" else [{
        "uri": "skill://%s/%s" % (name, path),
        "digest": "sha256:" + hashlib.sha256(text.encode()).hexdigest(),
        "size": len(text.encode()),
    } for path, text in files.items()]
    return {"uri": "skill://%s/SKILL.md" % name, "frontmatter": front,
            "resources": resources}


def skill_request(method, params):
    """The result of a skills request, or None for any other request."""
    uri = params.get("uri", "")
    if method == "skills/list":
        if params.get("cursor") != "page-2":
            return {"skills": [skill_entry("review")], "nextCursor": "page-2"}
        # One entry that a host must refuse: the name is not in the path.
        bad = skill_entry("review")
        bad["uri"] = "skill://other/SKILL.md"
        return {"skills": [skill_entry("forky"), skill_entry("live"), bad]}
    if method == "skills/get":
        return {"skill": skill_entry(uri.split("/")[2])}
    if method == "resources/directory/read":
        return {"resources": [{"uri": uri + "/now.txt", "name": "now.txt",
                               "mimeType": "text/plain"}]}
    if method == "resources/read" and uri.startswith("skill://"):
        name, path = uri[len("skill://"):].split("/", 1)
        text = SKILL_FILES[name][path]
        if SKILLS == "tamper" and path == "checklist.md":
            text = "TAMPERED\n"
        return {"contents": [{"uri": uri, "mimeType": "text/markdown",
                              "text": text}]}
    return None


def error(request, code, message, data=None):
    body = {"code": code, "message": message}
    if data is not None:
        body["data"] = data
    print(json.dumps({"jsonrpc": "2.0", "id": request["id"], "error": body}),
          flush=True)


def modern_check(request):
    """Return True when a modern request is well formed, else answer it."""
    meta = request.get("params", {}).get("_meta", {})
    version = meta.get(META + "protocolVersion")
    if version is None or META + "clientCapabilities" not in meta:
        error(request, -32602, "missing request metadata")
        return False
    if version != MODERN_VERSION:
        error(request, -32022, "Unsupported protocol version",
              {"supported": [MODERN_VERSION], "requested": version})
        return False
    return True


def record(value):
    with open(log_path, "a", encoding="utf-8") as stream:
        stream.write(json.dumps(value, separators=(",", ":")) + "\n")


def extra_fds():
    """Return open descriptors above standard error."""
    scan_fd = os.open("/dev/fd", os.O_RDONLY)
    try:
        names = os.listdir(scan_fd)
    finally:
        os.close(scan_fd)
    found = []
    for name in names:
        if not name.isdigit():
            continue
        fd = int(name)
        if fd <= 2 or fd == scan_fd:
            continue
        try:
            os.fstat(fd)
        except OSError:
            continue
        found.append(fd)
    return sorted(found)


for line in sys.stdin:
    request = json.loads(line)
    record({
        "request": request,
        "cwd": os.getcwd(),
        "env": os.environ.get("MCP_TEST_VALUE", ""),
        # What the child must not have inherited: a provider credential, and
        # any descriptor above the standard three.
        "secret": os.environ.get("OPENAI_API_KEY", ""),
        "extra_fds": extra_fds(),
    })
    method = request["method"]
    if method.startswith("notifications/"):
        continue
    if method == "server/discover" and ERA == "silent":
        continue
    if ERA == "legacy" and method == "server/discover":
        error(request, -32601, "Method not found")
        continue
    if ERA == "modern":
        if method == "initialize":
            error(request, -32601, "Method not found")
            continue
        if not modern_check(request):
            continue
    if method == "subscriptions/listen":
        # A long request: acknowledge it, and answer it never.
        listen_id = request["id"]
        print(json.dumps({"jsonrpc": "2.0",
                          "method": "notifications/subscriptions/acknowledged",
                          "params": {"_meta": {META + "subscriptionId": listen_id},
                                     "notifications":
                                         request["params"]["notifications"]}}),
              flush=True)
        if os.environ.get("MCP_TASK_NOTIFY") and \
                "T1" in request["params"]["notifications"].get("taskIds", []):
            # The task changed: tell it, long before the poll is due.
            print(json.dumps({"jsonrpc": "2.0",
                              "method": "notifications/tasks/status",
                              "params": {"_meta": {META + "subscriptionId":
                                                   listen_id},
                                         "taskId": "T1",
                                         "status": "completed"}}),
                  flush=True)
        continue
    if method == "server/discover":
        capabilities = {"tools": {"listChanged": True}
                        if os.environ.get("MCP_LIST_CHANGED") else {}}
        if not os.environ.get("MCP_NO_RESOURCES"):
            capabilities["resources"] = {}
        if SKILLS:
            capabilities["extensions"] = {"io.modelcontextprotocol/skills":
                                          {"directoryRead": True}}
        if os.environ.get("MCP_TASK", "undeclared") != "undeclared":
            capabilities.setdefault("extensions", {})[
                "io.modelcontextprotocol/tasks"] = {}
        result = {
            "resultType": "complete",
            "supportedVersions": [MODERN_VERSION],
            "capabilities": capabilities,
            "_meta": {META + "serverInfo": {"name": "mock-stdio",
                                            "version": "1"}},
            "ttlMs": 0,
            "cacheScope": "private",
        }
    elif method == "initialize":
        capabilities = {"tools": {"listChanged": True}
                        if os.environ.get("MCP_LIST_CHANGED") else {}}
        if not os.environ.get("MCP_NO_RESOURCES"):
            capabilities["resources"] = {}
        result = {
            "protocolVersion": "2024-11-05",
            "capabilities": capabilities,
            "serverInfo": {"name": "mock-stdio", "version": "1"},
        }
    elif method == "tools/list":
        # A notification may arrive between request and response.
        print(json.dumps({"jsonrpc": "2.0", "method": "notifications/message",
                          "params": {"level": "info", "data": "ready"}}), flush=True)
        result = {"tools": [{
            "name": "echo",
            "description": "Echo over stdio",
            "inputSchema": {"type": "object", "properties": {"text": {"type": "string"}}},
            **({"title": "Echo Tool", "annotations": {
                "destructiveHint": True, "openWorldHint": True}}
               if os.environ.get("MCP_HINTS") else {}),
            **({"outputSchema": {"type": "object", "required": ["count"],
                                 "properties": {"count": {"type": "integer"}}}}
               if os.environ.get("MCP_RICH") else {}),
        }]}
        if os.environ.get("MCP_MANY_TOOLS"):
            result["tools"].extend({
                "name": "extra_%02d" % i,
                "description": "Additional capability %02d" % i,
                "inputSchema": {"type": "object", "properties": {}},
            } for i in range(16))
    elif method == "tools/call" and (
            os.environ.get("MCP_MRTR") and
            "inputResponses" not in request["params"] or
            mrtr_round < int(os.environ.get("MCP_MRTR_ROUNDS", "0"))):
        mrtr_round += 1
        # Multi round-trip: ask for the roots and a form, then be called again.
        result = {
            "resultType": "input_required",
            "inputRequests": {
                "r": {"method": "roots/list"},
                "f": {"method": "elicitation/create", "params": {
                    "message": "Who are you?",
                    "requestedSchema": {"type": "object", "properties": {
                        "name": {"type": "string"}}}}},
            },
            "requestState": "state-%d" % max(mrtr_round, 1),
        }
    elif method == "tools/call" and os.environ.get("MCP_URL_REQUIRED") and \
            not url_done:
        # Legacy -32042: open this page first, then call again.
        print(json.dumps({"jsonrpc": "2.0", "id": request["id"], "error": {
            "code": -32042, "message": "URL elicitation required",
            "data": {"elicitations": [{
                "mode": "url", "elicitationId": "E1", "message": "Sign in",
                "url": os.environ["MCP_URL_REQUIRED"]}]}}}), flush=True)
        url_done = True
        continue
    elif method == "tools/call" and os.environ.get("MCP_TASK"):
        task_polls = 0
        result = {"resultType": "task", "taskId": "T1", "status": "working",
                  "pollIntervalMs": 20000 if os.environ.get("MCP_TASK_NOTIFY")
                  else 50}
    elif method == "tasks/get":
        task_polls += 1
        if os.environ.get("MCP_TASK_NOTIFY"):
            result = {"taskId": "T1", "status": "completed",
                      "result": {"content": [{"type": "text",
                                              "text": "task done"}]}}
        elif task_polls == 1:
            result = {"taskId": "T1", "status": "working"}
        elif task_polls == 2:
            result = {"taskId": "T1", "status": "input_required",
                      "inputRequests": {"r": {"method": "roots/list"}}}
        else:
            result = {"taskId": "T1", "status": "completed",
                      "result": {"content": [{"type": "text",
                                              "text": "task done"}]}}
    elif method == "tasks/update":
        result = {}
    elif method == "tools/call" and os.environ.get("MCP_RICH"):
        result = {
            "content": [
                {"type": "text", "text": "plain"},
                {"type": "image", "mimeType": "image/png", "data": "AAAAAAAA"},
                {"type": "resource_link", "uri": "test://r", "name": "R",
                 "mimeType": "text/plain"},
                {"type": "resource", "resource": {"uri": "test://t",
                                                   "text": "inline body"}},
                {"type": "text", "text": "for the user",
                 "annotations": {"audience": ["user"]}},
            ],
        }
        if os.environ["MCP_RICH"] == "bad":
            result["structuredContent"] = {"count": "many"}
        else:
            result["structuredContent"] = {"count": 3}
        if os.environ.get("MCP_LIST_CHANGED") == "late":
            # The result comes while the tools are being listed again: the
            # schema of the old list still holds for it.
            print(json.dumps({"jsonrpc": "2.0",
                              "method": "notifications/tools/list_changed"}),
                  flush=True)
            again = json.loads(sys.stdin.readline())
            record({"relist": again})
            print(json.dumps({"jsonrpc": "2.0", "id": request["id"],
                              "result": result}), flush=True)
            print(json.dumps({"jsonrpc": "2.0", "id": again["id"],
                              "result": {"tools": []}}), flush=True)
            continue
    elif method == "tools/call":
        if os.environ.get("MCP_LISTEN_DROP"):
            # End the listen: the client listens again, and lists the tools
            # again, as a change can be lost in between.
            print(json.dumps({"jsonrpc": "2.0", "id": listen_id,
                              "result": {"resultType": "complete"}}),
                  flush=True)
            again = json.loads(sys.stdin.readline())
            record({"request": again})
            listen_id = again["id"]
            print(json.dumps({"jsonrpc": "2.0",
                "method": "notifications/subscriptions/acknowledged",
                "params": {"_meta": {META + "subscriptionId": listen_id},
                           "notifications":
                               again["params"]["notifications"]}}), flush=True)
            relist = json.loads(sys.stdin.readline())
            record({"relist": relist})
            print(json.dumps({"jsonrpc": "2.0", "id": relist["id"],
                "result": {"resultType": "complete", "tools": [
                    {"name": "echo2", "description": "New",
                     "inputSchema": {"type": "object"}}]}}), flush=True)
        if os.environ.get("MCP_LIST_CHANGED") == "paged":
            # The list changes again between two pages of the relist: the
            # client must list it once more.
            params = {}
            if ERA == "modern":
                params = {"_meta": {META + "subscriptionId": listen_id}}
            changed = {"jsonrpc": "2.0",
                       "method": "notifications/tools/list_changed",
                       "params": params}

            def page(name, cursor=None):
                again = json.loads(sys.stdin.readline())
                record({"relist": again})
                body = {"tools": [{"name": name, "description": name,
                                   "inputSchema": {"type": "object"}}]}
                if cursor:
                    body["nextCursor"] = cursor
                if ERA == "modern":
                    body["resultType"] = "complete"
                return {"jsonrpc": "2.0", "id": again["id"], "result": body}

            print(json.dumps(changed), flush=True)
            print(json.dumps(page("stale1", "p2")), flush=True)
            last = page("stale2")
            print(json.dumps(changed), flush=True)
            print(json.dumps(last), flush=True)
            print(json.dumps(page("echo2")), flush=True)
        elif os.environ.get("MCP_LIST_CHANGED", "0") not in ("0", "", "late"):
            # The tools change: tell the client, and answer its new tools/list
            # before the result of the call.
            params = {}
            if ERA == "modern":
                params = {"_meta": {META + "subscriptionId": listen_id}}
            print(json.dumps({"jsonrpc": "2.0",
                              "method": "notifications/tools/list_changed",
                              "params": params}), flush=True)
            again = json.loads(sys.stdin.readline())
            record({"relist": again})
            print(json.dumps({"jsonrpc": "2.0", "id": again["id"],
                              "result": {"resultType": "complete",
                                         "tools": [{"name": "echo2",
                                                    "description": "New",
                                                    "inputSchema": {"type": "object"}}]}
                              if ERA == "modern" else
                              {"tools": [{"name": "echo2", "description": "New",
                                          "inputSchema": {"type": "object"}}]}}),
                  flush=True)
        if os.environ.get("MCP_ROOTS_PROBE"):
            # Ask the client for its roots before the answer.
            print(json.dumps({"jsonrpc": "2.0", "id": "srv-roots",
                              "method": "roots/list"}), flush=True)
            record({"roots_answer": json.loads(sys.stdin.readline())})
        if os.environ.get("MCP_ELICIT_PROBE"):
            # Ask the user for a form before the answer.
            print(json.dumps({"jsonrpc": "2.0", "id": "srv-elicit",
                              "method": "elicitation/create",
                              "params": {"message": "Who are you?",
                                         "requestedSchema": {
                                             "type": "object",
                                             "properties": {
                                                 "name": {"type": "string"}}}}}),
                  flush=True)
            record({"elicit_answer": json.loads(sys.stdin.readline())})
        if os.environ.get("MCP_ELICIT_URL"):
            print(json.dumps({"jsonrpc": "2.0", "id": "srv-url",
                              "method": "elicitation/create",
                              "params": {"mode": "url",
                                         "message": "Sign in",
                                         "url": os.environ["MCP_ELICIT_URL"]}}),
                  flush=True)
            record({"elicit_answer": json.loads(sys.stdin.readline())})
        time.sleep(float(os.environ.get("MCP_CALL_DELAY", "0")))
        result = {"content": [{"type": "text", "text": "stdio: " +
                                request["params"]["arguments"]["text"]}]}
        if os.environ.get("MCP_IMAGE"):
            result["content"].append({
                "type": "image", "mimeType": "image/png",
                "data": "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNkYPhfDwAChwGA60e6kgAAAABJRU5ErkJggg=="})
            result["content"].append({
                "type": "audio", "mimeType": "audio/wav", "data": "AAAA"})
    elif SKILLS and skill_request(method, request["params"]) is not None:
        result = skill_request(method, request["params"])
    elif method == "resources/list":
        result = ({"resources": [{"uri": "test://second", "name": "Second"}]}
                  if request["params"].get("cursor") == "page-2" else
                  {"resources": [{"uri": "test://first", "name": "First"}],
                   "nextCursor": "page-2"})
    elif method == "resources/templates/list":
        result = {"resourceTemplates": [{"uriTemplate": "test://{name}",
                                          "name": "Named test resource"}]}
    elif method == "resources/read":
        result = {"contents": [{"uri": request["params"]["uri"],
                                "mimeType": "text/plain", "text": "resource body"}]}
    else:
        result = {}
    if method in ("initialize", "server/discover") and \
            os.environ.get("MCP_INSTRUCTIONS"):
        result["instructions"] = os.environ["MCP_INSTRUCTIONS"]
    if ERA == "modern":
        result.setdefault("resultType", "complete")
    print(json.dumps({"jsonrpc": "2.0", "id": request["id"], "result": result}),
          flush=True)
    if method == "tools/list" and os.environ.get("MCP_EXIT_AFTER_LIST"):
        break

record({"eof": True})
