#!/bin/bash
# SPDX-License-Identifier: MIT
# The prompt addresses a focused sub-agent the same when the sub-agent has a
# tile in the work pane in place of a block in the transcript.
TOOL_DISPLAY=pane exec "$(dirname "$0")/ui_agent_focus_typing.sh"
