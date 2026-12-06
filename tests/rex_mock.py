#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""A model of the terminal side of the Program Resume Protocol (OSC 7577).

It replays the bytes a program wrote to a terminal and says what a terminal
that follows the specification would resume. It is not a terminal: the PTY
driver plays that. Run it with `python3 -I`.

    rex_mock.py OUTPUT --token TOKEN [--now SECONDS] [--trust PROGRAM]...
                [--exited PID]... [--grace-exited PID]...

It prints one JSON document: the accepted records, the chosen one, and a log
line for each report that was ignored or rejected, with the reason.

Rules modelled (see the specification):
  - the mac is checked first, then the time (60 s window, and not older than
    the last accepted report of the same pid); a report that fails either is
    ignored and changes nothing;
  - after those checks a malformed report is rejected, and the rejection
    removes every record of its owner;
  - `clear` removes the records of its owner;
  - unknown keys are ignored unless `need` names them;
  - a record of an owner that exited is dropped, unless it exited within the
    grace period (--grace-exited) because the terminal ended just after it;
  - at most 8 records are kept; the chosen one is the newest trusted one.
"""
import argparse
import base64
import binascii
import hashlib
import json
import re
import sys
import time

MAX_BYTES = 2048
MAX_ARGV = 64
WINDOW = 60
MAX_RECORDS = 8
KEY = re.compile(r"^[a-z]+$")
VALUE = re.compile(r"^[A-Za-z0-9_.,+/=-]*$")
HEX = re.compile(r"^[0-9a-f]{64}$")
OSC = re.compile(rb"\x1b\]7577;([^\x1b\x07]*)(\x1b\\|\x07)")
KNOWN = {"pid", "time", "argv", "cwd", "clear", "need", "mac"}


class Reject(Exception):
    pass


def text(value):
    """Decode base64 of UTF-8 with no control character."""
    pad = (-len(value)) % 4
    if "=" in value and pad:
        raise Reject("wrong padding")
    try:
        raw = base64.b64decode(value + "=" * pad, validate=True)
        out = raw.decode("utf-8")
    except (binascii.Error, UnicodeDecodeError):
        raise Reject("not base64 of UTF-8")
    for ch in out:
        if ord(ch) < 0x20 or 0x7F <= ord(ch) <= 0x9F:
            raise Reject("control character")
    return out


def program_ok(p):
    if not p:
        return False
    if p.startswith("/"):
        return True
    return not (p.startswith("-") or "/" in p or "\\" in p or
                re.match(r"^[A-Za-z]:", p))


def parse(body):
    """The pairs of a body, strictly. Raises Reject."""
    head, sep, mac = body.rpartition(":mac=")
    if not sep or not HEX.match(mac):
        raise Reject("mac is not last or not hex")
    pairs = {}
    for item in head.split(":"):
        key, eq, value = item.partition("=")
        if not eq or not KEY.match(key) or not VALUE.match(value):
            raise Reject(f"malformed pair {item!r}")
        if key in pairs or key == "mac":
            raise Reject(f"repeated key {key}")
        pairs[key] = value
    return head, mac, pairs


def validate(pairs):
    """The record a verified report makes. Raises Reject."""
    for k in ("pid", "time"):
        if k not in pairs or not re.match(r"^[1-9][0-9]*$", pairs[k]):
            raise Reject(f"missing or bad {k}")
    need = [n for n in pairs.get("need", "").split(",") if n]
    if any(n not in KNOWN for n in need):
        raise Reject("needs a key this terminal lacks")
    has_argv, has_clear = "argv" in pairs, "clear" in pairs
    if has_argv == has_clear:
        raise Reject("exactly one of argv and clear")
    rec = {"pid": int(pairs["pid"]), "time": int(pairs["time"])}
    if has_clear:
        if pairs["clear"] != "1":
            raise Reject("clear is not 1")
        rec["clear"] = True
        return rec
    elems = pairs["argv"].split(",")
    if len(elems) > MAX_ARGV:
        raise Reject("too many argv elements")
    argv = [text(e) for e in elems]
    if not program_ok(argv[0]):
        raise Reject("the program is not a bare name or absolute path")
    rec["argv"] = argv
    if "cwd" in pairs:
        cwd = text(pairs["cwd"])
        if not cwd.startswith("/"):
            raise Reject("cwd is not absolute")
        rec["cwd"] = cwd
    return rec


def replay(data, token, now, trust, exited, grace):
    records, last, log = [], {}, []

    def drop(pid):
        records[:] = [r for r in records if r["pid"] != pid]

    for m in OSC.finditer(data):
        raw = m.group(0)
        if len(raw) > MAX_BYTES:
            log.append({"ignored": "longer than the parser holds"})
            continue
        try:
            body = m.group(1).decode("ascii")
        except UnicodeDecodeError:
            log.append({"ignored": "not ASCII"})
            continue
        head, sep, mac = body.rpartition(":mac=")
        want = hashlib.sha256(f"{head}:{token}".encode()).hexdigest()
        if not sep or mac != want:
            log.append({"ignored": "bad mac"})
            continue
        t = re.search(r"(?:^|:)time=([1-9][0-9]*)(?::|$)", head)
        if not t or abs(int(t.group(1)) - now) > WINDOW:
            log.append({"ignored": "time outside the window"})
            continue
        pid_m = re.search(r"(?:^|:)pid=([1-9][0-9]*)(?::|$)", head)
        pid = int(pid_m.group(1)) if pid_m else None
        if pid is not None and int(t.group(1)) < last.get(pid, 0):
            log.append({"ignored": "older than the last report", "pid": pid})
            continue
        try:
            _, _, pairs = parse(body)
            rec = validate(pairs)
        except Reject as why:
            if pid is not None:
                drop(pid)
            log.append({"rejected": str(why), "pid": pid})
            continue
        last[rec["pid"]] = rec["time"]
        drop(rec["pid"])
        if rec.get("clear"):
            log.append({"cleared": rec["pid"]})
            continue
        records.append(rec)
        del records[:-MAX_RECORDS]
        log.append({"accepted": rec["pid"]})

    # The owner that exited on its own leaves no record, unless the terminal
    # ended just after it.
    records[:] = [r for r in records
                  if r["pid"] not in exited or r["pid"] in grace]
    for r in records:
        r["trusted"] = (not trust) or \
            r["argv"][0].rsplit("/", 1)[-1] in trust
    chosen = next((r for r in reversed(records) if r["trusted"]), None)
    return {"records": records, "chosen": chosen, "log": log}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("output")
    ap.add_argument("--token", required=True)
    ap.add_argument("--now", type=int, default=None)
    ap.add_argument("--trust", action="append", default=[])
    ap.add_argument("--exited", action="append", type=int, default=[])
    ap.add_argument("--grace-exited", action="append", type=int, default=[])
    a = ap.parse_args()
    with open(a.output, "rb") as f:
        data = f.read()
    now = a.now if a.now is not None else int(time.time())
    out = replay(data, a.token, now, set(a.trust), set(a.exited) | set(a.grace_exited),
                 set(a.grace_exited))
    json.dump(out, sys.stdout, indent=1)
    sys.stdout.write("\n")


if __name__ == "__main__":
    main()
