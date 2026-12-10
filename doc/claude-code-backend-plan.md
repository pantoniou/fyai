# Claude Code subscription backend

Add an opt-in local backend that starts the installed Claude Code CLI and
speaks the Claude Agent SDK stream-json protocol. A user can select the
backend, ask a question, approve a shell command, see its output, and ask a
follow-up on the same fyai branch.

A live test with Claude Code 2.1.331 detected the user's Team subscription
after the child environment omitted ANTHROPIC_API_KEY. Claude's built-in
Bash tool returned the expected output. The first milestone below tests the
remaining dependency for shell execution through fyai.

## 1. Prove the shell round trip

Drive the real CLI over bidirectional stream-json. Register one SDK-hosted
shell tool and disable the built-in Bash tool. Trace a request from Claude
through fyai's normal shell approval and execution path and return its
result to Claude. Check both an approved command and a denied command.
Proceed when the approved command runs once in the selected working
directory and the denied command never starts.

## 2. Add the SDK client

Review the [existing SDK adapter](../src/remote/fyai_claude_sdk.c) and its
[compatibility contract](claude-sdk-compat.md). Reuse protocol shapes and
fixtures shared by both directions. Add the client entry point that starts
Claude and handles bounded JSON lines on the invocation's event loop.
Handle startup failure, malformed input, cancellation and child exit.
Release all event sources and reap the child.

## 3. Select subscription authentication

Add explicit backend selection. For a subscription run, omit the API key
from the child environment. Verify the CLI's authentication source before
sending conversation content. Report an actionable diagnostic if the CLI
needs sign-in or selects API billing. Claude owns login and token refresh.

## 4. Connect turns to branches

Start one CLI process per exchange with CLI session persistence disabled.
Build input from the selected branch. Map assistant text, shell requests,
tool results and the final outcome to fyai's existing transcript and commit
paths. Preserve completed steps on cancellation. Check follow-up and fork
behavior and measure the cost of replaying branch history.

## 5. Verify the backend

Use a hermetic fake CLI to test approval, denial, duplicate requests,
cancellation during shell execution, broken streams and child cleanup.
Check that the existing SDK-server entry point still works. Run the normal
and ASAN suites.

For live acceptance, use the subscription backend to request
`printf fyai-bridge-ok`. Approve it in fyai, verify that fyai's shell
runner executed it once, and ask Claude for the output on the next turn.
Inspect the stored exchange for the command, result and answer.
