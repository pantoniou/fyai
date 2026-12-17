#!/bin/bash
# SPDX-License-Identifier: MIT
# Verify the composition of sandbox profiles from layers: the built-in profiles
# consist of layers, a profile's own keys replace those of its layers, the
# layers of `sandbox_layer` go over the selected profile, and a layer widens or
# narrows paths and ports in order.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup

# show_with YAML PROFILE: the policy of PROFILE under a configuration file,
# which does not change the stored configuration.
show_with() {
	printf '%s\n' "$1" >"$TEST_DIR/layers.yaml"
	run_fyai --config "$TEST_DIR/layers.yaml" sandbox policy "$2"
}

# The built-in dev consists of layers, in order, and comes out as it always did.
run_fyai sandbox policy dev
assert_status 0
grep -A6 '^layers:' "$TEST_DIR/stdout" | tr -d ' \n' >"$TEST_DIR/names"
[ "$(cat "$TEST_DIR/names")" = 'layers:-runtime-scratch-secrets-toolchains-offline-registries' ] ||
	fail "dev layers: $(cat "$TEST_DIR/names")"
assert_stdout_contains '~/.ssh'
assert_stdout_contains '~/.cargo/bin'
assert_stdout_contains '9418'
assert_stdout_contains 'target: /tmp'
assert_stdout_contains 'target: /run'

# `sandbox show` gives one row for each step of the stack, numbered in order.
run_fyai sandbox show dev --output json
assert_status 0
for row in '| 1 | runtime | dev | private `/var/run` `/run`; reveal `/etc/resolv.conf` |' \
	   '| 2 | scratch | dev | private `/tmp` `/var/tmp` `/dev/shm` |' \
	   '| 5 | offline | dev | tcp none; udp none |' \
	   '| 6 | registries | dev | tcp +80 +443 +9418; udp +53 |' \
	   '| 7 | *(own keys)* | dev |'; do
	grep -qF -- "$row" "$TEST_DIR/stdout" || fail "sandbox show: no row $row"
done

# Lockdown keeps its closed network, binds included.
run_fyai sandbox policy lockdown
assert_status 0
assert_stdout_contains 'bind_ports: []'
assert_stdout_not_contains '9418'

# `sandbox layers` lists the layers and marks those of the profile.
run_fyai sandbox layers --output json
assert_status 0
assert_stdout_contains '"layer": "registries"'
assert_stdout_contains '"use": "profile"'
assert_stdout_contains '"layer": "ssh"'

# The profile's own keys replace those of its layers: no mounts means no covers.
show_with 'sandbox_profiles: {dev: {extends: dev, mounts: []}}' dev
assert_status 0
assert_stdout_contains 'mounts: []'

# A layer of the session adds a port to a restricted protocol.
show_with 'sandbox_layer: [ssh]' dev
assert_status 0
assert_stdout_contains '- 22'
assert_stdout_contains '- 443'

# It adds ports to lockdown, whose binds stay closed.
show_with 'sandbox_layer: [registries]' lockdown
assert_status 0
assert_stdout_contains '- 443'
assert_stdout_contains 'bind_ports: []'

# `drop` removes a port; `only` sets the list.
show_with 'sandbox_layers: {no80: {network: {tcp: {drop: [80]}}}}
sandbox_layer: [no80]' dev
assert_status 0
assert_stdout_not_contains '- 80'
assert_stdout_contains '- 443'
show_with 'sandbox_layers: {web: {network: {tcp: {only: [8080]}}}}
sandbox_layer: [web]' dev
assert_status 0
assert_stdout_contains '- 8080'
assert_stdout_not_contains '- 443'

# A layer that lists ports leaves an open protocol open.
show_with 'sandbox_profiles: {open: {description: open}}
sandbox_layer: [ssh]' open
assert_status 0
assert_stdout_not_contains 'tcp:'

# An allow lifts a deny of the same path; a deny of a directory above stays.
show_with 'sandbox_layers: {gh: {allow: [~/.config/gh, ~/.ssh/known_hosts]}}
sandbox_layer: [gh]' dev
assert_status 0
awk '/^deny:/{d=1;next} /^[a-z]/{d=0} d' "$TEST_DIR/stdout" >"$TEST_DIR/deny"
grep -q 'config/gh' "$TEST_DIR/deny" && fail 'the deny of ~/.config/gh stayed'
grep -q '~/.ssh$' "$TEST_DIR/deny" || fail 'a layer lifted the deny of ~/.ssh'
assert_stderr_contains "below the denied '~/.ssh'"

# A deny drops the allows of its path and below.
show_with 'sandbox_layers: {nocargo: {deny: [~/.cargo]}}
sandbox_layer: [nocargo]' dev
assert_status 0
assert_stdout_not_contains '~/.cargo/bin'
assert_stdout_not_contains '~/.cargo/registry'

# Later layers win: the second lifts what the first denied.
show_with 'sandbox_layers: {a: {deny: [extra]}, b: {allow: [extra]}}
sandbox_layer: [a, b]' dev
assert_status 0
awk '/^deny:/{d=1;next} /^[a-z]/{d=0} d' "$TEST_DIR/stdout" >"$TEST_DIR/deny"
grep -q 'extra' "$TEST_DIR/deny" && fail 'the later allow did not lift the deny'

# A layer of the configuration replaces the built-in one of its name.
show_with 'sandbox_layers: {registries: {network: {tcp: {ports: [8443]}}}}' dev
assert_status 0
assert_stdout_contains '- 8443'
assert_stdout_not_contains '- 9418'

# Errors: an unknown layer, and a key that belongs to a profile.
show_with 'sandbox_layer: [nope]' dev
assert_status_nonzero
assert_stderr_contains "sandbox layer 'nope' is not defined"
show_with 'sandbox_layers: {bad: {extends: dev}}
sandbox_layer: [bad]' dev
assert_status_nonzero
assert_stderr_contains 'belongs to a profile'
show_with 'sandbox_profiles: {p: {layers: [nope]}}' p
assert_status_nonzero
assert_stderr_contains "sandbox layer 'nope' is not defined"

# The stored configuration of a new arena holds the layers of the sample.
mkdir fresh
(cd fresh && "$FYAI_BIN" init >/dev/null 2>&1 &&
	"$FYAI_BIN" -k test-key config get sandbox_layers/registries/network/tcp/ports \
	>"$TEST_DIR/layer.out" 2>&1) || fail 'no fresh arena'
grep -q 9418 "$TEST_DIR/layer.out" || fail 'the layers are not in the stored configuration'

exit 0
