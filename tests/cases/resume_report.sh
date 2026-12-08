#!/bin/bash
# SPDX-License-Identifier: MIT
# A terminal that offers OSC 7577 puts a token in the environment of the first
# process. The interactive session reports `fyai resume BRANCH` once its branch
# is stored, and removes the record when the user leaves. Without a token it
# writes nothing.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start chat_stream.json

TOKEN=rex-test-token-0123456789abcdef

# session NAME [TOKEN]: one turn on branch rr-NAME, then the driver's /exit.
# The token goes to the program only: the driver is fyai too, and takes it out
# of its own environment.
session() {
	local name="$1" env=()

	[ -z "${2:-}" ] || env=(--env "OSC7577_TOKEN=$2")
	shift 2 || shift
	# SESSION_ENV: more variables for the program, as NAME=VALUE words.
	for e in ${SESSION_ENV:-}; do env+=(--env "$e"); done
	env -u FYAI_TRACE -u FYAI_TRACE_LEVEL "$FYAI_BIN" __pty-driver \
		${env[@]+"${env[@]}"} "$TEST_DIR/script-$name" \
		"$TEST_DIR/$name.out" \
		"$FYAI_BIN" -b "rr-$name" -k test-key --theme dark \
		--set display/markdown=true --set display/stream=true \
		--set display/screen=primary --set api=chat-completions \
		--set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i "$@"
}

for n in reporting plain off isolated live attach busy; do
	cat > "$TEST_DIR/script-$n" <<'PTY'
steps:
  - type: stream please
  - wait: Streaming hello from the mock.
    timeout: session
PTY
done

# replay NAME: what a terminal that follows the protocol resumes after the
# output of NAME. The model is tests/rex_mock.py.
replay() {
	"$PYTHON" -I "$TESTS_DIR/rex_mock.py" "$TEST_DIR/$1.out" \
		--token "$TOKEN" --trust fyai
}

# chosen NAME FIELD: a field of the chosen record: argv (one per line), cwd,
# or "none" when nothing would resume.
chosen() {
	replay "$1" | "$PYTHON" -I -c '
import json, sys
c = json.load(sys.stdin)["chosen"]
f = sys.argv[1]
if not c:
    print("none")
elif f == "argv":
    print("\n".join(c["argv"]))
else:
    print(c.get(f, ""))' "$2"
}

# The terminal never saw the token.
no_token_shown() {
	! grep -a -q "$TOKEN" "$TEST_DIR/$1.out"
}

for n in reporting plain off isolated live attach busy; do
	cat > "$TEST_DIR/script-$n" <<'PTY'
steps:
  - type: stream please
  - wait: Streaming hello from the mock.
    timeout: session
PTY
done

# check NAME EXPECT: the reports in the output of NAME. EXPECT is "none", or
# "resume" for a verified command on branch rr-NAME that ends with a clear.
check() {
	"$PYTHON" -I - "$TEST_DIR/$1.out" "$1" "$2" "$TOKEN" "$PWD" <<'PY'
import base64, hashlib, re, sys

path, name, expect, token, cwd = sys.argv[1:]
data = open(path, "rb").read().decode("utf-8", "replace")
bodies = re.findall(r"\x1b\]7577;([^\x1b\x07]*)(?:\x1b\\|\x07)", data)
if expect == "none":
    sys.exit("report without a token" if bodies else 0)
if not bodies:
    sys.exit("no report")
last = None
for body in bodies:
    head, _, mac = body.rpartition(":mac=")
    want = hashlib.sha256(f"{head}:{token}".encode()).hexdigest()
    if mac != want:
        sys.exit(f"bad mac in {body}")
    kv = dict(p.split("=", 1) for p in head.split(":"))
    last = kv
    if "argv" in kv:
        argv = [base64.b64decode(a).decode() for a in kv["argv"].split(",")]
        if argv[1:] != ["resume", f"rr-{name}"] or not argv[0].startswith("/"):
            sys.exit(f"wrong command {argv}")
        if "cwd" in kv and not base64.b64decode(kv["cwd"]).decode().startswith("/"):
            sys.exit("relative cwd")
if "clear" not in last:
    sys.exit("the last report is not a clear")
if token in data:
    sys.exit("the token reached the terminal")
PY
}

