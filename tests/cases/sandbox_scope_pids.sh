#!/bin/bash
# SPDX-License-Identifier: MIT
# Verify that the orphan tracker reads a long children list whole. A tool call
# leaves more children than one buffer names, placed so that a list cut at 1023
# bytes ends inside a pid whose first digits are the pid of a bystander. The
# bystander is not a process of the tool: fyai must not name it or stop it.
# The case owns a private PID namespace, so it can choose the pids.
set -eu
[ "$(uname -s)" = Linux ] || exit 77
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
unshare -Urpf --mount-proc sh -c 'echo 40000 >/proc/sys/kernel/ns_last_pid' 2>/dev/null || exit 77

cat >"$TEST_DIR/probe.py" <<'PYEOF'
import http.server
import json
import os
import signal
import subprocess
import sys
import threading

BYSTANDER = 40014


def next_pid(pid):
    with open('/proc/sys/kernel/ns_last_pid', 'w') as f:
        f.write(str(pid - 1))


def leave(count):
    """The tool command: leave exited orphans to the tool child."""
    reaper = os.getppid()
    with open(f'/proc/{reaper}/task/{reaper}/children') as f:
        kids = f.read().split()
    base = sum(len(k) + 1 for k in kids if int(k) != os.getpid())
    # Short pids first, so that the 1023rd byte is the fifth digit of 40014x.
    short = next(k for k in range(7) if (1023 - base - 5 * k) % 7 == 5)
    middle = os.fork()
    if not middle:
        for i in range(short + count):
            if i == 0 and short:
                next_pid(1000)
            if i == short:
                next_pid(400000)
            if not os.fork():
                os._exit(0)
        os._exit(0)
    os.waitpid(middle, 0)
    print('orphans-left')


results = []
replies = []


class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        results.extend(m['content'] for m in body['messages'] if m.get('role') == 'tool')
        message = replies.pop(0)
        out = json.dumps({'id': 'x', 'object': 'chat.completion', 'created': 0, 'model': 'm',
                          'choices': [{'index': 0, 'message': message,
                                       'finish_reason': 'tool_calls' if replies else 'stop'}]}).encode()
        self.send_response(200)
        self.send_header('Content-Type', 'application/json')
        self.send_header('Content-Length', str(len(out)))
        self.end_headers()
        self.wfile.write(out)


def main(fyai):
    assert os.getpid() == 1, 'not in a private PID namespace'
    ready, told = os.pipe()
    next_pid(BYSTANDER)
    bystander = os.fork()
    if not bystander:
        os.setsid()
        signal.pthread_sigmask(signal.SIG_BLOCK, {signal.SIGTERM})
        os.write(told, b'r')
        signal.sigwaitinfo({signal.SIGTERM})
        os._exit(1)
    os.read(ready, 1)
    assert bystander == BYSTANDER, f'bystander got pid {bystander}'
    next_pid(500)

    command = f'exec {sys.executable} -I {os.path.abspath(__file__)} leave 200'
    call = {'id': 't1', 'type': 'function',
            'function': {'name': 'shell', 'arguments': json.dumps({'command': command})}}
    replies.extend([{'role': 'assistant', 'content': None, 'tool_calls': [call]},
                    {'role': 'assistant', 'content': 'done.'}])
    server = http.server.HTTPServer(('127.0.0.1', 0), Model)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    run = subprocess.run(
        [fyai, '-k', 'test-key', '--set', 'api=chat-completions', '--set', 'display/stream=false',
         '--set', 'tools=true', '--set', 'sandbox_profile=none',
         '--set', f'api_url=http://127.0.0.1:{server.server_port}/v1/chat/completions',
         '-m', 'mock-model', '--new', 'go'],
        stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=120)
    if run.returncode:
        sys.exit(f'fyai failed: {run.stderr[-2000:]}')
    text = '\n'.join(results)
    if 'orphans-left' not in text:
        sys.exit(f'the tool did not leave its orphans: {text!r}')
    if os.waitpid(bystander, os.WNOHANG)[0]:
        sys.exit('fyai stopped a process that was not of the tool')
    if 'still running' in text:
        sys.exit(f'fyai named a process that was not of the tool: {text!r}')


if sys.argv[1] == 'leave':
    leave(int(sys.argv[2]))
else:
    main(sys.argv[1])
PYEOF

rc=0
unshare -Urpf --mount-proc --kill-child "$PYTHON" -I "$TEST_DIR/probe.py" "$FYAI_BIN" \
	>"$TEST_DIR/probe.out" 2>&1 || rc=$?
[ "$rc" -eq 0 ] || fail "$(tail -n 5 "$TEST_DIR/probe.out")"

pass
