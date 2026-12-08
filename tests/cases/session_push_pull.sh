#!/bin/bash
# SPDX-License-Identifier: MIT
# Verify /session push and /session pull in a session that runs in a view: push
# applies the changes of the session to the project, and a dry run writes nothing; pull
# replaces the view with the project as it is, refuses while the session holds what
# the project does not, and starts the session again on the fresh view.
set -eu
[ "$(uname -s)" = Linux ] || exit 77
. "$(dirname "$0")/../harness.sh"

FYAI_TMPDIR_BASE="$(dirname "$FYAI_BIN")"
fyai_test_setup
unshare -Urnm true 2>/dev/null || exit 77
# The scratch directory of a view must lie outside the project.
fyai_test_scratch

# Exercise root directory mutations under the lockdown tool policy in a view.
"$PYTHON" - "$SCENARIOS_DIR/session_isolated.json" "$TEST_DIR/root-mutations.json" <<'PY'
import json, sys
with open(sys.argv[1]) as source:
    scenario = json.load(source)
call = scenario["steps"][0]["response"]["choices"][0]["message"]["tool_calls"][0]
call["function"]["arguments"] = json.dumps({"command":
    "set -e; printf changed > file; printf new > added; "
    "mkdir rootdir; mv added rootdir/added; mv rootdir/added added; "
    "rmdir rootdir; touch removed; rm removed; "
    "scratch=$(mktemp); rm \"$scratch\"; "
    "test ! -e .fyai; if env | grep -q '^FYAI_VIEW'; then exit 1; fi; "
    "for fd in /proc/[0-9]*/fd/*; do "
    "if [ -e \"$fd/arena-0.bin\" ]; then exit 1; fi; done; "
    "awk '$1 ~ /^Cap(Eff|Prm|Bnd|Inh|Amb):$/ && $2 != \"0000000000000000\" {exit 1}' /proc/self/status; "
    "echo root-mutation-ok"})
with open(sys.argv[2], "w") as target:
    json.dump(scenario, target)
PY

# The files of the case itself are in the project: they are not what it is about.
IGNORE='view/ignore=["home","tmp","port","served","mock.log","requests.jsonl","pty.out","stdout","stderr","out","err","config.yaml","diff"]'

reset_project() {
	printf baseline > file
	rm -f added
}

# One session on a branch of its own, $BRANCH: the first prompt edits the files,
# then the steps on standard input run on what the screen shows. A branch that an
# earlier session used replays its text, which would satisfy a wait that is
# about this session.
SESSIONS=0
session() {
	local driver=0 steps

	steps="$(cat)"
	SESSIONS=$((SESSIONS + 1))
	BRANCH="lock-$SESSIONS"
	"$FYAI_BIN" branch create "$BRANCH" >/dev/null 2>&1 || fail 'no branch'
	{
	    cat <<'PTY'
timeout: 60
steps:
  - type: edit the files
  - wait-frame: Session edit done.
    timeout: session
  - wait-screen: "\u276f"
    timeout: session
PTY
	    printf '%s\n' "$steps"
	} | pty_run "$TEST_DIR/pty.out" \
	    "$FYAI_BIN" -b "$BRANCH" -k test-key --set view/isolate_session=true --set view/apply_on_exit=false --set sandbox_profile=lockdown --set "$IGNORE" \
	    --set display/stream=false --set tools=true --set api=chat-completions \
	    --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model \
	    --set display/command_output=transcript -i || driver=$?
	if [ "$driver" -ne 0 ]; then
		tail -c 3000 "$TEST_DIR/pty.out" >&2
		fail "the session did not finish"
	fi
	"$PYTHON" - "$TEST_DIR/requests.jsonl" <<'PY'
import json, sys
with open(sys.argv[1]) as source:
    requests = [json.loads(line) for line in source]
outputs = [message["content"] for request in requests
           for message in request["body"]["messages"] if message["role"] == "tool"]
assert any("root-mutation-ok\n" in output for output in outputs), outputs
PY
}

# A dry run reports and writes nothing.
reset_project
mock_start "$TEST_DIR/root-mutations.json"
session <<'PTY'
  - type: "/session push --dry-run"
  - wait-screen: would
  - type: "/exit"
PTY
[ "$(cat file)" = baseline ] || fail 'a dry run changed the project'
[ ! -e added ] || fail 'a dry run added a file'
mock_stop 2

# push writes the changes of the session into the project, while the session runs.
reset_project
mock_start "$TEST_DIR/root-mutations.json"
session <<'PTY'
  - type: "/session push"
  - wait-screen: applied
  - type: "/exit"
PTY
[ "$(cat file)" = changed ] || fail 'push did not write the file'
[ "$(cat added)" = new ] || fail 'push did not write the added file'
mock_stop 2

# pull refuses while the session holds what the project does not.
reset_project
mock_start "$TEST_DIR/root-mutations.json"
session <<'PTY'
  - type: "/session pull"
  - wait-screen: would be dropped
  - type: "/exit"
PTY
[ "$(cat file)" = baseline ] || fail 'a refused pull changed the project'
mock_stop 2

# After a push nothing is left to drop: pull replaces the view and starts the session
# again, and the new view holds no change against the project that now has them.
reset_project
mock_start "$TEST_DIR/root-mutations.json"
session <<'PTY'
  - type: "/session push"
  - wait-screen: applied
  - type: "/session pull"
  - wait-screen: starts again
  # The session ends and a new one starts. A key typed before its UI is open,
  # which says so by taking the keyboard protocol, goes to no session.
  - wait-count: "\e[>1u"
    more: 1
  - type: "/exit"
PTY
[ "$(cat file)" = changed ] || fail 'push did not write the file'
run_fyai -b "$BRANCH" view diff session --stat
assert_status 0
assert_stdout_not_contains 'modified'
assert_stdout_not_contains 'added'
mock_stop 2

# --discard drops what the session holds, and the project stays as it was.
reset_project
mock_start "$TEST_DIR/root-mutations.json"
session <<'PTY'
  - type: "/session pull --discard"
  - wait-screen: starts again
  # The session ends and a new one starts. A key typed before its UI is open,
  # which says so by taking the keyboard protocol, goes to no session.
  - wait-count: "\e[>1u"
    more: 1
  - type: "/exit"
PTY
[ "$(cat file)" = baseline ] || fail 'pull --discard changed the project'
run_fyai -b "$BRANCH" view diff session --stat
assert_status 0
assert_stdout_not_contains 'modified'
mock_stop 2

# Overlayfs can leave an inaccessible internal work directory after whiteouts.
for work in .fyai/views/*/work/work; do
	[ ! -d "$work" ] || chmod u+rwx "$work"
done

pass
