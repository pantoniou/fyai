#!/bin/bash
# SPDX-License-Identifier: MIT
# The protected profiles require an empty runtime mount; Docker is opt-in.
set -eu
[ "$(uname -s)" = Linux ] || exit 77
. "$(dirname "$0")/../harness.sh"
FYAI_TMPDIR_BASE="$(dirname "$FYAI_BIN")"
fyai_test_setup

run_fyai sandbox profiles
assert_stdout_contains docker

# An old arena stores the profiles without the new key. They still get the cover.
cat >"$TEST_DIR/old.yaml" <<'YAML'
sandbox_profiles:
  dev: { deny: [~/.ssh] }
  lockdown: { view: true }
YAML
for profile in dev lockdown build yocto dev-view; do
	run_fyai --config "$TEST_DIR/old.yaml" sandbox policy "$profile"
	assert_status 0
	assert_stdout_contains 'kind: tmpfs'
	assert_stdout_contains 'target: /run'
	assert_stdout_contains 'target: /tmp'
	assert_stdout_contains 'target: /var/tmp'
	assert_stdout_contains 'target: /dev/shm'
done
run_fyai --config "$TEST_DIR/old.yaml" sandbox policy docker
assert_status 0
assert_stdout_contains 'target: /tmp'
assert_stdout_not_contains 'target: /run'

for profile in dev lockdown; do
	run_fyai --config "$TEST_DIR/old.yaml" --set "sandbox_profile=$profile" \
		--set sandbox_cover=none --set sandbox_on_failure=warn tool shell \
		'{"command": "echo tool-ran-7812"}'
	assert_status_nonzero
	assert_stdout_not_contains tool-ran-7812
	assert_stderr_contains tmpfs
done

# The Docker profile preserves the host runtime mount, without needing a daemon.
run_fyai --set sandbox_profile=docker --set sandbox_cover=none --set 'sandbox_profiles/docker/mounts=[]' \
	tool shell '{"command": "stat -c %d:%i /run"}'
assert_status 0
assert_stdout_contains "$(stat -c %d:%i /run)"

# A custom target is required too. Only an explicit if_exists skips a missing one.
mkdir "$TEST_DIR/cover-me"
cat >"$TEST_DIR/custom.yaml" <<YAML
sandbox_cover: none
sandbox_on_failure: warn
sandbox_profile: custom
sandbox_profiles:
  custom:
    mounts: [{kind: tmpfs, target: '$TEST_DIR/cover-me', size: 8M}]
YAML
run_fyai --config "$TEST_DIR/custom.yaml" sandbox policy custom
assert_status 0
assert_stdout_contains 'size: 8M'
run_fyai --config "$TEST_DIR/custom.yaml" \
	--set "sandbox_profiles/custom/mounts=[{kind: tmpfs, target: '$TEST_DIR/cover-me', size: 0M}]" \
	sandbox policy custom
assert_status_nonzero
for size in 8192k 1G 1T; do
	run_fyai --config "$TEST_DIR/custom.yaml" \
		--set "sandbox_profiles/custom/mounts=[{kind: tmpfs, target: '$TEST_DIR/cover-me', size: $size}]" \
		sandbox policy custom
	assert_status 0
	assert_stdout_contains "size: $size"
done
run_fyai --config "$TEST_DIR/custom.yaml" \
	--set "sandbox_profiles/custom/mounts=[{kind: tmpfs, target: '$TEST_DIR/cover-me', size: 8388608T}]" \
	sandbox policy custom
assert_status_nonzero
assert_stderr_contains 'invalid tmpfs size'
run_fyai --config "$TEST_DIR/custom.yaml" tool shell '{"command": "echo tool-ran-7812"}'
assert_status_nonzero
assert_stdout_not_contains tool-ran-7812
assert_stderr_contains 'requires tmpfs mounts'
rmdir "$TEST_DIR/cover-me"
run_fyai --config "$TEST_DIR/custom.yaml" tool shell '{"command": "echo tool-ran-7812"}'
assert_status_nonzero
assert_stdout_not_contains tool-ran-7812
assert_stderr_contains 'could not resolve required tmpfs targets'
run_fyai --config "$TEST_DIR/custom.yaml" \
	--set "sandbox_profiles/custom/mounts=[{kind: tmpfs, target: '$TEST_DIR/cover-me', if_exists: true}]" \
	tool shell '{"command": "echo tool-ran-7812"}'
assert_status 0
assert_stdout_contains tool-ran-7812

# Test actual mounts when the host can make them. Test the no-cover path above
# on every host, even when it cannot make user namespaces.
if unshare -Urmpf --mount-proc true 2>/dev/null; then
	for target in /tmp /var/tmp /dev/shm; do
		[ -d "$target" ] || continue
		host_dir="$(mktemp -d "$target/fyai-scratch-XXXXXX")"
		fyai_test_on_exit "rm -rf '$host_dir'"
		# Bind only a test socket, then leave its pathname in host scratch.
		"$PYTHON" -I -c 'import socket, sys; socket.socket(socket.AF_UNIX).bind(sys.argv[1])' "$host_dir/socket"
		run_fyai --set sandbox_cover=userns sandbox enter --profile dev -- sh -ec '
			test ! -e "$1"
			test "$(stat -f -c %T "$2")" = tmpfs
			file=$(mktemp "$2/fyai-private-XXXXXX")
			rm "$file"
			echo scratch-private' sh "$host_dir/socket" "$target"
		assert_status 0
		assert_stdout_contains scratch-private
		[ -S "$host_dir/socket" ] || fail 'the host scratch socket disappeared'
	done
	run_fyai --set sandbox_cover=userns sandbox enter --profile docker -- stat -c %d:%i /run
	assert_status 0
	assert_stdout_contains "$(stat -c %d:%i /run)"
	mkdir "$TEST_DIR/cover-me"
	printf 'host data\n' >"$TEST_DIR/cover-me/host-marker"
	run_fyai --config "$TEST_DIR/custom.yaml" --set sandbox_cover=userns \
		tool shell '{"command": "test -d cover-me && test ! -e cover-me/host-marker && set -- $(stat -f -c \"%S %b\" cover-me) && test \"$(( $1 * $2 ))\" = 8388608 && echo custom-empty"}'
	assert_status 0
	assert_stdout_contains custom-empty
	run_fyai --config "$TEST_DIR/custom.yaml" --set sandbox_cover=userns \
		--set "sandbox_profiles/custom/mounts=[{kind: tmpfs, target: '$TEST_DIR/cover-me', mode: ro}]" \
		tool shell '{"command": "test ! -e cover-me/host-marker && ! touch cover-me/new && echo custom-readonly"}'
	assert_status 0
	assert_stdout_contains custom-readonly
	[ -f "$TEST_DIR/cover-me/host-marker" ] || fail 'the host marker disappeared'
	for profile in dev lockdown; do
		for scope in call exchange; do
			run_fyai --set sandbox_cover=userns --set "sandbox_scope=$scope" \
				sandbox enter --profile "$profile" -- sh -ec '
					test "$(stat -f -c %T /run)" = tmpfs
					dns="$(realpath /etc/resolv.conf 2>/dev/null || true)"
					test -z "$(find /run/ -mindepth 1 ! -type d ! -path "$dns")"
					if test -d /var/run; then
						test -z "$(find "$(realpath /var/run)/" -mindepth 1 ! -type d ! -path "$dns")"
					fi
					touch /run/fyai-test-marker
					echo empty-runtime'
			assert_status 0
			assert_stdout_contains empty-runtime
		done
	done
fi
pass
