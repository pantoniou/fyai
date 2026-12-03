#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# demo.py - lower a demo script for the PTY driver and retime its recording.
#
#   demo.py lower DEMO.yaml SCRIPT.yaml PAUSES.json
#   demo.py retime RAW.cast PAUSES.json OUT.cast
#
# A demo script is a PTY driver script (doc/pty-driver.md) with more steps:
#   type: TEXT     type one key at a time, each key acknowledged by the
#                  prompt row, then Enter. With `busy: true` the prompt row
#                  is the one of a running turn. A slash command is not
#                  acknowledged: the prompt row does not hold it.
#   keys: TEXT     as type, without Enter (for completion).
#   say: TEXT      as type, with no acknowledgement (another prompt).
#   pause: SECONDS hold the picture in the recording.
#
# The driver records machine time. retime gives a recording for a person:
# each typed key takes `typing` seconds, a typed line starts after `think`
# seconds, `pause` steps hold the screen, and a silence in the output is cut
# to `idle` seconds. The keys, the markers and the closing /exit are removed.
import json
import re
import sys

import yaml

TYPING = 0.06
THINK = 0.7
IDLE = 1.2
TAIL = 2.5


def lower(src, dst, pauses_path):
    doc = yaml.safe_load(open(src))
    out_steps = []
    pauses = {}
    typed = {}
    for step in doc.get("steps", []):
        if "pause" in step:
            out_steps.append({"mark": True})
            pauses[len(out_steps)] = float(step["pause"])
            continue
        key = next((k for k in ("type", "keys", "say") if k in step), None)
        if key is None:
            out_steps.append(step)
            continue
        text = str(step[key])
        ack = key != "say" and not text.startswith("/")
        first = True
        prefix = ""
        for ch in text:
            prefix += ch
            out_steps.append({"write": ch})
            typed[len(out_steps)] = "first" if first else "key"
            first = False
            if ack and not ch.isspace():
                wait = {"wait-input": prefix.strip()}
                if step.get("busy"):
                    wait["marker"] = "\u2026"
                out_steps.append(wait)
        if key != "keys":
            out_steps.append({"type": ""})
            typed[len(out_steps)] = "first" if first else "enter"
    meta = {k: v for k, v in doc.items() if k not in ("steps", "demo")}
    meta.setdefault("timeout", 120)
    meta.setdefault("wait_timeout", 30)
    meta["steps"] = out_steps
    with open(dst, "w") as f:
        json.dump(meta, f, indent=1)
    demo = doc.get("demo", {})
    with open(pauses_path, "w") as f:
        json.dump({"pauses": pauses, "typed": typed, "demo": demo}, f)


def retime(src, pauses_path, dst):
    info = json.load(open(pauses_path))
    pauses = {int(k): v for k, v in info["pauses"].items()}
    typed = {int(k): v for k, v in info["typed"].items()}
    demo = info.get("demo", {})
    typing = float(demo.get("typing", TYPING))
    think = float(demo.get("think", THINK))
    idle = float(demo.get("idle", IDLE))
    tail = float(demo.get("tail", TAIL))
    lines = open(src).read().splitlines()
    header = json.loads(lines[0])
    for k in list(header):
        if k not in ("version", "width", "height", "timestamp", "env",
                     "title"):
            del header[k]
    if "title" in demo:
        header["title"] = demo["title"]
    events = [json.loads(l) for l in lines[1:] if l.strip()]

    out = []
    clock = 0.0
    last_raw = 0.0
    step_re = re.compile(r"step (\d+):")
    for t, kind, data in events:
        gap = t - last_raw
        last_raw = t
        if kind == "m":
            m = step_re.match(data)
            n = int(m.group(1)) if m else 0
            if n in pauses:
                clock += pauses[n]
            elif typed.get(n) == "first":
                clock += think
            elif typed.get(n) in ("key", "enter"):
                clock += typing
            continue
        if kind == "i":
            # The driver writes a key of one digit as a number.
            if "/exit" in str(data):
                break
            continue
        if kind != "o":
            out.append([round(clock, 6), kind, data])
            continue
        clock += min(gap, idle)
        out.append([round(clock, 6), kind, data])
    # The last frame stays on the screen before the loop starts again.
    out.append([round(clock + tail, 6), "o", ""])
    with open(dst, "w") as f:
        f.write(json.dumps(header) + "\n")
        for e in out:
            f.write(json.dumps(e) + "\n")


def chunks(text, words=3):
    parts = re.findall(r"\S+\s*|\s+", text)
    for i in range(0, len(parts), words):
        yield "".join(parts[i:i + words])


def delta(d, finish=None):
    return {"choices": [{"index": 0, "delta": d, "finish_reason": finish}]}


def reply_step(r):
    step = {"done": True, "event_delay": float(r.get("speed", 0.03))}
    match = {"path": "/v1/chat/completions"}
    if "match" in r:
        match["last_contains"] = r["match"]
    if "role" in r:
        match["last_role"] = r["role"]
    if len(match) > 1:
        step["match"] = match
    if r.get("repeat"):
        step["repeat"] = True
    for k in ("wait_for", "delay"):
        if k in r:
            step[k] = r[k]
    sse = [delta({"role": "assistant"})]
    for c in chunks(r.get("reasoning", "")):
        sse.append(delta({"reasoning_content": c}))
    for c in chunks(r.get("text", "")):
        sse.append(delta({"content": c}))
    calls = r.get("calls", [])
    for i, call in enumerate(calls):
        (name, args), = call.items()
        sse.append(delta({"tool_calls": [{
            "index": i, "id": "call_%s_%d" % (name, i), "type": "function",
            "function": {"name": name, "arguments": json.dumps(args)}}]}))
    sse.append(delta({}, "tool_calls" if calls else "stop"))
    step["sse"] = sse
    return step


# A scenario with `replies` is the short form: each reply is the text,
# reasoning and tool calls of one model answer. Any other scenario is the
# form of the mock provider and stays as it is.
def scenario(src, dst):
    doc = yaml.safe_load(open(src))
    if "replies" in doc:
        doc = {"steps": [reply_step(r) for r in doc["replies"]]}
    with open(dst, "w") as f:
        json.dump(doc, f, indent=1)


def main():
    if len(sys.argv) == 4 and sys.argv[1] == "scenario":
        scenario(*sys.argv[2:])
    elif len(sys.argv) == 5 and sys.argv[1] == "lower":
        lower(*sys.argv[2:])
    elif len(sys.argv) == 5 and sys.argv[1] == "retime":
        retime(*sys.argv[2:])
    else:
        sys.stderr.write(__doc__ if __doc__ else "usage: see the header\n")
        sys.exit(2)


if __name__ == "__main__":
    main()
