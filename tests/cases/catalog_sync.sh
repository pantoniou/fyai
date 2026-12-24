#!/bin/bash
# SPDX-License-Identifier: MIT
# catalog sync merges what changed in the built-in catalogue into the copy of a
# branch. An export edited to hold an older copy stands for an older program.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
export OPENAI_API_KEY=test-key

run_fyai catalog sync
assert_status 0
assert_stdout_contains "uses the built-in catalogue"

# The first change copies the built-in catalogue, which nothing changed since.
run_fyai catalog set agents/sync-probe '{tools: {}}'
assert_status 0
run_fyai catalog sync
assert_status 0
assert_stdout_contains "up to date"

run_fyai export -o saved.md
assert_status 0

# Make the copy and its base old: both lack the first built-in model, both hold
# an old window of the second, and both changed the window of the third.
python3 -I - saved.md old.md > names <<'PY'
import re, sys
text = open(sys.argv[1]).read()

def models(member):
    start = text.index("  %s/models:\n" % member)
    end = text.index("  %s/providers:\n" % member)
    head, *items = re.split(r"(?m)^(?=  - name: )", text[start:end])
    return start, end, head, items

names = []
for member, third in (("catalog", "7"), ("catalog_base", "8")):
    start, end, head, items = models(member)
    picked = [i for i, m in enumerate(items) if "context_window:" in m][:3]
    names = [items[i].split("\n")[0].split(": ", 1)[1] for i in picked]
    for i, window in zip(picked[1:], ("9", third)):
        items[i] = re.sub(r"context_window: \d+",
                          "context_window: " + window, items[i])
    del items[picked[0]]
    text = text[:start] + head + "".join(items) + text[end:]
open(sys.argv[2], "w").write(text)
print("\n".join(names))
PY
{ read -r added; read -r upstream; read -r both; } < names

export HOME="$TEST_DIR/home2"
mkdir -p "$HOME" "$TEST_DIR/second"
cd "$TEST_DIR/second"
run_fyai init
assert_status 0
run_fyai import -i ../old.md
assert_status 0
run_fyai catalog get "models/$added"
assert_status_nonzero

# A session says that there is something to take.
pty_run "$TEST_DIR/pty.out" "$FYAI_BIN" --theme dark -i <<'PTY'
steps:
  - wait: the built-in catalogue changed
    timeout: session
PTY

run_fyai catalog sync
assert_status 0
assert_stdout_contains "synced; 1 new models, 0 new providers"
assert_stderr_contains "models/$both/context_window"

run_fyai catalog get "models/$added"
assert_status 0
# Their change is taken; where both changed, the branch wins.
run_fyai catalog get "models/$upstream/context_window"
assert_status 0
[ "$(cat "$TEST_DIR/stdout")" != 9 ] || fail "the upstream change was not taken"
run_fyai catalog get "models/$both/context_window"
assert_status 0
assert_stdout_contains "7"
run_fyai catalog get agents/sync-probe
assert_status 0

run_fyai catalog sync
assert_status 0
assert_stdout_contains "up to date"

# A reset drops the copy and its base.
run_fyai catalog reset
assert_status 0
run_fyai catalog sync
assert_status 0
assert_stdout_contains "uses the built-in catalogue"
pass
