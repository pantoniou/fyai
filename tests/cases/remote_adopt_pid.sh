#!/bin/bash
# SPDX-License-Identifier: MIT
# Verify that the server takes the pid of an adopted worker from its socket. A
# worker in a PID namespace of its own names itself by a pid that is another
# process on the host, such as 1, which the server would signal at idle and
# close. The probe names itself 1 and the server must keep the real pid.
set -eu
[ "$(uname -s)" = Linux ] || exit 77
. "$(dirname "$0")/../harness.sh"
fyai_test_setup

"$PYTHON" -I - "$FYAI_BIN" "$TEST_DIR" "$FYAI_TIMEOUT_SCALE" <<'PY'
import json, os, select, socket, subprocess, sys, time
binary, cwd, scale = sys.argv[1], sys.argv[2], int(sys.argv[3])
path = cwd + '/.fyai/unix/remote.sock'
log = open(cwd + '/server.err', 'wb')
server = subprocess.Popen([binary, 'serve'], cwd=cwd, stdout=subprocess.DEVNULL, stderr=log)

def connect():
    deadline = time.monotonic() + 20 * scale
    while True:
        s = socket.socket(socket.AF_UNIX)
        try:
            s.connect(path)
            return s
        except (FileNotFoundError, ConnectionRefusedError):
            s.close()
            assert server.poll() is None and time.monotonic() < deadline, \
                'the server did not start: ' + open(cwd + '/server.err').read()
            # The socket appears when the server is ready; there is no event to wait on.
            select.select([], [], [], 0.05)

def request(s, rid, req):
    s.sendall((json.dumps({'type': 'control_request', 'request_id': rid,
                           'request': req}) + '\n').encode())
    data = bytearray()
    deadline = time.monotonic() + 20 * scale
    while True:
        assert select.select([s], [], [], max(0, deadline - time.monotonic()))[0], 'no answer to ' + rid
        c = s.recv(1)
        assert c, 'the server closed the connection: ' + open(cwd + '/server.err').read()
        if c == b'\n':
            f = json.loads(data)
            data = bytearray()
            if f.get('type') == 'control_response' and f['response'].get('request_id') == rid:
                return f['response']
            continue
        data.extend(c)

def hello(s):
    r = request(s, 'hello', {'subtype': 'fyai_hello', 'version': 'test', 'protocol': 1,
                             'features': []})
    assert r['subtype'] == 'success', r
    r = request(s, 'project', {'subtype': 'fyai_project', 'path': cwd})
    assert r['subtype'] == 'success', r

try:
    worker = connect()
    hello(worker)
    r = request(worker, 'adopt', {'subtype': 'fyai_session_adopt', 'branch': 'probe',
                                  'pid': 1, 'busy': False, 'keep': True})
    assert r['subtype'] == 'success', r
    status = connect()
    hello(status)
    r = request(status, 'status', {'subtype': 'fyai_server_status'})
    rows = [x for x in r['response']['sessions'] if x.get('branch') == 'probe']
    assert rows, r
    assert rows[0]['pid'] == os.getpid(), 'the server keeps pid %r, not %d' % (rows[0]['pid'], os.getpid())
    err = open(cwd + '/server.err').read()
    assert 'names itself 1' in err, err
    status.close()
    worker.close()
finally:
    server.terminate()
    server.wait(timeout=20 * scale)
PY
