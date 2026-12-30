#!/bin/bash
# SPDX-License-Identifier: MIT
# The shell of a sub-agent takes the keys the same in a tile of the work pane.
TOOL_DISPLAY=pane exec "$(dirname "$0")/ui_agent_shell_keys.sh"