session reporting "$TOKEN" || fail "the session with a token failed"
# The user left: the record is gone.
[ "$(chosen reporting argv)" = none ] || fail "a quit session still resumes"
no_token_shown reporting || fail "the token reached the terminal"

mock_start chat_stream.json
session plain || fail "the session without a token failed"
! grep -a -q $'\033]7577' "$TEST_DIR/plain.out" || fail "a session without a token reported"

# display/resume_report=off keeps the token and reports nothing.
mock_start chat_stream.json
session off "$TOKEN" --set display/resume_report=off || fail "the session with the report off failed"
! grep -a -q $'\033]7577' "$TEST_DIR/off.out" || fail "display/resume_report=off reported"
no_token_shown off || fail "the token reached the terminal"

# With the credential transport the worker makes the requests and the client
# keeps the terminal: it still reports.
case "$(uname -s)" in
Linux)
	mock_start chat_stream.json
	cat > "$TEST_DIR/script-isolated" <<'PTY'
exit: {send: false}
steps:
  - type: stream please
  - wait: Streaming hello from the mock.
    timeout: session
  - wait-screen: "isolated level-b"
  - signal: HUP
PTY
	SESSION_ENV=FYAI_TRANSPORT_ISOLATION=level-b session isolated "$TOKEN" ||
		fail "the isolated session failed"
	[ "$(chosen isolated argv | sed -n 2,3p | tr '\n' ' ')" = "resume rr-isolated " ] ||
		fail "an isolated session does not report: $(chosen isolated argv)"
	no_token_shown isolated || fail "the token reached the terminal"
	;;
esac

# /resume of a session that is live at a server replaces the client by another
# one (an exec) in the same terminal. The token goes to the next image, which
# reports the session it joined.
mock_start chat_stream.json
cat > "$TEST_DIR/script-live" <<'PTY'
exit: {send: false}
steps:
  - type: stream please
  - wait: Streaming hello from the mock.
    timeout: session
  - type: /background
  - wait: "is parked at a server"
    timeout: session
PTY
session live "$TOKEN" || fail "the session to leave at the server failed"
cat > "$TEST_DIR/script-attach" <<'PTY'
exit: {send: false}
steps:
  - type: /resume rr-live
  - wait-screen: "rr-live ·"
    timeout: session
  - signal: HUP
PTY
session attach "$TOKEN" || fail "the attach to the live session failed"
[ "$(chosen attach argv | sed -n 2,3p | tr '\n' ' ')" = "resume rr-live " ] ||
	fail "the attached client does not report: $(chosen attach argv)"
no_token_shown attach || fail "the token reached the terminal"
log=.fyai/logs/serve.log
pid="$(sed -n 's/.*serve\[\([0-9]*\)\]: serving.*/\1/p' "$log" | head -1)"
"$FYAI_BIN" serve stop >/dev/null 2>&1 || fail "serve stop failed"
"$PYTHON" "$TESTS_DIR/wait_exit.py" "$pid" "$((20 * FYAI_TIMEOUT_SCALE))" ||
	fail "the server did not stop"

# /resume of another session while a tool runs leaves the busy one at the
# server and replaces the client by a new one (an exec) in the same terminal.
# The token goes to the next image, which reports the session it joined.
mock_start background_tool.json
"$FYAI_BIN" branch new rr-next >/dev/null 2>&1 || fail "no branch rr-next"
mkfifo tool.fifo
cat > "$TEST_DIR/script-busy" <<'PTY'
exit: {send: false}
steps:
  - type: Run the held tool
  - wait-screen: "tool.fifo"
    timeout: session
  - type: /resume rr-next
  - wait: "continues in the background"
    timeout: session
  - wait-gone: "tool.fifo"
  - wait-count: "\x1b[>1u"
    more: 1
    timeout: session
  - type: /branch show
  - wait-screen: "rr-next"
    timeout: session
  - signal: HUP
