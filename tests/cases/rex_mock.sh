#!/bin/bash
# SPDX-License-Identifier: MIT
# The model of the terminal side of OSC 7577 (tests/rex_mock.py) follows the
# specification: it accepts the published reports, ignores what fails the mac
# or the time, rejects what is malformed and drops the owner's records, and
# forgets an owner that exited.
set -eu
. "$(dirname "$0")/../harness.sh"
fyai_test_setup_bare

"$PYTHON" -I - "$TESTS_DIR" <<'PY' || fail "the model of the terminal is wrong"
import base64, hashlib, sys
sys.path.insert(0, sys.argv[1])
import rex_mock

TOKEN = "dummy-token-replace-me"
NOW = 1795543200

def osc(body, token=TOKEN):
    mac = hashlib.sha256(f"{body}:{token}".encode()).hexdigest()
    return f"\x1b]7577;{body}:mac={mac}\x1b\\".encode()

def b64(*a):
    return ",".join(base64.b64encode(x.encode()).decode() for x in a)

def run(data, now=NOW, trust=(), exited=(), grace=()):
    return rex_mock.replay(data, TOKEN, now, set(trust),
                           set(exited) | set(grace), set(grace))

def chosen(r):
    return r["chosen"]["argv"] if r["chosen"] else None

# The published vectors, with their own macs.
nvim = (b"\x1b]7577;pid=74877:time=1795543200:argv=bnZpbQ==,LVM=,L2hvbWUvdXNlci8u"
        b"bG9jYWwvc3RhdGUvbnZpbS9zZXNzaW9ucy84ZjJjMWQudmlt:mac=9dbb99bfb856749a87"
        b"563839d7ce9062818d78cf25909db93f309e0cd3b1909b\x1b\\")
clear = (b"\x1b]7577;pid=74877:time=1795543200:clear=1:mac=c30603369f98fef581a409"
         b"8be889175b0c74f0641e49f8b25f4326cb38f97c93\x1b\\")
r = run(nvim)
assert chosen(r) == ["nvim", "-S", "/home/user/.local/state/nvim/sessions/8f2c1d.vim"], r
assert chosen(run(nvim + clear)) is None
# Text around a report, and a BEL terminator, are fine.
assert chosen(run(b"cat output " + nvim + b" more")) is not None

# A bad mac, or the wrong token, changes nothing: the old record stays.
bad = osc("pid=74877:time=%d:argv=%s" % (NOW, b64("evil")), token="another-token-aaaaaaaaaaaa")
r = run(nvim + bad)
assert chosen(r)[0] == "nvim" and r["log"][-1]["ignored"] == "bad mac", r
# A cut-off report is ignored.
assert chosen(run(nvim + nvim[:-30])) is not None

# The time window, and ordering per pid.
old = osc("pid=5:time=%d:argv=%s" % (NOW - 61, b64("fyai")))
assert chosen(run(old)) is None and "window" in run(old)["log"][0]["ignored"]
assert chosen(run(osc("pid=5:time=%d:argv=%s" % (NOW + 59, b64("fyai"))))) == ["fyai"]
a = osc("pid=5:time=%d:argv=%s" % (NOW, b64("fyai", "one")))
b = osc("pid=5:time=%d:argv=%s" % (NOW - 5, b64("fyai", "two")))
assert chosen(run(a + b)) == ["fyai", "one"]
# The same time is not older.
c = osc("pid=5:time=%d:argv=%s" % (NOW, b64("fyai", "three")))
assert chosen(run(a + c)) == ["fyai", "three"]

# A rejected report (after mac and time) removes the records of its owner.
for body in (
    "pid=5:time=%d:argv=%s:argv=%s" % (NOW, b64("fyai"), b64("fyai")),   # repeated key
    "pid=5:time=%d:argv=%s" % (NOW, b64("./fyai")),                      # relative program
    "pid=5:time=%d:argv=%s" % (NOW, b64("-fyai")),                       # option-like
    "pid=5:time=%d:argv=%s" % (NOW, b64("fyai", "a\nb")),                # control character
    "pid=5:time=%d:argv=%s:cwd=%s" % (NOW, b64("fyai"), b64("rel")),     # relative cwd
    "pid=5:time=%d:argv=%s:need=future" % (NOW, b64("fyai")),            # unknown need
    "pid=5:time=%d:argv=%s:clear=1" % (NOW, b64("fyai")),                # both
    "pid=5:time=%d" % NOW,                                               # neither
    "pid=5:time=%d:argv=" % NOW,                                         # empty argv
    "pid=5:time=%d:argv=%s" % (NOW, ",".join([b64("fyai")] + ["YQ=="] * 64)),  # 65 elements
    "pid=5:time=%d:argv=!!!!" % NOW,                                     # not base64
):
    r = run(a + osc(body))
    assert chosen(r) is None and "rejected" in r["log"][-1], (body, r)
# Rejecting one owner leaves another's record.
other = osc("pid=6:time=%d:argv=%s" % (NOW, b64("htop")))
assert chosen(run(other + a + osc("pid=5:time=%d:argv=%s" % (NOW, b64("./x"))))) == ["htop"]
# An unknown key is ignored.
assert chosen(run(osc("pid=5:time=%d:argv=%s:zzz=1" % (NOW, b64("fyai"))))) == ["fyai"]
# An empty argument is allowed after the program.
assert chosen(run(osc("pid=5:time=%d:argv=%s," % (NOW, b64("fyai"))))) == ["fyai", ""]

# Trust, and the owner that exited.
assert chosen(run(a, trust=["claude"])) is None and run(a, trust=["claude"])["records"]
assert chosen(run(a, trust=["fyai"])) == ["fyai", "one"]
assert chosen(run(a, exited=[5])) is None
assert chosen(run(a, grace=[5])) == ["fyai", "one"]
print("ok")
PY
pass
