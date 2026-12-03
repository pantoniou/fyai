#!/bin/bash
# SPDX-License-Identifier: MIT
# A provider prefix with no model after it (`openai/`) names no model. The
# model verb refuses it and keeps the model, and the configuration refuses
# to store it.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup

run_fyai model openai/gpt-5.5
assert_status 0

run_fyai model openai/
assert_status 1
assert_stderr_contains "model 'openai/' names a provider and no model"

run_fyai config get model
assert_status 0
assert_stdout_contains "openai/gpt-5.5"

run_fyai --set model=openai/ config get model
assert_status 1
assert_stderr_contains "does not match pattern"

run_fyai config get model
assert_status 0
assert_stdout_contains "openai/gpt-5.5"

pass