PTY
session busy "$TOKEN" --set tools=true --set display/stream=false || fail "the session that left a busy one failed"
[ "$(chosen busy argv | sed -n 2,3p | tr '\n' ' ')" = "resume rr-next " ] ||
	fail "the client after the exec does not report: $(chosen busy argv)"
no_token_shown busy || fail "the token reached the terminal"
# Let the tool end, so the server can stop with the turn.
exec 9<>tool.fifo
exec 9>&-
"$FYAI_BIN" serve stop >/dev/null 2>&1 || true

# The terminal ends (SIGHUP): nothing removes the record.
mock_start chat_stream.json
cat > "$TEST_DIR/script-hangup" <<'PTY'
exit: {send: false}
steps:
  - type: stream please
  - wait: Streaming hello from the mock.
    timeout: session
  - wait-screen: "rr-hangup"
  - signal: HUP
PTY
session hangup "$TOKEN" || fail "the session that was hung up failed"
[ "$(chosen hangup argv | sed -n 2,3p | tr '\n' ' ')" = "resume rr-hangup " ] ||
	fail "a hung up session does not resume: $(chosen hangup argv)"
[ "$(chosen hangup cwd)" = "$(pwd -P)" ] || fail "the record has the wrong directory"
no_token_shown hangup || fail "the token reached the terminal"

# A branch switch reports the new branch; /clear and /reset stay on the branch,
# so the command is the same.
mock_start chat_stream.json
cat > "$TEST_DIR/script-switch" <<'PTY'
exit: {send: false}
steps:
  - type: stream please
  - wait: Streaming hello from the mock.
    timeout: session
  - type: /clear
  - type: /branch new rr-other
  - wait-screen: "rr-other"
  - type: /branch rr-other
  - wait-screen: "rr-other ·"
    timeout: session
  - signal: HUP
PTY
session switch "$TOKEN" || fail "the session that switched branch failed"
[ "$(chosen switch argv | sed -n 2,3p | tr '\n' ' ')" = "resume rr-other " ] ||
	fail "a branch switch is not reported: $(chosen switch argv)"

# /background leaves the terminal on purpose: the record is removed.
mock_start chat_stream.json
cat > "$TEST_DIR/script-background" <<'PTY'
exit: {send: false}
steps:
  - type: stream please
  - wait: Streaming hello from the mock.
    timeout: session
  - type: /background
  - wait: "is parked at a server"
    timeout: session
PTY
session background "$TOKEN" || fail "the backgrounded session failed"
[ "$(chosen background argv)" = none ] ||
	fail "a backgrounded session still resumes: $(chosen background argv)"
# The session runs on at the server; stop it.
log=.fyai/logs/serve.log
pid="$(sed -n 's/.*serve\[\([0-9]*\)\]: serving.*/\1/p' "$log" | head -1)"
"$FYAI_BIN" serve stop >/dev/null 2>&1 || fail "serve stop failed"
"$PYTHON" "$TESTS_DIR/wait_exit.py" "$pid" "$((20 * FYAI_TIMEOUT_SCALE))" ||
	fail "the server did not stop"

# The terminal restarts and runs the saved command in the saved directory, in
# a terminal with a new token. The conversation is back, and the session
# reports again.
cat > "$TEST_DIR/script-restored" <<'PTY'
exit: {send: false}
steps:
  - wait-screen: "Streaming hello from the mock."
    timeout: session
  - wait-screen: "rr-hangup"
  - signal: HUP
PTY
# The bash of macOS (3.2) has no mapfile.
saved=()
while IFS= read -r arg; do saved+=("$arg"); done < <(chosen hangup argv)
(cd "$(chosen hangup cwd)" &&
	env -u FYAI_TRACE -u FYAI_TRACE_LEVEL "$FYAI_BIN" __pty-driver \
		--env "OSC7577_TOKEN=$TOKEN" "$TEST_DIR/script-restored" \
		"$TEST_DIR/restored.out" "${saved[@]}") ||
	fail "the saved command did not bring the session back"
[ "$(chosen restored argv | sed -n 2,3p | tr '\n' ' ')" = "resume rr-hangup " ] ||
	fail "the restored session does not report again"

pass
