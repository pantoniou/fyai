#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""A hermetic stand-in for `codex app-server`.

It answers initialize, account/read and account/rateLimits/read with one JSON
object a line, and appends each method that it gets to a log.

Usage: fake_codex.py LOG STATE [CLI arguments...]

STATE is a JSON file that a case can change between runs:
{"email": "...", "limits": {...}}; without "limits" the read fails.
"""
import json
import sys

LOG, STATE = sys.argv[1], sys.argv[2]


def send(frame):
    sys.stdout.write(json.dumps(frame) + "\n")
    sys.stdout.flush()


def main():
    with open(STATE) as f:
        state = json.load(f)
    for line in sys.stdin:
        msg = json.loads(line)
        method = msg.get("method")
        with open(LOG, "a") as f:
            f.write(method + "\n")
        if "id" not in msg:
            continue
        if method == "initialize":
            send({"id": msg["id"], "result": {"userAgent": "fake"}})
        elif method == "account/read":
            send({"method": "account/updated", "params": {}})
            send({"id": msg["id"], "result": {"account": {
                "type": "chatgpt", "email": state["email"]}}})
        elif method == "account/rateLimits/read" and "limits" in state:
            send({"id": msg["id"], "result": state["limits"]})
        else:
            send({"id": msg["id"], "error": {"code": -32600,
                                             "message": "no limits"}})


if __name__ == "__main__":
    main()
