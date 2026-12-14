#!/bin/bash
# SPDX-License-Identifier: MIT
# Verify the fyai_attach control request: a remote client sends client-read
# image bytes to the worker, the worker attaches them to the next user message,
# and the worker rejects missing, non-base64, or non-image payloads.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start claude_sdk_image.json

cat > catalog.yaml <<CAT
models:
- name: img-chat
  modalities: [text, image]
  capabilities: []
providers:
- name: chat-prov
  root_url: $MOCK_URL
  endpoints:
  - protocol: chat_completions
    endpoint: /v1/chat/completions
  models:
  - canonical_id: img-chat
    provider_model_id: img-chat
CAT
run_fyai catalog import catalog.yaml
assert_status 0

export MOCK_KEY=test-key
"$FYAI_BIN" --set api=chat-completions --set display/stream=false \
	--set "api_url=$MOCK_URL/v1/chat/completions" --set model=chat-prov/img-chat \
	--set 'api_key={type: env, value: MOCK_KEY}' >/dev/null 2>&1 ||
	fail "configure the project"

"$PYTHON" - "$FYAI_BIN" "$TEST_DIR" "$FYAI_TIMEOUT_SCALE" <<'PY'
import base64, json, os, select, subprocess, sys
binary, cwd, scale = sys.argv[1], sys.argv[2], int(sys.argv[3])
# Minimal PNG header; fyai sniffs the media type and dimensions from IHDR.
png = (b"\x89PNG\r\n\x1a\n\x00\x00\x00\x0dIHDR\x00\x00\x04\x00\x00\x00\x03\x00"
       b"\x08\x06\x00\x00\x00")
b64 = base64.b64encode(png).decode()
log = open(cwd + '/server.err', 'wb')
r, w = os.pipe()
server = subprocess.Popen([binary, 'serve', '--token-fd', str(w)], cwd=cwd,
                          pass_fds=(w,), stdout=subprocess.DEVNULL, stderr=log)
os.close(w)
client = None
def receive(stream):
    data = bytearray()
    fd = stream.fileno()
    while True:
        assert select.select([fd], [], [], 20 * scale)[0], 'frame timeout'
        c = os.read(fd, 1)
        assert c, 'unexpected EOF: ' + open(cwd + '/server.err').read()
        if c == b'\n':
            return json.loads(data)
        data.extend(c)
def send(value):
    client.stdin.write((json.dumps(value) + '\n').encode())
    client.stdin.flush()
def request(rid, **fields):
    """Send a control request and return its response frame."""
    fields['subtype'] = 'fyai_attach'
    send({'type': 'control_request', 'request_id': rid, 'request': fields})
    while True:
        f = receive(client.stdout)
        if f['type'] == 'control_response' and f['response']['request_id'] == rid:
            return f['response']
try:
    assert select.select([r], [], [], 20 * scale)[0], 'serve did not listen'
    token = os.read(r, 65)
    os.close(r)
    tr, tw = os.pipe()
    os.write(tw, token)
    os.close(tw)
    client = subprocess.Popen([binary, '-b', 'remote/attach', 'remote', 'connect',
                               '--protocol', 'sdk', '--token-fd', str(tr)],
                              cwd=cwd, pass_fds=(tr,), stdin=subprocess.PIPE,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    os.close(tr)
    send({'type': 'control_request', 'request_id': 'init', 'request': {
        'subtype': 'initialize', 'fyai': {'model': 1}}})
    while True:
        f = receive(client.stdout)
        if f['type'] == 'control_response' and f['response']['request_id'] == 'init':
            break
    bad = request('bad', data='not base64 !!', name='x')
    assert bad['subtype'] == 'error', bad
    none = request('none', name='x')
    assert none['subtype'] == 'error', none
    text = request('text', data=base64.b64encode(b'just words').decode())
    assert text['subtype'] == 'error', text
    ok = request('ok', data=b64, name='shot')
    assert ok['subtype'] == 'success', ok
    got = ok['response']
    assert (got['media_type'], got['width'], got['height'], got['bytes'],
            got['count']) == ('image/png', 1024, 768, len(png), 1), got
    # Attach two slotted images ([image 1], [image 2]) and keep only slot 2.
    def sized(width):
        return base64.b64encode(png[:16] + width.to_bytes(4, 'big') + png[20:]).decode()
    one = request('one', data=sized(2048), name='one', slot=1)
    two = request('two', data=sized(4096), name='two', slot=2)
    assert one['subtype'] == 'success' and two['subtype'] == 'success', (one, two)
    assert two['response']['count'] == 3, two
    send({'type': 'user', 'message': {'role': 'user', 'content': 'what is this? [image 2]'}})
    while True:
        f = receive(client.stdout)
        if f['type'] == 'result':
            assert not f.get('is_error'), f
            break
finally:
    if client:
        client.terminate()
        client.communicate(timeout=10)
    server.terminate()
    server.communicate(timeout=10)
    log.close()
PY
mock_stop 1
assert_request 0 'sorted(int.from_bytes(__import__("base64").b64decode(p["image_url"]["url"].split(",", 1)[1])[16:20], "big") for m in r["body"]["messages"] if isinstance(m.get("content"), list) for p in m["content"] if isinstance(p, dict) and p.get("type") == "image_url") == [1024, 4096]'
pass
