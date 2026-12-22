# fyai command reference

Generated from `data/commands.yaml` by `fyai help --markdown`.
Do not edit; run `ninja docs-commands` to write it again.

## Global options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show the help, as fyai help does with the words that follow |
| `-v`, `--version` | print the fyai version |
| `-C`, `--config FILE` | load an explicit configuration file |
| `-e`, `--env FILE` | source a .env file (only the variables that are used) |
| `-m`, `--model MODEL` | model, optionally as provider/model |
| `-b`, `--branch BRANCH` | work on this branch (else $FYAI_BRANCH, else HEAD) |
| `--root HANDLE` | read one exact state by root handle (read-only) |
| `--project DIR` | work in the directory DIR; with --remote, DIR is relative to the directory of the server of projects |
| `--remote TARGET` | run the command, or the interactive session, at the server TARGET: `.` is the server of the project (`fyai serve`), else the server of projects; a path is the socket of a server; `ssh://[USER@]HOST[:PORT]/DIR` is the server of projects of HOST, reached through ssh, with the project DIR; `http://HOST:PORT/DIR` and `https://HOST:PORT/DIR` are servers that `serve --listen` opened |
| `--split` | run the interactive session at a worker that is a child of this process |
| `--view-project DIR` | use this project root in an internal view child |
| `--sink-frames` | send each output as a frame on standard output, for a server that runs a remote command |
| `--view-scratch DIR` | use this scratch directory in an internal view child |
| `--view-arena-fd FD` | use the arena behind this inherited descriptor in an internal view child |
| `--set KEY=VALUE` | set a configuration key for this run and store it |
| `--get KEY` | print a configuration key as one-line flow |
| `--delete KEY` | delete a configuration key |
| `--transient` | keep the edits and the state of this run in memory only |
| `-k`, `--api-key KEY` | API key (else the PROVIDER_API_KEY variable) |
| `--new` | start a new conversation |
| `--sandbox PROFILE` | confine shell tools by this sandbox profile, for this run only; none confines nothing |
| `--color VALUE` | colour output (auto, off, on) |
| `--theme THEME` | Markdown theme |
| `-i`, `--interactive` | interactive prompt loop |
| `--answer TEXT` | supply an ask_user answer in advance |
| `--image PATH` | attach an image from a file to the prompt |
| `--cast FILE` | record the screen of an interactive session to an asciicast file |
| `--cast-compat` | write the recording of --cast as plain asciicast, without the header member and the trace markers of fyai |
| `--listen-sources PATH` | listen on this unix socket for event generators that attach their sources to this session, which needs no `fyai serve` (default: the key sources_listen) |
| `-d`, `--debug` | increase the debug verbosity |

# Verbs

## fyai help

describe commands and topics

**Usage:** `fyai help [--markdown] [--man] [TOPIC...]`

With no argument, list the commands and the skills of the branch. With
a command path, describe that command. With a topic name, show the
topic. With the name of a skill that no command has, describe the skill.


### Arguments

| Argument | Description |
| --- | --- |
| `TOPIC` | a command path or a topic name |

### Options

| Option | Description |
| --- | --- |
| `--markdown` | write the whole reference as Markdown |
| `--man` | write the whole reference as the manual page fyai(1) |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

### Examples

    fyai help branch new

describe the command that creates a branch

    fyai help refs

explain the reference syntax


## fyai render

render Markdown in the terminal

**Usage:** `fyai render [--network] [FILE]`

Read Markdown from a file, or from standard input when no file is
given or the file is `-`, and write it with the renderer of fyai: the
theme, the tables, the fenced code, and the `mermaid` diagrams of the
display configuration. With `display/markdown` off, the source is
written as it is. On a terminal that draws kitty graphics, an image
that is alone on its line and names a local file is drawn; the path is
relative to the file. See `media/convert` for a JPEG, GIF or WebP.
A file that is an image, found by its bytes and not its name, is drawn
as the whole output, scaled to the terminal, as `kitten icat` does; it
goes through the converter when it is not a PNG. An SVG and an HTML
page are drawn too, by what they hold: a converter makes the PNG
(`rsvg-convert` or ImageMagick, and a headless Chrome or Chromium). That
needs a terminal that draws kitty graphics. A page is opened where it
is, so what it names loads: a file or a directory (its `index.html`) as
a `file:` URL, and a URL with `--network` or `media/render_network`. `render` is not
sandboxed: the page runs with your rights, so draw only pages that you
trust.


### Arguments

| Argument | Description |
| --- | --- |
| `FILE` | the Markdown file, image, page or URL (default standard input) |

### Options

| Option | Description |
| --- | --- |
| `--network` | let a page load from the network, and open a URL |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

### Examples

    fyai render README.md

show a file as the conversation shows an answer

    fyai render - <<< '# Title'

render Markdown from standard input

    fyai render photo.jpg

draw an image in the terminal

    fyai render --network https://example.com

draw a web page

    fyai render diagram.svg

draw an SVG, or an HTML page, in the terminal


## fyai branch

list, create, and manage branches

**Usage:** `fyai branch {delete|describe|list|new|rename|show} ...`

A branch holds one conversation and the configuration that goes with
it. See `help refs` for the reference syntax.


### Commands

| Command | Description |
| --- | --- |
| `delete`, `rm` | delete a branch |
| `describe` | set the description of a branch |
| `list` | list the branches |
| `new`, `create` | create a branch |
| `rename`, `mv` | rename a branch |
| `show` | show the details of a branch |

With no command, `list` runs.

**See also:** `fyai help checkout`, `fyai help refs`

## fyai branch list

list the branches

**Usage:** `fyai branch list [-a] [BRANCH]`

List the branches. With a name, list only the branches below it.
Sub-agent branches are hidden unless `--all` is given.


### Arguments

| Argument | Description |
| --- | --- |
| `BRANCH` | list only the branches below this name |

### Options

| Option | Description |
| --- | --- |
| `-a`, `--all` | include sub-agent branches |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai branch new

create a branch

**Usage:** `fyai branch new NAME [REF]`

**Aliases:** `create`

Create a branch at a reference. The new branch takes the
conversation and the configuration of that reference. In a
session, the session then switches to the new branch.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | name of the new branch |
| `REF` | start point (default the current head) |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

### Examples

    fyai branch new feature main~2

start a branch two turns before the head of main


## fyai branch delete

delete a branch

**Usage:** `fyai branch delete [-f] BRANCH`

**Aliases:** `rm`

Delete a branch. The current branch cannot be deleted. A branch
with branches below it needs `--force`.


### Arguments

| Argument | Description |
| --- | --- |
| `BRANCH` | the branch to delete |

### Options

| Option | Description |
| --- | --- |
| `-f`, `--force` | also delete a branch that has branches below it |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai branch rename

rename a branch

**Usage:** `fyai branch rename BRANCH NEW`

**Aliases:** `mv`

Give a branch a new name. Its ref log goes with it.

### Arguments

| Argument | Description |
| --- | --- |
| `BRANCH` | the branch to rename |
| `NEW` | the new name |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai branch show

show the details of a branch

**Usage:** `fyai branch show [BRANCH]`

Show the details of a branch, by default the current one.

### Arguments

| Argument | Description |
| --- | --- |
| `BRANCH` | the branch (default the current branch) |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai branch describe

set the description of a branch

**Usage:** `fyai branch describe BRANCH [TEXT...]`

Set the description of a branch. With no text, remove it.


### Arguments

| Argument | Description |
| --- | --- |
| `BRANCH` | the branch |
| `TEXT` | the description |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai checkout

switch to a branch or fork a reference

**Usage:** `fyai checkout [-b] BRANCH [START]`

Select a branch and move the stored `HEAD` to it. With `-b`, create
the branch first, at START or at the current head.

In a session, a reference to an earlier state (`main~2`,
`main@{1}`) is not moved: the session starts a new `session/` branch
at that state and switches to it.


### Arguments

| Argument | Description |
| --- | --- |
| `BRANCH` | the branch, or a reference in a session |
| `START` | the start point of a branch that -b creates |

### Options

| Option | Description |
| --- | --- |
| `-b`, `--create` | create the branch TARGET first |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

### Examples

    fyai checkout -b fix main@{1}

create the branch fix at the state before the last change


**See also:** `fyai help branch`, `fyai help refs`

## fyai model

show or select the model

**Usage:** `fyai model [MODEL]`

With no name, show the model, its provider, the API grammar, and the
context window. With a name, select that model and store it in the
configuration of the branch. `provider/model` selects the offering of
one provider.


### Arguments

| Argument | Description |
| --- | --- |
| `MODEL` | the model to select |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

**See also:** `fyai help config-paths`

## fyai init

create the arena in this directory

**Usage:** `fyai init [-f] [--root] [FILE]`

Create ./.fyai/arena/ and publish its first root. FILE, or
config.yaml when it exists, is stored as the configuration; `--force`
stores it over an existing configuration. With `--root` the project is
a fleet root: `fleet/root` is set in its configuration, and a session of
it gets the `fleet` tool that makes and runs the projects below it.


### Arguments

| Argument | Description |
| --- | --- |
| `FILE` | the configuration file |

### Options

| Option | Description |
| --- | --- |
| `-f`, `--force` | store the configuration over an existing one |
| `--root` | make the project a fleet root (set fleet/root) |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai dump

write the stored conversation as YAML

**Usage:** `fyai dump [--first N] [--last N] [--range A,B] [--decorate] [WHAT]`

Write the stored conversation as YAML: `state`, the canonical and
provider-independent conversation; `anchors`, the whole turn graph;
or `providers`, the wire streams of each turn. `--first`, `--last`,
and `--range` select turns (from 0, inclusive).


### Arguments

| Argument | Description |
| --- | --- |
| `WHAT` | what to write (state, anchors, providers); default state |

### Options

| Option | Description |
| --- | --- |
| `--first N` | the first N turns |
| `--last N` | the last N turns |
| `--range A,B` | the turns A to B |
| `--decorate` | add comments that name each part |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai import

read a conversation into the branch

**Usage:** `fyai import [-i FILE] [--ignore-compact] [--from SOURCE] [--source-root DIR] [--session ID] [--dry-run] [--list] [--all] [--json]`

Read a textual export from standard input or `--input`, and replay its
publish boundaries into the branch. `--branch` selects an empty
destination. Compaction markers make provider requests;
`--ignore-compact` skips them.

`--from` reads the sessions of another program: `auto`,
`claude-code`, or `codex`. `--list` finds its sessions (`--all` in
every directory), `--session ID` imports one, and `--dry-run` checks a
file without storing it. `--source-root` names the state directory of
a concrete source.


### Options

| Option | Description |
| --- | --- |
| `-i`, `--input FILE` | the input file (default standard input) |
| `--ignore-compact` | skip the compaction markers |
| `--from SOURCE` | the program that wrote the input (fyai, auto, claude-code, codex) |
| `--source-root DIR` | the state directory of the source |
| `--session ID` | the ID of the session to import |
| `--dry-run` | check the input and store nothing |
| `--list` | list the sessions of the source |
| `--all` | list the sessions of every directory |
| `--json` | write the list or the check as JSON |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

**See also:** `fyai help export`

## fyai replay

send the user turns of the branch again

**Usage:** `fyai replay [--ignore-compact]`

Send the user turns of the branch again, against the configuration
and the tools as they are now.


### Options

| Option | Description |
| --- | --- |
| `--ignore-compact` | skip the compaction markers |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai tool

run one built-in tool

**Usage:** `fyai tool NAME [JSON...]`

Run one built-in tool, such as `shell` or `read_file`, in a sandboxed
child and write its result. JSON is the object of arguments; without
it, the object is read from standard input.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the tool |
| `JSON` | the arguments, as a JSON object |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai term

run a terminal that fyai draws

**Usage:** `fyai term [-c COMMAND] [--shell PATH] [-l] [--hold] [--rows N] [--cols N] [--screen FILE]`

Run a shell, or COMMAND, in a full-screen terminal that fyai draws.
`^\ q` leaves it.


### Options

| Option | Description |
| --- | --- |
| `-c`, `--command COMMAND` | the command, as `sh -c` takes it |
| `--shell PATH` | the shell (default $SHELL) |
| `-l`, `--login` | run the shell as a login shell |
| `--hold` | keep the last screen until a key |
| `--rows N` | the rows, for a run with no terminal |
| `--cols N` | the columns, for a run with no terminal |
| `--screen FILE` | write the last screen as text to FILE |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai decide

let a model choose one option for each input

**Usage:** `fyai decide [--options FILE] [--instructions TEXT] [--input JSON] [--image FILE] [--list] [NAME] [TEXT...]`

For each JSON value on standard input, one per line, or for `--input`,
ask the model to choose one option of a decider and give its arguments,
and write one JSON line: `{"decision": NAME, "arguments": {...}}`, or
`{"error": TEXT}`. A decider is `decisions/NAME` of the configuration,
or a canned one (`--list` shows them), or `--options FILE`, a JSON
mapping of option names to `{description, schema}` or a list of canned
option names, with `--instructions`. A decider of the configuration
may extend another with `use`, list canned options by name, or take a
canned option with `{use: NAME}` and change its description or
schema. The model must call one tool whose
arguments the schema of the option checks; a call that fails it is
answered with the problems, and the model tries again. Each input is a
conversation of its own, and nothing is stored. The input is framed as
data, not as instructions.

A decider whose `model` is a decision model, such as
`typesafe/jev-latest` or, from the catalogue, `openrouter/typesafe/jev-1.14`,
sends one System One request for each input
instead: the options are a choice, and an argument with an enum or a
boolean is a question of its own. The line adds `probability`,
`confidence` and `probabilities`. What it cannot decide (too unsure for
`min_probability`, or an option that needs text) goes to `fallback`.

An option with `then: NAME` hands the input on to the decider NAME,
which decides on `{"input": ..., "steps": [...]}`, the decisions so
far; an option without it ends the chain, and the line adds `steps`.
`max_steps` of the first decider bounds the chain (8).

An option with `tool: NAME` runs that tool with the arguments of the
decision, as a model's tool call runs: through the tool gate, the
allow list and the sandbox. The step records the result, and the
decider of `then`, else the same one, decides again.

A decision model answers an integer argument with `minimum` and
`maximum` 2 to 10 apart with a score question (`x-levels` names the
levels). `--image FILE` shows an image to each decision; the decider's
`images: KEY` takes the data URLs of that key of the input.
Type the decider name followed by plain text, for example
`/decide yes-no Is 17 a prime number?` or
`/decide triage The nightly build failed.` Those two run on the model
of the session. `shell-gate` and `triage-fast` run on Jev and need
TYPESAFE_API_KEY. `/decide list`, or `--list`, shows every decider
with its model; `list` is not the name of a decider.
Use `--input` for a structured JSON value.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the decider, a key of decisions, or list to show them |
| `TEXT` | plain text to send to the decider |

### Options

| Option | Description |
| --- | --- |
| `--options FILE` | the options, a JSON mapping of name to description and schema |
| `--instructions TEXT` | how to choose, in place of those of the decider |
| `--input JSON` | decide on this one JSON value, not on standard input |
| `--image FILE` | show this image file with each decision |
| `--list` | list the deciders, canned and configured |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai source

run an adapter that is an event source

**Usage:** `fyai source {decide|lines} ...`

Run an adapter that is an MCP server with the Events extension
(io.modelcontextprotocol/events) on standard input and output. Name it as the command of an MCP server
with `events: true`. See doc/event-sources-sdd.md.


### Commands

| Command | Description |
| --- | --- |
| `decide` | put a decider in front of an event source |
| `lines` | serve the lines of a command as events |

## fyai source lines

serve the lines of a command as events

**Usage:** `fyai source lines [--kind KIND] [--json] [--schema FILE] [--schema-json JSON] [--conversation POINTER] COMMAND...`

Run COMMAND when the client starts an events/stream, and serve each
line that it prints as an event of KIND (default `line`). With
`--json` each line is parsed as JSON and, with `--schema` or
`--schema-json`, checked against that JSON Schema; a line that
fails is skipped with a warning. The cursor of an event is the
offset of the output after its line. A stream that starts at a
cursor skips that much of the output of the command: a command that
prints a file from its start, such as `tail -c +0 -F FILE`, resumes
where the client was. A client that reports outcomes gets at most
16 events in flight, so a fast command waits on its pipe. When the
command ends, the server reports it in its log and stays until the
client goes.


### Arguments

| Argument | Description |
| --- | --- |
| `COMMAND` | the command and its arguments |

### Options

| Option | Description |
| --- | --- |
| `--kind KIND` | the kind of the events |
| `--json` | parse each line as JSON |
| `--schema FILE` | check each JSON line against this JSON Schema |
| `--schema-json JSON` | check each JSON line against this JSON Schema, given as JSON |
| `--conversation POINTER` | name the conversation of a JSON line by the value at this JSON Pointer; repeat it for a key of several values |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai source decide

put a decider in front of an event source

**Usage:** `fyai source decide --decider NAME [--model MODEL] COMMAND...`

Run COMMAND, an event source, and pass everything between it and
the client as it is, but for its events. Each event goes, in
order, to one `fyai decide DECIDER` child. A `drop` is acknowledged
to COMMAND with `dropped: true`, and the client never sees it; any
other decision is passed on with `decision: {decider, decision,
arguments}` beside the data, which fyai shows after the data. An
event whose decision fails is passed on as it came. The decider
reads the configuration of the project, as `fyai decide` does.


### Arguments

| Argument | Description |
| --- | --- |
| `COMMAND` | the event source and its arguments |

### Options

| Option | Description |
| --- | --- |
| `--decider NAME` | the decider, canned or of the configuration |
| `--model MODEL` | decide with this model |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai reset

move the head of the branch to a reference

**Usage:** `fyai reset [--force] REF`

**Aliases:** `rewind`

Move the head of the current branch to REF. The previous head stays
in the ref log as `<branch>@{1}`. With view/track_project the project
files also go back to the state that REF recorded. A path that changed
since the state of the head was recorded is a conflict: nothing is
changed and the reset fails. `--force` takes the recorded state over
such paths, and records the project as it is first, so that a reset to
`<branch>@{1}` undoes the reset.


### Arguments

| Argument | Description |
| --- | --- |
| `REF` | the new head |

### Options

| Option | Description |
| --- | --- |
| `--force` | take the recorded project state over paths that changed; default false |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

### Examples

    fyai reset HEAD~2

drop the last exchange


**See also:** `fyai help refs`, `fyai help checkout`

## fyai clear

start a fresh conversation

**Usage:** `fyai clear`

Publish an empty head on the current branch. The earlier turns stay
in the ref log.


### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai api

show or select the API grammar

**Usage:** `fyai api [MODE]`

With no mode, show the API grammar, the model, the provider, the URL,
and max_tokens. With a mode, select that grammar of the provider and
store it in the configuration.


### Arguments

| Argument | Description |
| --- | --- |
| `MODE` | the API grammar (responses, chat-completions, chat, messages, claude-code) |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai context

show the context fill and the token estimate

**Usage:** `fyai context`

Show the context window of the model and the projected fill of the
next request: the larger of the last measured input and an estimate
of the prompt, and the output allowance.


### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai stats

show the token use and the cost

**Usage:** `fyai stats [--raw]`

Show the token use and the cost, summed over the stored turns of the
branch.


### Options

| Option | Description |
| --- | --- |
| `--raw` | write the Markdown source, not the rendering |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai list

list providers, models, turns, exchanges, the ref log, or live work

**Usage:** `fyai list [--full] [--raw] [WHAT]`

List the configured providers, the models of the catalogue, the
deciders, the stored turns, the exchanges, or the ref log of the
branch. The model and provider lists show which providers have usable
credentials or can run without them. `models` leaves out the decision
models, which cannot chat. `decider-models` lists them, and `deciders`
shows each decider with its model.

In a session, `sessions` lists the live shells and sub-agents, and
`shells`, `agents`, `waits`, `monitors`, `daemons`, `questions`,
`messages` and `sources` list one kind of live work. A verb has no live work and lists none.


### Arguments

| Argument | Description |
| --- | --- |
| `WHAT` | what to list (providers, models, deciders, decider-models, turns, exchanges, reflog, sessions, shells, agents, waits, monitors, daemons, questions, messages, sources); default providers |

### Options

| Option | Description |
| --- | --- |
| `--full` | include the details of each item |
| `--raw` | write the Markdown source, not the rendering |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai query

ask for rows of data of the arena

**Usage:** `fyai query [--limit N] [--after CURSOR] [--if-rev REV] [--all] [--dir DIR] [WHAT]`

Ask the process that owns the arena for a page of rows of `WHAT`: this
process, or the worker of a session. The answer has the `rows`, `next`,
the cursor of the following page, `total`, and `rev`, the generation of
the data. A query with `--after` and the cursor gives the next page, and
fails with `stale_cursor` when the data changed since. A query with
`--if-rev` and a `rev` answers `unchanged` when the data is as it was.
A client that has no arena asks for what it shows in the same way.


### Arguments

| Argument | Description |
| --- | --- |
| `WHAT` | the data to ask for (branches); default branches |

### Options

| Option | Description |
| --- | --- |
| `--limit N` | the most rows of the page (default 200) |
| `--after CURSOR` | the cursor `next` of the page before |
| `--if-rev REV` | answer `unchanged` when the data still has this `rev` |
| `--all` | the branches of every directory, not of this one |
| `--dir DIR` | the branches that started in this directory |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

### Examples

    fyai query branches --limit 20

the 20 newest branches of this directory

    fyai query branches --all --output json

every branch, as JSON


## fyai diff

compare two ref-log entries

**Usage:** `fyai diff [-u] [FROM] [TO]`

Compare the exports of two ref-log entries, by default `HEAD@{1}`
and `HEAD`: the change that the last operation made.


### Arguments

| Argument | Description |
| --- | --- |
| `FROM` | the older entry; default HEAD@{1} |
| `TO` | the newer entry; default HEAD |

### Options

| Option | Description |
| --- | --- |
| `-u`, `--unified` | write unified rows, coloured on a terminal |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

**See also:** `fyai help refs`

## fyai root

print the arena root, a handle for one exact state

**Usage:** `fyai root {print|show} ...`

Print the handle of the current arena root, or of the root that REF
was published in. `--root HANDLE` reads that exact state.


### Commands

| Command | Description |
| --- | --- |
| `print` | print the root handle |
| `show` | show the root and what it holds |

With no command, `print` runs.

## fyai root print

print the root handle

**Usage:** `fyai root print [REF]`

Print the root handle.

### Arguments

| Argument | Description |
| --- | --- |
| `REF` | a ref-log entry |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai root show

show the root and what it holds

**Usage:** `fyai root show [REF]`

Show the root handle and the state it holds.

### Arguments

| Argument | Description |
| --- | --- |
| `REF` | a ref-log entry |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai rebase

put the exchanges of this branch after those of another

**Usage:** `fyai rebase [--allow-unrelated] BRANCH`

Append the exchanges of BRANCH to this branch, then the exchanges of
this branch after them.


### Arguments

| Argument | Description |
| --- | --- |
| `BRANCH` | the other branch |

### Options

| Option | Description |
| --- | --- |
| `--allow-unrelated` | join branches that have no common base |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

**See also:** `fyai help merge`

## fyai merge

interleave the exchanges of two branches by time

**Usage:** `fyai merge [--allow-unrelated] BRANCH`

Interleave the exchanges of BRANCH with the exchanges of this branch,
in the order in which they happened.


### Arguments

| Argument | Description |
| --- | --- |
| `BRANCH` | the other branch |

### Options

| Option | Description |
| --- | --- |
| `--allow-unrelated` | join branches that have no common base |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

**See also:** `fyai help rebase`

## fyai gc

collect the garbage of the arena and of the project storage

**Usage:** `fyai gc [--keep-reflogs N] [--tips] [--grace SECONDS]`

Compact the arena. `--keep-reflogs N` also cuts the ref log to the
last N entries; `--tips` is `--keep-reflogs 1`: each branch keeps only
its tip, with the project state and the views of the tip, and the
older entries and everything only they reached go. Then remove, from the project storage (`.fyai` of a
project), the manifests, the blobs and the view trees that no branch
reaches: the project states of the ref log, the views that a branch
stores, and the base of a delta manifest. A file younger than `--grace`
seconds stays, because a capture that made it can still record it, and so
does a storage that a command holds. A removed view or a ref-log entry
that was cut frees its files at the next gc.


### Options

| Option | Description |
| --- | --- |
| `--keep-reflogs N` | keep only the last N ref-log entries |
| `--tips` | keep only the tip of each branch and the views it stores, and drop every ref log; default false |
| `--grace SECONDS` | keep the files of the project storage that are younger than this many seconds; default 3600 |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai export

write the conversation in the textual export format

**Usage:** `fyai export [-o FILE] [REF]`

Write the branch in the textual export format that `import` reads,
to standard output or to FILE. REF exports the branch as it was at
that ref-log entry.


### Arguments

| Argument | Description |
| --- | --- |
| `REF` | a ref-log entry |

### Options

| Option | Description |
| --- | --- |
| `-o`, `--file FILE` | the output file |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

**See also:** `fyai help refs`

## fyai log

control the trace logs

**Usage:** `fyai log [TARGET] {clear|show|start|stop|view} ...`

**Aliases:** `logging`

Show, start, stop, clear, or view the logs under .fyai/logs. TARGET is
wire, stream, conversation, mcp, transport, or all. The logs never hold a
credential: the values of key headers, bearer tokens, and the key itself
are whited out when they are written.


### Commands

| Command | Description |
| --- | --- |
| `clear` | empty the log |
| `show` | show which logs are on |
| `start`, `on` | start logging |
| `stop`, `off` | stop logging |
| `view` | view the log |

### Arguments

| Argument | Description |
| --- | --- |
| `TARGET` | the log (wire, stream, conversation, mcp, transport, all); default all |

With no command, `show` runs.

## fyai log show

show which logs are on

**Usage:** `fyai log show`

Show which logs are on.

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai log start

start logging

**Usage:** `fyai log start`

**Aliases:** `on`

Start writing the log.

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai log stop

stop logging

**Usage:** `fyai log stop`

**Aliases:** `off`

Stop writing the log.

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai log clear

empty the log

**Usage:** `fyai log clear`

Remove the content of the log.

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai log view

view the log

**Usage:** `fyai log view`

Open the log in a viewer.

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai secret

manage secrets without showing their values

**Usage:** `fyai secret {delete|set|status} ...`

Manage logical secrets in the machine-local secret store. A provider
API key is conventionally named `api-key/<provider>`. A value is read
from the terminal with no echo, or from standard input with `--stdin`;
never from the command line.


### Commands

| Command | Description |
| --- | --- |
| `delete` | remove a secret |
| `set` | store a secret |
| `status` | show the backend, or whether a secret exists |

With no command, `status` runs.

**See also:** `fyai help api-key`

## fyai secret status

show the backend, or whether a secret exists

**Usage:** `fyai secret status [NAME]`

Show the secret backend, or whether NAME exists.

### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the logical name |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai secret set

store a secret

**Usage:** `fyai secret set [--stdin] NAME`

Store the value of NAME, read from the terminal.

### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the logical name |

### Options

| Option | Description |
| --- | --- |
| `--stdin` | read the value from standard input |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai secret delete

remove a secret

**Usage:** `fyai secret delete NAME`

Remove NAME from the secret store.

### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the logical name |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai compact

summarize the conversation into a fresh chain

**Usage:** `fyai compact [HINT...]`

Compact the conversation and start a new chain; the old head is kept
as `compacted_from`. The Responses grammar can compact at the server;
the other grammars summarize with one model request. HINT guides the
summary.


### Arguments

| Argument | Description |
| --- | --- |
| `HINT` | what the summary must keep |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai title

give the session a title that the model writes

**Usage:** `fyai title [-s] [TEXT...]`

Ask the current model for a title of the session and keep it as the
description of the branch, in place of a name such as `session-1234`.
The `branch` list, the fleet list and the fleet search show it. With
TEXT, keep TEXT as the title and send no request. `--summary` also shows
a short summary of the conversation, which is not kept. The keys
`title/prompt`, `title/summary_prompt` and `title/max_chars` shape the
request.


### Arguments

| Argument | Description |
| --- | --- |
| `TEXT` | the title to keep, with no model request |

### Options

| Option | Description |
| --- | --- |
| `-s`, `--summary` | also show a summary of the conversation |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai config

inspect or change the configuration of the branch

**Usage:** `fyai config {approve|changes|delete|describe|edit|effective|export|get|import|keep|proposals|reject|reset|revert|review|schema|set|show|undo|validate} ...`

The configuration is a document stored with each branch. Paths are
slash-separated keys, and values are YAML flow documents; see
`help config-paths`.


### Commands

| Command | Description |
| --- | --- |
| `approve` | apply a proposal of the model |
| `changes` | list the changes of the model |
| `delete` | remove a key |
| `describe` | describe the keys of the configuration |
| `edit` | edit the configuration in an editor |
| `effective` | write the merged configuration |
| `export` | write the configuration to a file |
| `get` | write the value of a key |
| `import` | store a configuration file |
| `keep` | store a temporary change of the model |
| `proposals` | list the changes that wait for you |
| `reject` | drop a proposal of the model |
| `reset` | return to the built-in configuration |
| `revert` | take back a change of the model |
| `review` | show a proposal of the model with its diff |
| `schema` | write the configuration schema |
| `set` | set the value of a key |
| `show` | write the stored configuration |
| `undo` | return to an earlier configuration |
| `validate` | check the configuration against the schema |

With no command, `show` runs.

**See also:** `fyai help config-paths`, `fyai help model`

## fyai config show

write the stored configuration

**Usage:** `fyai config show`

Write the configuration document of the branch as YAML.

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai config effective

write the merged configuration

**Usage:** `fyai config effective`

Write the configuration that this run uses: the branch
configuration, then `--config`, then `--set`. Derived values, such
as the endpoint, are not in it.


### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai config get

write the value of a key

**Usage:** `fyai config get KEY`

Write the value of a key as one line of YAML flow.

### Arguments

| Argument | Description |
| --- | --- |
| `KEY` | the configuration path |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai config set

set the value of a key

**Usage:** `fyai config set KEY VALUE...`

Set a key to a value. The value is parsed as a YAML flow
document and checked against the configuration schema.


### Arguments

| Argument | Description |
| --- | --- |
| `KEY` | the configuration path |
| `VALUE` | the value, as a YAML flow document |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

### Examples

    fyai config set display/theme 'ember:auto'

select a palette theme


## fyai config delete

remove a key

**Usage:** `fyai config delete KEY`

Remove a key from the configuration of the branch.

### Arguments

| Argument | Description |
| --- | --- |
| `KEY` | the configuration path |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai config import

store a configuration file

**Usage:** `fyai config import FILE`

Check a YAML configuration file against the schema and store it as
the configuration of the branch.


### Arguments

| Argument | Description |
| --- | --- |
| `FILE` | the YAML file |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai config reset

return to the built-in configuration

**Usage:** `fyai config reset`

Store an empty configuration on the branch, so every key takes
its built-in default, and drop the settings that this session
changed. The previous configuration stays in the ref log;
`config undo` returns to it.


### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai config undo

return to an earlier configuration

**Usage:** `fyai config undo [N]`

Store the configuration that the branch had N changes ago, 1 by
default. A ref-log entry that moved only the conversation is not
a change. The undo is a change itself: a second `config undo`
returns to where the first started.


### Arguments

| Argument | Description |
| --- | --- |
| `N` | the configuration changes to go back; default 1 |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai config changes

list the changes of the model

**Usage:** `fyai config changes`

List the changes of the configuration or catalogue that the model presented
with the settings tool and that fyai applied: each with its id,
its status, its access, and the keys it changed. The branch keeps
the newest 64.


### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai config proposals

list the changes that wait for you

**Usage:** `fyai config proposals`

List the configuration and catalogue changes that the model presented when nobody could review
them, with their status. `config review ID` shows one with its
diff; `config approve ID` applies it, and `config reject ID` drops
it.


### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai config review

show a proposal of the model with its diff

**Usage:** `fyai config review ID`

Show the pending proposal ID: the diff that fyai makes of it over
the configuration or catalogue in force, and the explanation that the model
wrote, quoted.


### Arguments

| Argument | Description |
| --- | --- |
| `ID` | the id of the proposal, such as p1 |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai config approve

apply a proposal of the model

**Usage:** `fyai config approve ID`

Apply the pending proposal ID. In a session the review panel shows
its diff over the configuration or catalogue in force first; a proposal that is
no longer valid is refused.


### Arguments

| Argument | Description |
| --- | --- |
| `ID` | the id of the proposal, such as p1 |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai config reject

drop a proposal of the model

**Usage:** `fyai config reject ID`

Mark the pending proposal ID rejected. It stays in the list.


### Arguments

| Argument | Description |
| --- | --- |
| `ID` | the id of the proposal, such as p1 |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai config revert

take back a change of the model

**Usage:** `fyai config revert [-f] ID`

Take back change ID of the change log: each key to its value
before the change. A key whose value changed since is a conflict,
and then nothing is taken back; with --force the other keys are.
The revert is a change of its own, and keeps every later change,
as `config undo` does not.


### Arguments

| Argument | Description |
| --- | --- |
| `ID` | the id of the change, such as c1 |

### Options

| Option | Description |
| --- | --- |
| `-f`, `--force` | take back the keys that did not change since |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai config keep

store a temporary change of the model

**Usage:** `fyai config keep ID`

Store a trial change or an older session-only change by ID: each
key goes to the configuration of the branch with the value of
that change, and leaves the session layer.


### Arguments

| Argument | Description |
| --- | --- |
| `ID` | the id of the temporary change, such as c1 |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai config export

write the configuration to a file

**Usage:** `fyai config export [FILE]`

Write the configuration of the branch as YAML to FILE, or to
standard output.


### Arguments

| Argument | Description |
| --- | --- |
| `FILE` | the output file |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai config edit

edit the configuration in an editor

**Usage:** `fyai config edit`

Edit the configuration with $VISUAL or $EDITOR. A session runs the
editor in the work pane and applies the edit when it ends.


### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai config validate

check the configuration against the schema

**Usage:** `fyai config validate`

Check the stored configuration against its JSON Schema.

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai config schema

write the configuration schema

**Usage:** `fyai config schema`

Write the JSON Schema of the configuration document.

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai config describe

describe the keys of the configuration

**Usage:** `fyai config describe [PATH]`

Show a table of the keys below PATH: the type, the constraints,
the default, and the description. With no path, describe the whole
document.


### Arguments

| Argument | Description |
| --- | --- |
| `PATH` | the configuration path |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai view

create and enter separate project filesystem views

**Usage:** `fyai view {apply|cp|create|diff|enter|list|ls|mount|remove|rm|show|sync|unmount|update} ...`

Capture a project into immutable CAS objects and use a separate writable
view. Linux uses OverlayFS; macOS uses a cloned directory with native tools.
Commands in a view do not apply changes to the host until view apply.


### Commands

| Command | Description |
| --- | --- |
| `apply` | apply the changes of a view to the project |
| `cp` | copy files between the project and a view |
| `create` | capture a project and create a named view |
| `diff` | compare recorded filesystem view snapshots |
| `enter` | enter a private filesystem view |
| `list` | list the filesystem views of the active branch |
| `ls` | list the files of a view |
| `mount` | mount a view for read-only inspection |
| `remove` | remove a named filesystem view |
| `rm` | remove files in a view |
| `show` | inspect a named filesystem view |
| `sync` | force a filesystem view to persistent storage |
| `unmount` | unmount the recorded inspection view |
| `update` | replace a view with a fresh host snapshot |

With no command, `list` runs.

## fyai view create

capture a project and create a named view

**Usage:** `fyai view create [--durability POLICY] [--copy-git-objects] [--debug] [--quiet] [--verify] NAME [PROJECT]`

Capture PROJECT, excluding its reserved .fyai directory, and record
a named view on the active branch. Reject unsupported metadata and
observed concurrent changes. No provider credential is required.
The names that start with agent/ belong to the views of sub-agents;
a view cannot be created there.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the name of the separate view |
| `PROJECT` | the project directory to capture; default . |

### Options

| Option | Description |
| --- | --- |
| `--durability POLICY` | select lazy persistence or a durable filesystem barrier; default from view/durability (lazy, durable) |
| `--copy-git-objects` | copy Git object bytes instead of borrowing host inodes; default false |
| `--debug` | show capture progress and the final summary; default false |
| `--quiet` | suppress debug progress and the summary unless an output format is requested; default false |
| `--verify` | independently verify copied bytes and hashes serially before publication; default false |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai view list

list the filesystem views of the active branch

**Usage:** `fyai view list [--full]`

List view names, projects, and states; use --full for stored details.

### Options

| Option | Description |
| --- | --- |
| `--full` | show complete stored view records; default false |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai view show

inspect a named filesystem view

**Usage:** `fyai view show NAME`

Show a view's baseline and latest recorded result identity.

### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the name of the view to inspect |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai view update

replace a view with a fresh host snapshot

**Usage:** `fyai view update [--durability POLICY] [--copy-git-objects] [--debug] [--quiet] [--verify] NAME`

Capture the host project again and replace the named view with a fresh
baseline and empty upper. Discard the view's changes without changing
the host project. Refuse the update while the view is in use.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the name of the view to replace |

### Options

| Option | Description |
| --- | --- |
| `--durability POLICY` | select lazy persistence or a durable filesystem barrier; update inherits the view policy (lazy, durable) |
| `--copy-git-objects` | copy Git object bytes instead of borrowing host inodes; default false |
| `--debug` | show capture progress and the final summary; default false |
| `--quiet` | suppress debug progress and the summary unless an output format is requested; default false |
| `--verify` | independently verify copied bytes and hashes serially before publication; default false |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai view diff

compare recorded filesystem view snapshots

**Usage:** `fyai view diff [-u] [--stat] NAME [OTHER]`

Compare NAME's baseline and recorded result, or the recorded results
of NAME and OTHER. Name a view as NAME:PATH to compare only that path
and what is beneath it, in the way that `view ls`, `view cp` and
`view rm` name a path. The path need not exist on both sides: a file
that was added or removed is selected too. NAME and OTHER can also be a reference such as
HEAD~1 or main@{2}: it stands for the project state that its ref-log
entry recorded (see view/track_project). A reference alone is compared
with the head of the branch. Skip .git and .fyai. Show a unified patch, including
binary changes, or a changed-path list with --stat. Output formats
return structured content and metadata changes with the patch.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the view or reference to compare |
| `OTHER` | compare against the recorded result of this view or reference |

### Options

| Option | Description |
| --- | --- |
| `-u`, `--unified` | write unified rows, coloured on a terminal; default false |
| `--stat` | list changed paths instead of emitting a unified patch; default false |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai view apply

apply the changes of a view to the project

**Usage:** `fyai view apply [--dry-run] [--base BASE] [--to DIR] NAME [PATH...]`

Take the changes that NAME recorded, from its baseline to its result,
and write them into the project. NAME can be a reference such as
main@{2}, which stands for the project state that its ref-log entry
recorded; the change is then from BASE, or from the head of the
branch, to that state. Name BASE before NAME. A path that the project still has
as the baseline had it takes the result. A path that already equals
the result is left as it is. A path that the project and the view
changed differently is a conflict: it is reported and not changed.
Name paths to apply only those and what is beneath them. Skip .git
and .fyai. A written file gets the time of the write. The view stays
unchanged; update it to compare again. With --to DIR the changes are
written to DIR instead of the project, and are checked against the
baseline in the same way; the view does not record them as applied.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the view or reference whose changes to apply |
| `PATH` | the paths to apply, relative to the project; omit to apply every change |

### Options

| Option | Description |
| --- | --- |
| `--dry-run` | report what would change and write nothing; default false |
| `--base BASE` | the view or reference that the change starts from |
| `--to DIR` | write the changes to this directory instead of the project |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai view remove

remove a named filesystem view

**Usage:** `fyai view remove NAME`

Remove the named view from the active branch. Keep CAS objects and
cached runtime files for retained history and garbage collection.
Refuse removal while a command is using the view or it is mounted.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the filesystem view to remove |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai view ls

list the files of a view

**Usage:** `fyai view ls [-a] NAME[:PATH]...`

List what a view holds, from the result that it recorded: nothing is
mounted. Name a path as NAME:PATH, in the way that scp names a file of a
host. A directory lists its entries by name, in the order of ls, and a
file lists itself; NAME, NAME:/ and NAME:. are the root of the view. As
ls does, a name that starts with a dot is left out unless --all is given,
which also lists . and .. . A path that the view does not have is an
error.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME[:PATH]` | the views and paths to list, as NAME or NAME:PATH |

### Options

| Option | Description |
| --- | --- |
| `-a`, `--all` | list the names that start with a dot, and . and ..; default false |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

### Examples

    fyai view ls session:src

list the directory src of the view session

    fyai view ls -a session:/

list the root of the view session, the names with a dot included


## fyai view rm

remove files in a view

**Usage:** `fyai view rm [-f] NAME:PATH...`

Remove paths, and what they hold, in a view. Name each as NAME:PATH. The
view records the result, so `view apply` removes the same paths from the
project. The project is not changed. A path that the view does not have
is an error, unless --force. The names .git and .fyai are never removed.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME:PATH` | the paths to remove, each as NAME:PATH |

### Options

| Option | Description |
| --- | --- |
| `-f`, `--force` | ignore a path that the view does not have; default false |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

### Examples

    fyai view rm session:build session:doc/old.md

remove a directory and a file of the view session


## fyai view cp

copy files between the project and a view

**Usage:** `fyai view cp SOURCE... DESTINATION...`

Copy paths between the project and a view. Name the view side as NAME:PATH,
in the way that scp names a file of a host; the other side is a path of the
project, whatever the current directory is. The sources are all of the
project, or all of one view, and the destination is the other. A directory
is copied with what it holds, and a path that exists is replaced. A
destination that ends in a slash, or is . (the top of the project or of the
view), is a directory that takes the sources by their names; any other
destination is the new name of one source. Copying
into a view records the result there, and the project is not changed.
Copying to the project replaces its files with no check of what they
held; `view apply` is the copy that compares them. Regular files,
directories and symbolic links are copied, and the names .git and .fyai
are not. A path that begins with a view name and a colon, but is a path
of the project, is written with a leading ./


### Arguments

| Argument | Description |
| --- | --- |
| `SOURCE... DESTINATION` | the sources, then the destination |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

### Examples

    fyai view cp src/main.c session:src/

put the file of the project in the directory src of the view

    fyai view cp session:src/main.c src/main.c

replace the file of the project with the one of the view

    fyai view cp session:notes.txt .

copy the file of the view to the top of the project


## fyai view sync

force a filesystem view to persistent storage

**Usage:** `fyai view sync NAME`

Flush the view's CAS objects and backing files before recording that
its current snapshot is synchronized. Keep its configured durability
policy. Refuse synchronization while a command is using the view.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the filesystem view to synchronize |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai view mount

mount a view for read-only inspection

**Usage:** `fyai view mount NAME PATH`

Mount the named view at an empty directory for inspection and comparison.
The read-only mount persists in the current mount namespace until unmount.
Mount privileges are required; rootless inspection can use an explicitly
started unshare -Urnm sh session. Unmount before entering or updating.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the view to inspect |
| `PATH` | an empty mount directory, created when absent |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai view unmount

unmount the recorded inspection view

**Usage:** `fyai view unmount NAME`

Verify the recorded namespace, mount IDs, and source before releasing
the inspection mount. Busy mounts are retained. Run in the namespace
that owns the mount and unmount before leaving a rootless inspection shell.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the mounted view to release |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai view enter

enter a private filesystem view

**Usage:** `fyai view enter [--verify] [--lockdown] [--profile PROFILE] NAME [COMMAND...]`

Mount the named view in private namespaces and start a shell in its project
directory, or execute the remaining command arguments directly. Standard
input, output, and error are inherited on the CLI. In a session, open
the command or shell in a terminal tile. Record the result in CAS on exit.
The host project stays separate. Linux uses user namespaces, OverlayFS,
and Landlock. On macOS, standalone commands use a cloned directory at
a different absolute path, with Seatbelt confinement. Session entry,
--profile, and --lockdown are not supported on macOS.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the name of the view to enter |
| `COMMAND` | the command and arguments to execute; omit to start a shell |

### Options

| Option | Description |
| --- | --- |
| `--verify` | independently verify copied bytes and hashes serially before publication; default false |
| `--lockdown` | confine the command as a tool of a session under /session sandbox profile lockdown, for this run only; the same as --profile lockdown; default false |
| `--profile PROFILE` | confine the command by the named sandbox profile, for this run only, as a tool of a session under /session sandbox profile NAME is confined |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai cast

play or inspect a recording of a session

**Usage:** `fyai cast {grep|info|markers|play|screen} ...`

In a session, `/cast start` records the screen of this session to a file
and `/cast stop` ends it; the header shows `● rec` meanwhile. A key bound
to `fyai.cast.toggle` does the same (`display/keys`). The file is the next
free name of `display/record_file`, `fyai-record-001.cast` by default,
and the recording is for `fyai cast play` and `fyai cast screen`.

A recording is the file that `--cast FILE` writes: what the terminal
showed, and markers of what the program did. `play` shows it again in
this terminal, `markers` lists the markers with their time, and `info`
shows the header, which says what the program knew when it started.
`screen` and `grep` play it into a screen model, for a test or a
script: `screen` writes the screen at a marker, and `grep` finds text
that the screen showed.


### Commands

| Command | Description |
| --- | --- |
| `grep` | find text that a recording showed |
| `info` | show the header of a recording |
| `markers` | list the markers of a recording |
| `play` | play a recording in this terminal |
| `screen` | show the screen of a recording at a marker or at the end |

**See also:** `fyai help list`

## fyai cast play

play a recording in this terminal

**Usage:** `fyai cast play [--speed N] [--idle-limit SECONDS] [--plain] FILE`

On a terminal, open a player on the alternate screen: space plays and
pauses, the arrows step a second (with shift, ten), up and down change
the speed, `[` and `]` jump to the previous and the next marker, `,` and
`.` step a frame, `e` lists the markers, `c` shows the controls, and `q`
or Escape leaves. A key or a click shows the controls, which go after a
time with no input. The mouse works: a click on the timeline seeks, a
click on a control acts, and the wheel moves through the recording.
With `--plain`, or when the output is a pipe, write the recording to
the output with the timing that it has instead. A pause longer than
`--idle-limit` is shortened to it, and ^C stops and puts the terminal
back as it was.


### Arguments

| Argument | Description |
| --- | --- |
| `FILE` | the recording |

### Options

| Option | Description |
| --- | --- |
| `--speed N` | how fast to play; 2 is twice as fast; default 1 |
| `--idle-limit SECONDS` | the longest pause in seconds, 0 for no limit; default 2 |
| `--plain` | write the bytes with their timing, with no controls |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai cast markers

list the markers of a recording

**Usage:** `fyai cast markers FILE`

List each marker of the recording with the time at which it was recorded.

### Arguments

| Argument | Description |
| --- | --- |
| `FILE` | the recording |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai cast info

show the header of a recording

**Usage:** `fyai cast info FILE`

Show the size, the time and the command of the recording, and what the program knew when it started.

### Arguments

| Argument | Description |
| --- | --- |
| `FILE` | the recording |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai cast screen

show the screen of a recording at a marker or at the end

**Usage:** `fyai cast screen [--at MARKER] [--time SECONDS] [--mask PATTERN] [--text] FILE`

Play the recording into the screen model of the PTY driver, without
the timing, and write the screen as it was when the marker `--at` was
recorded, or at the end. A marker is named by its whole label, or by
the label up to a colon: `step 7` is the marker of step 7 of a PTY
script, which is recorded before the step acts. `--time` stops at a
time instead, such as one that `cast grep` showed. A program that
leaves the alternate screen at its end leaves it blank, so the end
is rarely the screen to look at. The screen is written
as a checkpoint (see doc/pty-driver.md): the rows that left the top,
the rows, their styles and the cursor. A `--mask` pattern hides the
text that differs by design. With `--text`, write only the text of
each row.


### Arguments

| Argument | Description |
| --- | --- |
| `FILE` | the recording |

### Options

| Option | Description |
| --- | --- |
| `--at MARKER` | the marker at which to stop |
| `--time SECONDS` | the time in seconds at which to stop, as `cast markers` and `cast grep` show it |
| `--mask PATTERN` | an extended regular expression whose matches are written as '?' |
| `--text` | write only the text of the rows |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai cast grep

find text that a recording showed

**Usage:** `fyai cast grep [--from MARKER] [--to MARKER] [--whole] FILE TEXT`

Play the recording into the screen model of the PTY driver, without
the timing, and look for TEXT after each output: on the screen, in a
row that left the top, or in a row that an erase removed. Text that
was shown and drawn over still counts. `--from` and `--to` bound the
search with markers, named as for `cast screen`; what left the screen
before `--from` does not count. Show the time and the last marker at
which TEXT was found, or fail.


### Arguments

| Argument | Description |
| --- | --- |
| `FILE` | the recording |
| `TEXT` | the text to find |

### Options

| Option | Description |
| --- | --- |
| `--from MARKER` | the marker at which to start |
| `--to MARKER` | the marker at which to stop |
| `--whole` | a row must hold TEXT alone, with the blanks at its ends removed |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai sandbox

show, list or enter the sandbox profiles

**Usage:** `fyai sandbox {apparmor|edit|enter|layers|policy|profiles|show} ...`

Show the policy of a sandbox profile, list the profiles and layers, or
run a command under one. The profile of the configuration is
`sandbox_profile`, and `none` confines nothing; `edit` edits the whole
configuration. `sandbox_profiles` defines the profiles, and each one
consists of layers of `sandbox_layers`. In a session, `/session sandbox
profile` and `/session sandbox layer` change the sandbox of the session
instead.


### Commands

| Command | Description |
| --- | --- |
| `apparmor` | write the AppArmor profile that lets fyai make user namespaces |
| `edit` | edit the configuration in an editor |
| `enter` | run a command or a shell under a sandbox profile |
| `layers` | list the sandbox layers |
| `policy` | write the policy of a sandbox profile |
| `profiles`, `list` | list the sandbox profiles |
| `show`, `get` | show a sandbox profile as the stack of its layers |

With no command, `show` runs.

**See also:** `fyai help config`

## fyai sandbox show

show a sandbox profile as the stack of its layers

**Usage:** `fyai sandbox show [PROFILE]`

**Aliases:** `get`

Show what each layer of PROFILE does, in the order in which they
apply, with the layers of `sandbox_layer` last, and then the policy
that results. Without PROFILE, show that of the configuration. It
needs no project; `sandbox profiles` lists the names, and `sandbox
policy` writes the policy as YAML.


### Arguments

| Argument | Description |
| --- | --- |
| `PROFILE` | the profile to show |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai sandbox policy

write the policy of a sandbox profile

**Usage:** `fyai sandbox policy [PROFILE]`

Write the policy that PROFILE resolves to as YAML, as a tool gets it:
the `extends` chain and the layers applied, those of `sandbox_layer`
last, the placeholders expanded, and the built-in profiles included. Without PROFILE, write that of the
configuration. It needs no project; `sandbox profiles` lists the names.


### Arguments

| Argument | Description |
| --- | --- |
| `PROFILE` | the profile to show |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai sandbox apparmor

write the AppArmor profile that lets fyai make user namespaces

**Usage:** `fyai sandbox apparmor`

Write an AppArmor profile for this binary to standard output. Ubuntu 24.04
and later let only a program that a profile names make a user namespace,
and a sandboxed tool needs one to hide the project arena. Without it a tool
cannot create files in the project root. Install the profile with
`fyai sandbox apparmor | sudo tee /etc/apparmor.d/fyai` and
`sudo apparmor_parser -r /etc/apparmor.d/fyai`. The profile grants that
permission and confines nothing else. The other fix is to install
bubblewrap with its AppArmor profile; see `sandbox_cover` and
doc/apparmor-userns.md.


### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai sandbox profiles

list the sandbox profiles

**Usage:** `fyai sandbox profiles`

**Aliases:** `list`

List the sandbox profiles: `none`, which confines nothing, the built-in
`dev` and `lockdown`, and those of `sandbox_profiles`. The
list follows the stored configuration when there is a project with an
arena, else the built-in profiles. The mark shows the profile that
`sandbox enter` uses when none is named.


### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai sandbox layers

list the sandbox layers

**Usage:** `fyai sandbox layers`

List the sandbox layers: the built-in ones and those of
`sandbox_layers`. A layer is a narrow piece of policy, such as the
network ports of the package registries, that a profile names in
`layers` and that `sandbox_layer` adds to the selected profile. The
mark and the use column show the layers in force: through the
profile, or through `sandbox_layer`, which `/session sandbox layer` changes.


### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai sandbox enter

run a command or a shell under a sandbox profile

**Usage:** `fyai sandbox enter [--profile PROFILE] [COMMAND...]`

Run COMMAND, or a shell when there is none, confined as a tool of a
session is: the same Landlock rules, the same seccomp filter where the
kernel has no Landlock UDP rights, and the same environment with the
credentials removed. The sandbox is PROFILE when it is given. Else it is
the sandbox of the stored configuration, when there is a project with an
arena and that configuration enables one. Else it is the built-in `dev`
profile, so the command needs no project and no stored state. Standard
input, output and error are inherited, and the exit status is that of
the command. Status 126 says that the sandbox could not be applied, and
127 that the command could not be started. Use it to see what a tool
sees.


### Arguments

| Argument | Description |
| --- | --- |
| `COMMAND` | the command and arguments to execute; omit to start a shell |

### Options

| Option | Description |
| --- | --- |
| `--profile PROFILE` | the sandbox profile, for this run only |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai sandbox edit

edit the configuration in an editor

**Usage:** `fyai sandbox edit`

Edit the configuration with $VISUAL or $EDITOR.

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai catalog

inspect or change the model catalogue of the branch

**Usage:** `fyai catalog {delete|edit|export|get|import|list|refresh|reset|schema|set|show|sync|tools|update|validate} ...`

The catalogue lists the providers, their endpoints, and the models
they offer. Each branch owns its catalogue. A path is slash-separated;
an item of a list is named by its name, such as
`providers/openai/models/gpt-5`, and an offering also by the id its
provider gives it. A '/' in a name is written `~1` and a '~' `~0`:
`providers/fireworks/models/accounts~1fireworks~1models~1glm-5p3`.


### Commands

| Command | Description |
| --- | --- |
| `delete` | remove the value at a path |
| `edit` | edit the catalogue in an editor |
| `export` | write the catalogue to a file |
| `get` | write the value at a path |
| `import` | store a catalogue file |
| `list` | list the models or the providers |
| `refresh` | refresh a provider from its model list |
| `reset` | return to the embedded catalogue |
| `schema` | write the catalogue schema |
| `set` | set the value at a path |
| `show` | summarize the catalogue |
| `sync` | take the changes of the built-in catalogue |
| `tools` | list the tools of a coding agent |
| `update` | update the catalogue from the providers |
| `validate` | check the catalogue against the schema |

With no command, `show` runs.

**See also:** `fyai help model`, `fyai help config`

## fyai catalog show

summarize the catalogue

**Usage:** `fyai catalog show`

Show a summary of the catalogue of the branch.

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai catalog list

list the models or the providers

**Usage:** `fyai catalog list [--available] [WHAT]`

List catalogue models or providers with their credential availability.

### Arguments

| Argument | Description |
| --- | --- |
| `WHAT` | what to list (models, providers); default models |

### Options

| Option | Description |
| --- | --- |
| `--available` | list only providers that can run here, or their models |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai catalog tools

list the tools of a coding agent

**Usage:** `fyai catalog tools [--full] [AGENT]`

List the tools of the coding agents of the catalogue.

### Arguments

| Argument | Description |
| --- | --- |
| `AGENT` | the agent |

### Options

| Option | Description |
| --- | --- |
| `--full` | show the complete tool descriptions |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai catalog get

write the value at a path

**Usage:** `fyai catalog get PATH`

Write the value at a path of the catalogue as YAML.

### Arguments

| Argument | Description |
| --- | --- |
| `PATH` | the catalogue path |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai catalog set

set the value at a path

**Usage:** `fyai catalog set PATH VALUE...`

Set the value at a path. The value is a YAML flow document; the
catalogue is checked against its schema before it is stored.


### Arguments

| Argument | Description |
| --- | --- |
| `PATH` | the catalogue path |
| `VALUE` | the value, as a YAML flow document |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai catalog delete

remove the value at a path

**Usage:** `fyai catalog delete PATH`

Remove the value at a path of the catalogue.

### Arguments

| Argument | Description |
| --- | --- |
| `PATH` | the catalogue path |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai catalog import

store a catalogue file

**Usage:** `fyai catalog import FILE`

Check a catalogue file against the schema and store it.

### Arguments

| Argument | Description |
| --- | --- |
| `FILE` | the catalogue file |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai catalog export

write the catalogue to a file

**Usage:** `fyai catalog export [FILE]`

Write the catalogue as YAML to FILE, or to standard output.

### Arguments

| Argument | Description |
| --- | --- |
| `FILE` | the output file |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai catalog edit

edit the catalogue in an editor

**Usage:** `fyai catalog edit`

Edit the catalogue with $VISUAL or $EDITOR. A session runs the
editor in the work pane and applies the edit when it ends.


### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai catalog validate

check the catalogue against the schema

**Usage:** `fyai catalog validate`

Check the catalogue of the branch against its schema.

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai catalog schema

write the catalogue schema

**Usage:** `fyai catalog schema`

Write the JSON Schema of the catalogue.

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai catalog reset

return to the embedded catalogue

**Usage:** `fyai catalog reset`

Remove the catalogue of the branch; the embedded one applies.

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai catalog sync

take the changes of the built-in catalogue

**Usage:** `fyai catalog sync`

Merge what changed in the built-in catalogue since the branch copied
it, such as new models. A value that both changed stays as the branch
has it. A session uses the catalogue of the program that runs it.


### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai catalog update

update the catalogue from the providers

**Usage:** `fyai catalog update [--curated] [--provider NAME] [PROVIDER...]`

Run `catalog_update/command` and store its output. The program
keeps only the credentials that `catalog_update/credentials`
names. A session runs it in the work pane.


### Arguments

| Argument | Description |
| --- | --- |
| `PROVIDER` | update only these providers |

### Options

| Option | Description |
| --- | --- |
| `--curated` | keep only the curated models |
| `--provider NAME` | update only this provider |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai catalog refresh

refresh a provider from its model list

**Usage:** `fyai catalog refresh [PROVIDER]`

Fetch PROVIDER's `models_url` list and replace that provider's
offerings with the chat models it lists. The provider API key is
sent only when the catalogue says the list needs one (`models_key`),
and only to an address under the provider root. No conversation
identity is sent. A list that only names models keeps the price and
description of each offering, and leaves out a model that the
catalogue does not know (`--output json` names those, and the removed
ones). A failed fetch or validation leaves the catalogue unchanged.
With no PROVIDER, the provider of the selected model is used.


### Arguments

| Argument | Description |
| --- | --- |
| `PROVIDER` | the provider to refresh |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai schema

export the schemas that fyai supports

**Usage:** `fyai schema [--surface SURFACE] [WHAT]`

Write a schema document. `commands` gives the commands of one surface
with their descriptions and the JSON Schema of their arguments, so a
front end offers them without a list of its own. `config` gives the
schema of the configuration and `catalog` the schema of the catalogue.
Each command names its surfaces and its flags. The hidden commands
and options are left out. Use `--output json` for JSON.


### Arguments

| Argument | Description |
| --- | --- |
| `WHAT` | the schema to write (commands, config, catalog); default commands |

### Options

| Option | Description |
| --- | --- |
| `--surface SURFACE` | the surface whose commands are written; `all` writes every command and names its surfaces in each  (cli, session, all); default all |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

**See also:** `fyai help config`, `fyai help catalog`

## fyai history

show the conversation of the branch

**Usage:** `fyai history [--first N] [--last N] [--range A,B] [--raw] [--tool-detail MODE] [SELECTION...]`

**Aliases:** `transcript`, `display`

Render the stored conversation: the exchanges, the tool calls, and
their results. Select the exchanges with `--first N`, `--last N`, or
`--range A,B` (from 0, inclusive), or in a session with `all`,
`first N`, `last N`, or `range A,B`.

With `--output json` or `--output yaml`, write each stored message as
one document, as it streams.


### Arguments

| Argument | Description |
| --- | --- |
| `SELECTION` | all, first N, last N, or range A,B |

### Options

| Option | Description |
| --- | --- |
| `--first N` | the first N exchanges |
| `--last N` | the last N exchanges |
| `--range A,B` | the exchanges A to B, from 0, inclusive |
| `--raw` | write the Markdown source, not the rendering |
| `--tool-detail MODE` | how much of each tool result to show (none, brief, default, full) |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

### Examples

    fyai history --last 2

show the last two exchanges

    fyai history --output json

write the messages as JSON Lines


**See also:** `fyai help output`

## fyai auth

manage the subscription login of a provider

**Usage:** `fyai auth [PROVIDER] {accounts|info|login|logout|status|usage} ...`

Manage the machine-local ChatGPT subscription credentials. PROVIDER
names the subscription provider. Login and status support only
`openai`; `usage` also supports a provider whose catalogue entry has
a `usage_url`.


### Commands

| Command | Description |
| --- | --- |
| `accounts` | list saved ChatGPT registrations |
| `info` | show the subscription and the account |
| `login` | sign in to the subscription |
| `logout` | sign out and remove the credentials |
| `status` | show the login and the health of the credentials |
| `usage` | show recorded usage and subscription settings |

### Arguments

| Argument | Description |
| --- | --- |
| `PROVIDER` | the subscription provider; default openai |

With no command, `status` runs.

**See also:** `fyai help api-key`

## fyai auth status

show the login and the health of the credentials

**Usage:** `fyai auth status`

Show the login and the health of the stored credentials.

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai auth info

show the subscription and the account

**Usage:** `fyai auth info`

Show the details of the subscription and the account.

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai auth usage

show recorded usage and subscription settings

**Usage:** `fyai auth usage`

Show the usage meters of the subscription of the named or selected
provider (ChatGPT, `claude-code` or `opencode-go`), else the token
totals of the selected conversation. The ChatGPT settings link is
shown only for that subscription.


### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai auth login

sign in to the subscription

**Usage:** `fyai auth login [--device-code] [--account CLIENT_ID] [--new-account] [--no-browser] [--manual]`

Register fyai and authorize ChatGPT plan usage with a browser and
a loopback callback. Reuse the active registration, select one with
`--account`, or add one with `--new-account`. `--no-browser` writes
the URL; `--manual` reads a complete pasted redirect URL. Device-code
registration is not supported. `^C` or Escape cancels.


### Options

| Option | Description |
| --- | --- |
| `--device-code` | reject the unsupported legacy device-code flow |
| `--account CLIENT_ID` | reuse the issued client ID of a saved account |
| `--new-account` | register another ChatGPT account or workspace |
| `--no-browser` | write the URL and start no browser |
| `--manual` | paste the complete redirect URL back without a local browser |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai auth accounts

list saved ChatGPT registrations

**Usage:** `fyai auth accounts`

List saved accounts and workspace registrations without tokens.

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai auth logout

sign out and remove the credentials

**Usage:** `fyai auth logout`

Revoke the login when the provider allows it, and remove the local
tokens. Keep the client registration and host ID for later sign-in.


### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai inbox

list the deliveries that wait in a branch, or add one

**Usage:** `fyai inbox {add|list} ...`

The deliveries that a session accepts for its branch wait in the inbox
of the branch until a turn takes them (`help events`). Each lane, one
writer, numbers its deliveries; the fence of a lane is the last that a
turn took, and a delivery past it waits. `inbox list` shows what waits;
`inbox add` writes a delivery as another writer of the branch would, so
that a session that runs the branch, or starts on it later, takes it.


### Commands

| Command | Description |
| --- | --- |
| `add` | add a delivery to the inbox of a branch |
| `list` | list the deliveries that wait, or the fences |

With no command, `list` runs.

## fyai inbox list

list the deliveries that wait, or the fences

**Usage:** `fyai inbox list [--fences] [--cursors] [BRANCH]`

List the deliveries of the inbox of BRANCH (the current one) that no
turn has taken, as the published root has them. With `--fences`,
list the fence of each lane instead; with `--cursors`, the cursor
that the branch holds for each source that sends events again.


### Arguments

| Argument | Description |
| --- | --- |
| `BRANCH` | the branch (default the current one) |

### Options

| Option | Description |
| --- | --- |
| `--fences` | list the fence of each lane |
| `--cursors` | list the cursor of each source |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai inbox add

add a delivery to the inbox of a branch

**Usage:** `fyai inbox add [--received TIME] BRANCH LANE TEXT...`

Add TEXT to the inbox of BRANCH, a stored branch, as a delivery of
the lane LANE, which names the writer. The next seq of the lane is
taken in the root that the publish wins on; a lost race reads the
root again. The head of the branch does not move. A session that
runs the branch takes the delivery as an event the next time it
follows the branch, and one that starts later takes it at its
first look. `--received` says when it was received, so that a
delivery that waited can be planted: epoch seconds, or a time
before now such as `-90s`, `-30min`, `-3h` or `-2d`. The model is
told of a delivery that waited past `events.stale`, and does not
get one that waited past `events.max_age`.


### Arguments

| Argument | Description |
| --- | --- |
| `BRANCH` | the stored branch |
| `LANE` | the lane, which names the writer |
| `TEXT` | the text for the model |

### Options

| Option | Description |
| --- | --- |
| `--received TIME` | when it was received: epoch seconds, or -90s, -30min, -3h, -2d (default now) |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai mcp

inspect and control the MCP servers

**Usage:** `fyai mcp {oauth} ...`

In a session, show the MCP servers, sign in to or out of one, turn
them all on or off, or make an event of an event source. A verb
imports the OAuth client of a server.


### Commands

| Command | Description |
| --- | --- |
| `oauth` | manage the OAuth clients of MCP servers |

## fyai mcp oauth

manage the OAuth clients of MCP servers

**Usage:** `fyai mcp oauth {import-client} ...`

Manage the pre-registered OAuth clients of MCP servers.

### Commands

| Command | Description |
| --- | --- |
| `import-client` | import a pre-registered OAuth client |

## fyai mcp oauth import-client

import a pre-registered OAuth client

**Usage:** `fyai mcp oauth import-client --endpoint URL --scope SCOPE [--secret-env NAME] [--force] NAME FILE`

Import the OAuth client of the server NAME from FILE. The
client secret goes to the machine-local secret store;
`--secret-env` stores a reference to a variable instead.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the server |
| `FILE` | the client file |

### Options

| Option | Description |
| --- | --- |
| `--endpoint URL` | the endpoint of the server |
| `--scope SCOPE` | an OAuth scope to request |
| `--secret-env NAME` | store a reference to this variable |
| `--force` | replace an existing server |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai resume

resume another session

**Usage:** `fyai resume [--all] [--last] [SESSION]`

**Aliases:** `switch`

Continue a stored session, selected for this invocation: HEAD does
not move, and the working directory does not change. SESSION names
it; with none, the picker selects. `--last` resumes the session
updated last. The sessions that started in this directory are
offered; `--all` offers every one. A session that a server runs is
joined. The session that this command leaves goes on at a server when it
does work, and ends when it is idle.


### Arguments

| Argument | Description |
| --- | --- |
| `SESSION` | the session |

### Options

| Option | Description |
| --- | --- |
| `--all` | offer the sessions of every directory |
| `--last` | resume the session updated last |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai page

show and review the page of the screen

**Usage:** `fyai page {review} ...`

Show the page that draws the screen, or paint and name its areas to
see which part of the page document draws which rows.


### Commands

| Command | Description |
| --- | --- |
| `review` | draw a sample page with its areas painted and named |

## fyai page review

draw a sample page with its areas painted and named

**Usage:** `fyai page review [--width N] [--height N] [--page FILE] [SAMPLE]`

Render the page document with the state SAMPLE, give each area a
colour and its name, and list the areas. The slots are empty: a
sample has no transcript, tiles, or prompt to draw in them. The
document is the embedded one, or the file of --page, which must
load as display/page does.


### Arguments

| Argument | Description |
| --- | --- |
| `SAMPLE` | the state of the page (prompt, question, popup); default prompt |

### Options

| Option | Description |
| --- | --- |
| `--width N` | the columns of the page; default 80 |
| `--height N` | the rows of the page; default 24 |
| `--page FILE` | the page document to review, in place of the embedded one |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai todo

show or clear the todo list of the branch

**Usage:** `fyai todo {clear|show} ...`

The todo list is branch state, as the configuration is: `todo_write`
replaces it, `todo` shows it, and `todo clear` drops it. A sub-agent
branch inherits a copy of the list of its parent.


### Commands

| Command | Description |
| --- | --- |
| `clear` | drop the todo list |
| `show`, `list` | show the todo list |

With no command, `show` runs.

## fyai todo show

show the todo list

**Usage:** `fyai todo show`

**Aliases:** `list`

Show the todo list of the branch.

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai todo clear

drop the todo list

**Usage:** `fyai todo clear`

Drop the todo list of the branch.

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai skill

import, show, or remove the skills of the branch

**Usage:** `fyai skill {disable|edit|enable|exec|export|files|import|list|new|remove|show} ...`

A skill is a SKILL.md with its supporting files: instructions that the
model loads with the `skill` tool when a task needs them, or that you
run with `/NAME ARGS`. Skills are branch state, as the configuration is:
`skill import` reads them into the store of the branch, and a new
session, a new branch, and a sub-agent take them with the
configuration. Nothing is read from the filesystem until you import it.


### Commands

| Command | Description |
| --- | --- |
| `disable` | keep skills stored but unused |
| `edit` | edit a skill in an editor |
| `enable` | let the model and /NAME run skills again |
| `exec` | run a skill as a turn |
| `export` | write a skill, or one of its files, to a directory |
| `files` | list the supporting files of a skill |
| `import` | store skills, or a supporting file, from the filesystem |
| `list` | list the skills |
| `new` | write a new skill in an editor |
| `remove`, `rm` | remove skills, or a supporting file |
| `show` | show a skill |

With no command, `list` runs.

## fyai skill list

list the skills

**Usage:** `fyai skill list`

List the skills of the branch.

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai skill show

show a skill

**Usage:** `fyai skill show NAME [FILE]`

Show the SKILL.md of a skill as it is stored, or one of its
supporting files.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the skill |
| `FILE` | a supporting file of the skill |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai skill import

store skills, or a supporting file, from the filesystem

**Usage:** `fyai skill import [--claude SCOPE] [-f] [--into NAME] [--as FILE] [PATH]`

Read the skill at PATH into the store of the branch: a SKILL.md, a
directory that holds one, or a directory of such directories. The
text files beside SKILL.md are stored with it. The front matter is
checked against the skill schema. With `--into NAME`, PATH is one
text file that is stored as a supporting file of that skill, under
its base name or the path that `--as` gives.

`--claude SCOPE` takes no PATH: it imports the skills of Claude
Code. `project` reads .claude in the current directory, `user` reads
$CLAUDE_CONFIG_DIR or ~/.claude with the skills that claude.ai
synced, `plugins` reads the installed plugins, each skill named
after its plugin as PLUGIN-NAME, and `all` reads them in that order.
A skills directory gives a skill per SKILL.md, and a commands
directory a skill per Markdown file. The first source of a name
wins. A file that cannot be read is skipped with a warning.

PATH `mcp:SERVER:NAME` stores the skill NAME of a connected MCP
server as a skill of the branch.


### Arguments

| Argument | Description |
| --- | --- |
| `PATH` | the SKILL.md or the directory, or mcp:SERVER:NAME |

### Options

| Option | Description |
| --- | --- |
| `--claude SCOPE` | import the skills and commands of Claude Code (project, user, plugins, all) |
| `-f`, `--force` | replace a stored skill of the same name |
| `--into NAME` | store the file PATH as a supporting file of this skill |
| `--as FILE` | the relative path of the supporting file (with --into) |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai skill remove

remove skills, or a supporting file

**Usage:** `fyai skill remove [--file FILE] NAME...`

**Aliases:** `rm`

Remove skills from the store of the branch. With `--file`, remove
that supporting file of the one skill named.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the skills |

### Options

| Option | Description |
| --- | --- |
| `--file FILE` | remove this supporting file of the skill |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai skill new

write a new skill in an editor

**Usage:** `fyai skill new NAME`

Open $VISUAL or $EDITOR on a SKILL.md template for a new skill, and
store the skill when the editor ends. A session runs the editor in
the work pane. A text that the skill schema refuses is kept in its
file, which the error names.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the name of the new skill |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai skill edit

edit a skill in an editor

**Usage:** `fyai skill edit NAME [FILE]`

Open $VISUAL or $EDITOR on the SKILL.md of a skill, or on one of its
supporting files, and store the edit when the editor ends. A file
that the skill does not hold yet is added. The front matter is
checked as an import checks it; a text that fails is kept in its
file, which the error names.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the skill |
| `FILE` | a supporting file of the skill, instead of SKILL.md |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai skill exec

run a skill as a turn

**Usage:** `fyai skill exec NAME [ARGS...]`

Run the skill NAME with ARGS as a turn of the conversation, as
/NAME ARGS does. Use it for a skill whose name a command takes, and
on the command line, where it runs one turn.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the skill |
| `ARGS` | the arguments of the skill |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai skill enable

let the model and /NAME run skills again

**Usage:** `fyai skill enable NAME...`

Enable skills that `skill disable` disabled.

### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the skills |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai skill disable

keep skills stored but unused

**Usage:** `fyai skill disable NAME...`

Disable skills: they stay stored, but the model does not see them
and /NAME does not run them. The state belongs to the branch, not to
the SKILL.md, and an export leaves it out.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the skills |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai skill files

list the supporting files of a skill

**Usage:** `fyai skill files NAME`

List the supporting files of a skill with their sizes.

### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the skill |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai skill export

write a skill, or one of its files, to a directory

**Usage:** `fyai skill export [--file FILE] NAME DIR`

Write the SKILL.md and the supporting files of a skill under DIR. A
file that exists is not replaced. With `--file`, write that
supporting file alone, as DIR/FILE; a DIR of `-` writes it to
standard output as it stands.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the skill |
| `DIR` | the directory to write, or - for standard output |

### Options

| Option | Description |
| --- | --- |
| `--file FILE` | write this supporting file alone |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai image

attach an image to the next message

**Usage:** `fyai image {add|clear|list|paste} ...`

Attach an image to the next message the model reads. An attachment is
sent whole, so it is bounded by `media/max_bytes`, and one message
carries at most `media/max_per_message` of them. The message holds
the bytes, so they are kept in the arena with the conversation. A path
that starts with `~/` is under the home directory, here and wherever
a command takes the path of an attachment.

A path in a typed line is text, unless `@` comes before it: `@PATH`
attaches the file as `attach` does. An image also enters through
`image add`, through `image paste`, or through an option that names
it.


### Commands

| Command | Description |
| --- | --- |
| `add` | attach an image from a file |
| `clear` | drop the images that wait for the next message |
| `list` | list the images that wait for the next message |
| `paste` | attach the image in the clipboard |

## fyai image add

attach an image from a file

**Usage:** `fyai image add [--media-type TYPE] [--name NAME] PATH`

Attach the image in PATH to the next message. The type is read from
the bytes; a stated type that does not match them is an error.


### Arguments

| Argument | Description |
| --- | --- |
| `PATH` | the file that holds the image |

### Options

| Option | Description |
| --- | --- |
| `--media-type TYPE` | the type of the image; read from the bytes when not given |
| `--name NAME` | what to call the image; the file name when not given |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

### Examples

    fyai image add shot.png

attach shot.png to the next message


## fyai image paste

attach the image in the clipboard

**Usage:** `fyai image paste [--name NAME]`

Attach the image held in the system clipboard to the next message.
No escape sequence reads a clipboard, so this runs a helper: set
`media/clipboard_command`, else `wl-paste`, `xclip`, `xsel`, or
`pngpaste` is used.


### Options

| Option | Description |
| --- | --- |
| `--name NAME` | what to call the image |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai image clear

drop the images that wait for the next message

**Usage:** `fyai image clear`

Drop every attachment that waits for the next message.

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai image list

list the images that wait for the next message

**Usage:** `fyai image list`

List the attachments that the next message carries.

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai attach

attach a file to the next message

**Usage:** `fyai attach PATH`

Attach the file at PATH to the next message the model reads, by what
it holds. An image is attached as `image add` does. A UTF-8 text file with
no control character but the blanks of text, of at most 256 KiB or
`media/max_bytes` when that is smaller, is attached as its text, which
the model reads after the words of the message; the transcript shows
one row for it. Any other file is refused. A path that starts with
`~/` is under the home directory.

In a typed line, `@PATH` does the same: `look at @shot.png`. A path
with blanks is quoted, `@"my shot.png"`, or escapes them,
`@my\ shot.png`. `\@` and `@@` are a literal `@`. A line with a mention
that cannot attach is not sent. The task of `agent` is not a typed
line: its `@PATH` is text.


### Arguments

| Argument | Description |
| --- | --- |
| `PATH` | the file to attach |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

### Examples

    fyai attach notes.txt

attach the text of notes.txt to the next message

    fyai attach ~/shot.png

attach the image in shot.png in the home directory


## fyai session

set the isolation of this session and move work between it and the project

**Usage:** `fyai session {answer|interrupt|kill|list|send|terminal} ...`

The isolation of the session. With no subcommand, show the state.
`sandbox` shows and changes the sandbox of the tools. A session that runs in a view moves work between
its view and the project: `push` writes its changes into the project, and
`pull` replaces the view with the project as it is now.


### Commands

| Command | Description |
| --- | --- |
| `answer` | answer the question of a live session |
| `interrupt` | interrupt the turn of a live session |
| `kill` | end a live session |
| `list`, `ps` | list the live sessions of the project |
| `send` | send a message to a session |
| `terminal` | show a terminal session of a live session in this terminal |

With no command, `status` runs.

**See also:** `fyai help view`, `fyai help reload`

## fyai session list

list the live sessions of the project

**Usage:** `fyai session list`

**Aliases:** `ps`

List the sessions that a server of this project runs: the branch,
what it does (`idle`, `running` or `waiting` for an answer), whether a
client is attached, and the process of its worker. A session that no
server runs is not live; `resume` lists the stored ones.


### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai session kill

end a live session

**Usage:** `fyai session kill [--force] NAME`

End the live session BRANCH at its server: its worker gets SIGTERM, and
its clients see the session end. The branch keeps the turns that were
stored; a turn in flight is lost. With `--force` the worker gets
SIGKILL at once. `PROJECT:BRANCH` names a session of another project
of the fleet (`fleet list`).


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the live session, as BRANCH or PROJECT:BRANCH |

### Options

| Option | Description |
| --- | --- |
| `--force` | send SIGKILL, with no grace |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai session send

send a message to a session

**Usage:** `fyai session send [--from NAME] [--wait] NAME TEXT...`

Send TEXT to the session NAME (BRANCH, or PROJECT:BRANCH of the
fleet), also to one that a client drives. The model gets it as the
event `[message 'FROM']` with the text as its body: an idle session
runs a turn for it, a running one reads it at its next round. A client
of the session sees it as it sees an event. A stored session that no
process runs starts at the server of its project, parked. With
`--wait` the command returns when the session has published the turn
that holds the message, and fails when the session ends first. The
message is an event of the source `agents`: `agents.events` can
route it, and a message that the route drops or the schema rejects
fails the command with the reason.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the live session, as BRANCH or PROJECT:BRANCH |
| `TEXT` | the message |

### Options

| Option | Description |
| --- | --- |
| `--from NAME` | who the message is from (default user) |
| `--wait` | return when the session has published the message |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai session interrupt

interrupt the turn of a live session

**Usage:** `fyai session interrupt NAME`

Interrupt the turn that the live session NAME runs, as Escape does in
the session. A session with no turn is not changed.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the live session, as BRANCH or PROJECT:BRANCH |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai session answer

answer the question of a live session

**Usage:** `fyai session answer [--request ID] NAME ANSWER...`

Answer the first question that the live session NAME waits on: the
number of an option, from 1, or any other text. A set of several
questions needs its answers in the session. `--request ID` answers the
question ID (`question.id` of `fleet list`) and no other: when that
question is no longer open, because another client answered it,
the command refuses the answer.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the live session, as BRANCH or PROJECT:BRANCH |
| `ANSWER` | the number of an option, or the text of the answer |

### Options

| Option | Description |
| --- | --- |
| `--request ID` | answer only the question ID, as `fleet list` names it |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai session terminal

show a terminal session of a live session in this terminal

**Usage:** `fyai session terminal [--in SESSION] NAME`

Show the terminal session NAME (as `list shells` names it, such as
`bang-1` or `split-2`) of the live session that `--in` names
(PROJECT:BRANCH, or BRANCH of this project), or of the branch that
`-b` names, in this terminal. The program goes on running where it
runs, under the worker of the session, with its sandbox, and the
session stores its output as before. This terminal shows its
screen and gives it the keys that the user types here and its
size. A hangup or SIGTERM, as when
the pane that shows it closes, closes the program. It ends when the
program ends, with the status of the program. A terminal manager
runs it in its panes (doc/fyai-terminal-host-plan.md).


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the terminal session |

### Options

| Option | Description |
| --- | --- |
| `--in SESSION` | the live session, as PROJECT:BRANCH or BRANCH |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai fleet

the projects and sessions under the root project

**Usage:** `fyai fleet {attach|create|kill|list|pane|read|scan|search|start|tasks|top|watch} ...`

The fleet of the root project: the topmost project above this one, and
every project below it. A project is a directory whose `.fyai` holds an
arena; a scan finds them, so no project is registered by hand
(`fleet/scan` in the configuration). A session is stored in its project
whether a process runs it or not. The stored configuration of the root
sets the scan: `fyai config set fleet/scan/depth 2` there.


### Commands

| Command | Description |
| --- | --- |
| `attach` | join a session of the fleet in this terminal |
| `create` | make a project below the root, and start a session in it |
| `kill` | end every live session of the fleet |
| `list` | list every session under the root |
| `pane` | show a session of the fleet in a pane |
| `read` | read the last turns of a session of the fleet |
| `scan` | list the projects under the root |
| `search` | find sessions and tasks by their words |
| `start` | start a session of a project with a task |
| `tasks` | list the tasks of the root sessions |
| `top` | watch the fleet and answer it from one overview |
| `watch` | follow the fleet as a stream of events |

With no command, `list` runs.

## fyai fleet list

list every session under the root

**Usage:** `fyai fleet list [PROJECT]`

List the sessions of every project under the root: the project
(relative to the root), the branch, what it does, whether a client
drives it, and the process of its worker. A session that a server
lists is `idle`, `running` or `waiting`. A session that no server
lists is `stored`; one whose stored work names a process that still
runs is `running` with no server, and one whose process was lost is
`lost`: a start restores its work. With PROJECT, list only the
sessions of that project and the projects below it (`.` is the
root project).


### Arguments

| Argument | Description |
| --- | --- |
| `PROJECT` | only the sessions of this project and below |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai fleet kill

end every live session of the fleet

**Usage:** `fyai fleet kill [-f] [PROJECT]`

End the live sessions of the fleet, as `session kill` ends one: each
worker gets SIGTERM and its clients see the session end. The branches
keep the turns that were stored; a turn in flight is lost. With
PROJECT, end only the sessions of that project and the projects below
it. From a session, the session that runs the command stays. With
`--force` each worker gets SIGKILL at once. A session that refuses is
listed as `refused`.


### Arguments

| Argument | Description |
| --- | --- |
| `PROJECT` | only the sessions of this project and below |

### Options

| Option | Description |
| --- | --- |
| `-f`, `--force` | kill each worker at once (SIGKILL) |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai fleet start

start a session of a project with a task

**Usage:** `fyai fleet start [--branch BRANCH] PROJECT TASK...`

Start a session in PROJECT (a directory relative to the root; `.` is
the root) at the server that runs its sessions, with TASK as its first
message. The session runs with no client, and the server keeps it
after its turn: `fleet list` shows it, `session send` gives it more,
and `resume` joins it. Its branch is `--branch`, or `fleet/` and the
first words of the task. From a session, a project that no server
serves gets a server of its own. From the command line a server must
run for the project or above it: `fyai serve --daemon` in the root;
a project under a server that serves once gets a server of its own.
In a session, the new session
records this one as the session that started it, and a session of
the root keeps the task in its branch (`fleet tasks`).


### Arguments

| Argument | Description |
| --- | --- |
| `PROJECT` | the project, relative to the root |
| `TASK` | the first message of the session |

### Options

| Option | Description |
| --- | --- |
| `--branch BRANCH` | the branch of the session |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai fleet create

make a project below the root, and start a session in it

**Usage:** `fyai fleet create [--branch BRANCH] [--default-config] PROJECT [TASK...]`

Make the directory PROJECT (a path of plain names, relative to the
root; each name is made when it is missing) and create the arena of a
project in it, as `fyai init` does there. A directory that holds a
project is kept as it is. The project takes the configuration of the
session or command that makes it (the root's own, in the root), not
its `fleet/root`; `--default-config` takes the sample configuration
that `fyai init` stores instead. With TASK, start a session in the project as
`fleet start` does, on `--branch` or on `fleet/` and the first words
of the task. In a session of the root, the model calls it with the
`create` action of the `fleet` tool.


### Arguments

| Argument | Description |
| --- | --- |
| `PROJECT` | the project, a path of names relative to the root |
| `TASK` | the first message of a session in the project |

### Options

| Option | Description |
| --- | --- |
| `--branch BRANCH` | the branch of the session |
| `--default-config` | store the sample configuration, not the one of this project |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai fleet attach

join a session of the fleet in this terminal

**Usage:** `fyai fleet attach [--return NAME] NAME`

Join the session NAME of the fleet (PROJECT:BRANCH, or BRANCH of this
project) in this terminal, from the directory of its project. A
session that no process runs starts at the server of its project; a
session that another client drives is watched. With `--return`,
`/root` in the session goes back to that session. `/jump` runs it.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the session, as PROJECT:BRANCH or BRANCH |

### Options

| Option | Description |
| --- | --- |
| `--return NAME` | the session that /root goes back to |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai fleet pane

show a session of the fleet in a pane

**Usage:** `fyai fleet pane [--view VIEW] NAME`

Show the session NAME of the fleet (PROJECT:BRANCH, or BRANCH of this
project) in this terminal, as a pane of `fleet top` does. With
`--view full`, the default, join it as `fleet attach` does. With
`--view compact`, watch it: it must be live, and a watch starts
nothing and drives nothing. With `--view question`, show the question
that it waits on and send each line typed as its answer, naming the
question, so a line typed after another client answered it settles
nothing; the view reads the fleet each second and ends at the end
of the input.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the session, as PROJECT:BRANCH or BRANCH |

### Options

| Option | Description |
| --- | --- |
| `--view VIEW` | what the pane shows (full, compact or question) (full, compact, question) |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai fleet top

watch the fleet and answer it from one overview

**Usage:** `fyai fleet top [--host HOST] [--tiles NAME] [--max-panes N] [--auto]`

Show every session of the fleet, those that wait on a question
first, the longest waiting first, with what each waits on or does.
From the overview, answer a question (`a`), send a message (`m`),
interrupt (`I`), and open panes: join (`Enter`), watch (`c`) or
show the question (`o`) of a session; `n` selects the next session
that waits and gives its pane the keys. A host opens the panes:
`rex` makes blocks beside the overview in Rex, `tiles` makes tiles
of the fyai session that runs the overview (`/fleet top` in a
session), and `none` runs one pane at a time in the terminal of
the overview and comes back when it ends. `auto` takes `tiles` with
`--tiles`, `rex` inside Rex, and `none` otherwise.

With a host that opens panes, the overview opens one for each
session that waits (a question pane) or runs (a watch), up to
`--max-panes` (`fleet/top/max_panes`, 4), and closes it some
seconds after the session stops needing it. It never moves the keys
by itself. A pane that the user closes stays closed while its
session does what it did; a pane opened by a key, or pinned (`p`),
stays until the user closes it (`x`). `A` turns the automatic panes
on and off. Opening the overview starts no session; only joining
a stored or lost session starts it. The automatic panes close with
the overview.


### Options

| Option | Description |
| --- | --- |
| `--host HOST` | what opens the panes (auto, rex, tmux, tiles, none) |
| `--tiles NAME` | the session whose tiles are the panes, as PROJECT:BRANCH |
| `--max-panes N` | the most panes that the overview opens by itself |
| `--auto` | open and close panes by themselves (--no-auto turns it off) |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai fleet watch

follow the fleet as a stream of events

**Usage:** `fyai fleet watch [--count N]`

Write the state of the fleet as it changes, one event per line, for a
program to follow (`--output json` writes each as one JSON object).
The first event, `snapshot`, holds every session as `fleet list` has
it. Then each change is one event: `member.added` and
`member.removed` when a session appears or goes, `member.restarted`
when its worker is a new one, `state` when its state changes, and
`question.opened` and `question.closed` when a question that it
waits on opens or closes. Each event has `seq`, which counts from 1
with no gap, and `time`; one about a session has `project`, `branch`
and `name`. The servers of the projects send each change as it
happens; the stream reads a project with no server again every
few seconds.
The stream ends at an interrupt or after `--count` events.


### Options

| Option | Description |
| --- | --- |
| `--count N` | end after this many events |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai fleet search

find sessions and tasks by their words

**Usage:** `fyai fleet search [--limit N] WORDS...`

Find the sessions and the tasks of the fleet that hold each word of
QUERY, in any case: in the project, the branch, the description, the
text of a task, or the words of the last 20 turns of a session. Each
row names the session (PROJECT:BRANCH), where the first word is, and
the text around it.


### Arguments

| Argument | Description |
| --- | --- |
| `WORDS` | the words to find |

### Options

| Option | Description |
| --- | --- |
| `--limit N` | the most rows to give (default 20) |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai fleet read

read the last turns of a session of the fleet

**Usage:** `fyai fleet read [--turns N] NAME`

Give the words of the user and assistant messages of the last turns of
the session NAME (BRANCH, or PROJECT:BRANCH of the fleet), oldest
first, whether a process runs it or not.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the session, as BRANCH or PROJECT:BRANCH |

### Options

| Option | Description |
| --- | --- |
| `--turns N` | the number of turns to give (default 4) |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai fleet tasks

list the tasks of the root sessions

**Usage:** `fyai fleet tasks`

List the tasks that the sessions of the root keep: the id, the root
session that keeps it, the session that runs it (PROJECT:BRANCH), its
state (`open`, `queued`, `done` or `dropped`) and its text. A root session makes
a task when it starts a session with `fleet start`.


### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai fleet scan

list the projects under the root

**Usage:** `fyai fleet scan`

Scan the root for projects and list each one: its directory relative
to the root (`.` is the root), its stored sessions, and the sessions
that a server lists.


### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai agent

run one sub-agent on a task

**Usage:** `fyai agent [--rpc] [TASK...]`

Run one autonomous sub-agent on TASK and write its final report. The
agent runs its own tool loop with the built-in persona and tools; it
cannot ask questions or start further agents. It shares the workspace,
and stores its run on the branch unless `--transient` is given.

With `--rpc` it takes no task and serves the sub-agent control
protocol, JSON-RPC 2.0 framed by lines, on standard input and output:
initialize, agent/run, and shutdown. See doc/agent-protocol.md.


### Arguments

| Argument | Description |
| --- | --- |
| `TASK` | the task |

### Options

| Option | Description |
| --- | --- |
| `--rpc` | serve the sub-agent control protocol |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai acp

serve Agent Client Protocol

**Usage:** `fyai acp`

Serve Agent Client Protocol v1 or v2 over standard input and output for an
editor or another client. Each line is one JSON-RPC 2.0 message.
Sessions are stored on acp/ branches and can be resumed by a later
invocation. See doc/acp.md.


### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai serve

serve remote sessions on a Unix socket

**Usage:** `fyai serve {start|status|stop} ...`

Serve remote sessions and remote commands on a Unix socket until
interrupted or stopped. In a project, serve that project at
.fyai/unix/remote.sock. With `--projects DIR`, serve every project under
DIR at ~/.fyai/unix/serve.sock: a client names its project, and the server
starts one project server for each project. A client connects with the
global option `--remote`. The server writes a log line for each
connection, session, and worker to standard error.


### Commands

| Command | Description |
| --- | --- |
| `start` | start the server |
| `status` | show the server |
| `stop` | stop the server |

With no command, `start` runs.

## fyai serve start

start the server

**Usage:** `fyai serve start [--socket PATH] [--projects DIR] [--once] [--daemon] [--log FILE] [--token-fd VALUE] [--listen ADDRESS] [--token-file FILE] [--tls-cert FILE] [--tls-key FILE] [--tls-name NAME]`

Serve until interrupted, or until `fyai serve stop`.

### Options

| Option | Description |
| --- | --- |
| `--socket PATH` | override the endpoint; only a socket that nobody serves is replaced |
| `--projects DIR` | serve the projects under DIR, not the project of the current directory |
| `--once` | stop when the sessions that ran have no turn and no client, or when no session came in the time a client waits to be admitted, as `/background` starts a server |
| `--daemon` | run in the background; the log goes to the file that --log names |
| `--log FILE` | the log file of a daemon (default: .fyai/logs/serve.log of the project, or ~/.fyai/logs/serve.log with --projects) |
| `--token-fd VALUE` | require token admission and write the generated launch token to this descriptor |
| `--listen ADDRESS` | also serve clients over HTTP or HTTPS at this numeric ADDRESS, HOST:PORT or [HOST]:PORT, with the scheme http:// (the default) or https://; a client enters with a bearer token; plain http is for loopback or a tunnel; port 0 takes one, and the log names it |
| `--token-file FILE` | the file of the bearer token of --listen: 64 hexadecimal digits that only you can read (default: ~/.fyai/serve.token, made when it is missing) |
| `--tls-cert FILE` | the certificate of an https:// listener, in PEM, with --tls-key (default: a self-signed one in ~/.fyai/tls/server.pem, made when it is missing) |
| `--tls-key FILE` | the private key of --tls-cert, in PEM, a file that only you can read |
| `--tls-name NAME` | a DNS name or an IP address for the self-signed certificate, which is made once; see `remote rekey` |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai serve stop

stop the server

**Usage:** `fyai serve stop [--socket PATH] [--projects]`

Stop the server of the project, or of the projects with `--projects`, and its workers.

### Options

| Option | Description |
| --- | --- |
| `--socket PATH` | override the endpoint |
| `--projects` | stop the server of projects at ~/.fyai/unix/serve.sock |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai serve status

show the server

**Usage:** `fyai serve status [--socket PATH] [--projects]`

Show the server, its projects, and its sessions.

### Options

| Option | Description |
| --- | --- |
| `--socket PATH` | override the endpoint |
| `--projects` | show the server of projects at ~/.fyai/unix/serve.sock |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai remote

connect to a remote session

**Usage:** `fyai remote {bridge|connect|fingerprint|rekey|relay} ...`

Connect to a remote fyai endpoint.

### Commands

| Command | Description |
| --- | --- |
| `bridge` | relay standard input and output to the server |
| `connect` | connect through a Unix socket |
| `fingerprint` | show the key of the TLS server |
| `rekey` | make a new key for the TLS server |
| `relay` | relay standard input and output over a WebSocket |

## fyai remote bridge

relay standard input and output to the server

**Usage:** `fyai remote bridge [--nonce NONCE] [VALUE]`

Relay standard input and output to the Unix socket of the server of
this user, byte for byte. A client of an `ssh://` target runs it
through ssh: `ssh HOST fyai remote bridge`. It takes the server of the
project in the current directory, else the server of projects.


### Arguments

| Argument | Description |
| --- | --- |
| `VALUE` | relay to this socket instead of the server that the directory finds |

### Options

| Option | Description |
| --- | --- |
| `--nonce NONCE` | write the line "FYAI-BRIDGE NONCE" before anything else, which a client of an ssh target waits for, so that the output of a login script before it is skipped |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai remote fingerprint

show the key of the TLS server

**Usage:** `fyai remote fingerprint [FILE]`

Show the fingerprint of the public key in the certificate of `fyai
serve --listen https://ADDRESS`, as `sha256:` and 64 hexadecimal
digits. A client pins it with `$FYAI_REMOTE_PIN`.


### Arguments

| Argument | Description |
| --- | --- |
| `FILE` | the PEM file with the certificate (default: ~/.fyai/tls/server.pem) |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai remote rekey

make a new key for the TLS server

**Usage:** `fyai remote rekey [--tls-name NAME]`

Replace the self-signed key and certificate in ~/.fyai/tls/server.pem
with new ones. A server that runs keeps the old key until it restarts,
and every client that pinned the old key refuses the new one.


### Options

| Option | Description |
| --- | --- |
| `--tls-name NAME` | a DNS name or an IP address for the certificate, besides localhost, the loopback addresses and the host name |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai remote relay

relay standard input and output over a WebSocket

**Usage:** `fyai remote relay URL`

Relay standard input and output, as lines, over the WebSocket of a
server at an `http://HOST:PORT` or `https://HOST:PORT` URL. A client of
such a target runs it. The bearer token is `$FYAI_REMOTE_TOKEN`, else
the first line of `~/.fyai/serve.token`. For https, `$FYAI_REMOTE_PIN`
pins the key of the server, and `$FYAI_REMOTE_CA` names the file of the
CA that signed it.


### Arguments

| Argument | Description |
| --- | --- |
| `URL` | the URL of the server, http://HOST:PORT |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai remote connect

connect through a Unix socket

**Usage:** `fyai remote connect [--protocol VALUE] [--last] [--watch] [--token-fd VALUE] [VALUE]`

Open the full-screen client of a session that a local fyai serves, or carry its SDK frames on standard input and output. The global option -b names the branch of the session, which the client attaches to or starts.

### Arguments

| Argument | Description |
| --- | --- |
| `VALUE` | override the project endpoint at .fyai/unix/remote.sock |

### Options

| Option | Description |
| --- | --- |
| `--protocol VALUE` | carry SDK JSON frames on standard input and output instead of opening the terminal UI (sdk) |
| `--last` | take the session that fyai resume --last takes, the last session that started in this directory, instead of a branch of -b |
| `--watch` | only watch the live session of -b or --last, which another client may drive; the client sends no input to it |
| `--token-fd VALUE` | authenticate with the launch token read from this descriptor |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai transport

serve model requests for isolated agents

**Usage:** `fyai transport --control-fd FD [--arena DIR]`

Run the credential transport. It holds the provider credentials and sends
the requests of agents that hold none. A supervisor starts it, and it
takes its orders on a control channel: a socket that it inherits on
descriptor `--control-fd`, framed as one JSON message for each datagram.
The protocol is in doc/agent-transport-isolation-sdd.md. It ends when the
channel closes. It sets itself not dumpable, closes every other
descriptor, and leaves the terminal session. A person does not normally run
it.


### Options

| Option | Description |
| --- | --- |
| `--control-fd FD` | the descriptor of the control channel |
| `--arena DIR` | the arena whose logs directory receives the transport log |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

## fyai completion

write a shell completion script

**Usage:** `fyai completion SHELL`

Write a completion script for the shell to standard output. See
`help completion` to load it.


### Arguments

| Argument | Description |
| --- | --- |
| `SHELL` | the shell (bash, zsh, fish) |

### Options

| Option | Description |
| --- | --- |
| `--output FORMAT` | write the result as markdown, json, or yaml; see `help output` |
| `-h`, `--help` | show this help |

# Slash commands

## /help

describe commands and topics

**Usage:** `/help [TOPIC...]`

With no argument, list the commands and the skills of the branch. With
a command path, describe that command. With a topic name, show the
topic. With the name of a skill that no command has, describe the skill.


### Arguments

| Argument | Description |
| --- | --- |
| `TOPIC` | a command path or a topic name |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

### Examples

    /help branch new

describe the command that creates a branch

    /help refs

explain the reference syntax


## /branch

list, create, and manage branches

**Usage:** `/branch {attach|delete|describe|detach|list|new|rename|show|switch} ...`

A branch holds one conversation and the configuration that goes with
it. See `help refs` for the reference syntax.


### Commands

| Command | Description |
| --- | --- |
| `attach` | show the screen of a live sub-agent |
| `delete`, `rm` | delete a branch |
| `describe` | set the description of a branch |
| `detach` | leave the screen of a sub-agent |
| `list` | list the branches |
| `new`, `create` | create a branch |
| `rename`, `mv` | rename a branch |
| `show` | show the details of a branch |
| `switch` | switch the session to a branch |

With no command, `list` runs.

**See also:** `/help checkout`, `/help refs`

## /branch list

list the branches

**Usage:** `/branch list [-a] [BRANCH]`

List the branches. With a name, list only the branches below it.
Sub-agent branches are hidden unless `--all` is given.


### Arguments

| Argument | Description |
| --- | --- |
| `BRANCH` | list only the branches below this name |

### Options

| Option | Description |
| --- | --- |
| `-a`, `--all` | include sub-agent branches |
| `-h`, `--help` | show this help |

## /branch new

create a branch

**Usage:** `/branch new NAME [REF]`

**Aliases:** `create`

Create a branch at a reference. The new branch takes the
conversation and the configuration of that reference. In a
session, the session then switches to the new branch.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | name of the new branch |
| `REF` | start point (default the current head) |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

### Examples

    /branch new feature main~2

start a branch two turns before the head of main


## /branch delete

delete a branch

**Usage:** `/branch delete [-f] BRANCH`

**Aliases:** `rm`

Delete a branch. The current branch cannot be deleted. A branch
with branches below it needs `--force`.


### Arguments

| Argument | Description |
| --- | --- |
| `BRANCH` | the branch to delete |

### Options

| Option | Description |
| --- | --- |
| `-f`, `--force` | also delete a branch that has branches below it |
| `-h`, `--help` | show this help |

## /branch rename

rename a branch

**Usage:** `/branch rename BRANCH NEW`

**Aliases:** `mv`

Give a branch a new name. Its ref log goes with it.

### Arguments

| Argument | Description |
| --- | --- |
| `BRANCH` | the branch to rename |
| `NEW` | the new name |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /branch show

show the details of a branch

**Usage:** `/branch show [BRANCH]`

Show the details of a branch, by default the current one.

### Arguments

| Argument | Description |
| --- | --- |
| `BRANCH` | the branch (default the current branch) |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /branch describe

set the description of a branch

**Usage:** `/branch describe BRANCH [TEXT...]`

Set the description of a branch. With no text, remove it.


### Arguments

| Argument | Description |
| --- | --- |
| `BRANCH` | the branch |
| `TEXT` | the description |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /branch switch

switch the session to a branch

**Usage:** `/branch switch BRANCH`

Switch the session to a branch, and create the branch when it does
not exist. The conversation and the configuration of the branch
replace those of the session. `/branch NAME` is the same command.


### Arguments

| Argument | Description |
| --- | --- |
| `BRANCH` | the branch |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /branch attach

show the screen of a live sub-agent

**Usage:** `/branch attach AGENT`

Give the tile of a running sub-agent the pane and the keys.

### Arguments

| Argument | Description |
| --- | --- |
| `AGENT` | the branch of the sub-agent |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /branch detach

leave the screen of a sub-agent

**Usage:** `/branch detach`

Return the keys from an attached sub-agent to the prompt.

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /checkout

switch to a branch or fork a reference

**Usage:** `/checkout [-b] BRANCH [START]`

Select a branch and move the stored `HEAD` to it. With `-b`, create
the branch first, at START or at the current head.

In a session, a reference to an earlier state (`main~2`,
`main@{1}`) is not moved: the session starts a new `session/` branch
at that state and switches to it.


### Arguments

| Argument | Description |
| --- | --- |
| `BRANCH` | the branch, or a reference in a session |
| `START` | the start point of a branch that -b creates |

### Options

| Option | Description |
| --- | --- |
| `-b`, `--create` | create the branch TARGET first |
| `-h`, `--help` | show this help |

### Examples

    /checkout -b fix main@{1}

create the branch fix at the state before the last change


**See also:** `/help branch`, `/help refs`

## /model

show or select the model

**Usage:** `/model [MODEL]`

With no name, show the model, its provider, the API grammar, and the
context window. With a name, select that model and store it in the
configuration of the branch. `provider/model` selects the offering of
one provider.


### Arguments

| Argument | Description |
| --- | --- |
| `MODEL` | the model to select |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

**See also:** `/help config-paths`

## /decide

let a model choose one option for each input

**Usage:** `/decide [--options FILE] [--instructions TEXT] [--input JSON] [--image FILE] [--list] [NAME] [TEXT...]`

For each JSON value on standard input, one per line, or for `--input`,
ask the model to choose one option of a decider and give its arguments,
and write one JSON line: `{"decision": NAME, "arguments": {...}}`, or
`{"error": TEXT}`. A decider is `decisions/NAME` of the configuration,
or a canned one (`--list` shows them), or `--options FILE`, a JSON
mapping of option names to `{description, schema}` or a list of canned
option names, with `--instructions`. A decider of the configuration
may extend another with `use`, list canned options by name, or take a
canned option with `{use: NAME}` and change its description or
schema. The model must call one tool whose
arguments the schema of the option checks; a call that fails it is
answered with the problems, and the model tries again. Each input is a
conversation of its own, and nothing is stored. The input is framed as
data, not as instructions.

A decider whose `model` is a decision model, such as
`typesafe/jev-latest` or, from the catalogue, `openrouter/typesafe/jev-1.14`,
sends one System One request for each input
instead: the options are a choice, and an argument with an enum or a
boolean is a question of its own. The line adds `probability`,
`confidence` and `probabilities`. What it cannot decide (too unsure for
`min_probability`, or an option that needs text) goes to `fallback`.

An option with `then: NAME` hands the input on to the decider NAME,
which decides on `{"input": ..., "steps": [...]}`, the decisions so
far; an option without it ends the chain, and the line adds `steps`.
`max_steps` of the first decider bounds the chain (8).

An option with `tool: NAME` runs that tool with the arguments of the
decision, as a model's tool call runs: through the tool gate, the
allow list and the sandbox. The step records the result, and the
decider of `then`, else the same one, decides again.

A decision model answers an integer argument with `minimum` and
`maximum` 2 to 10 apart with a score question (`x-levels` names the
levels). `--image FILE` shows an image to each decision; the decider's
`images: KEY` takes the data URLs of that key of the input.
Type the decider name followed by plain text, for example
`/decide yes-no Is 17 a prime number?` or
`/decide triage The nightly build failed.` Those two run on the model
of the session. `shell-gate` and `triage-fast` run on Jev and need
TYPESAFE_API_KEY. `/decide list`, or `--list`, shows every decider
with its model; `list` is not the name of a decider.
Use `--input` for a structured JSON value.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the decider, a key of decisions, or list to show them |
| `TEXT` | plain text to send to the decider |

### Options

| Option | Description |
| --- | --- |
| `--options FILE` | the options, a JSON mapping of name to description and schema |
| `--instructions TEXT` | how to choose, in place of those of the decider |
| `--input JSON` | decide on this one JSON value, not on standard input |
| `--image FILE` | show this image file with each decision |
| `--list` | list the deciders, canned and configured |
| `-h`, `--help` | show this help |

## /reset

move the head of the branch to a reference

**Usage:** `/reset [--force] REF`

**Aliases:** `rewind`

Move the head of the current branch to REF. The previous head stays
in the ref log as `<branch>@{1}`. With view/track_project the project
files also go back to the state that REF recorded. A path that changed
since the state of the head was recorded is a conflict: nothing is
changed and the reset fails. `--force` takes the recorded state over
such paths, and records the project as it is first, so that a reset to
`<branch>@{1}` undoes the reset.


### Arguments

| Argument | Description |
| --- | --- |
| `REF` | the new head |

### Options

| Option | Description |
| --- | --- |
| `--force` | take the recorded project state over paths that changed; default false |
| `-h`, `--help` | show this help |

### Examples

    /reset HEAD~2

drop the last exchange


**See also:** `/help refs`, `/help checkout`

## /clear

start a fresh conversation

**Usage:** `/clear`

Publish an empty head on the current branch. The earlier turns stay
in the ref log.


### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /api

show or select the API grammar

**Usage:** `/api [MODE]`

With no mode, show the API grammar, the model, the provider, the URL,
and max_tokens. With a mode, select that grammar of the provider and
store it in the configuration.


### Arguments

| Argument | Description |
| --- | --- |
| `MODE` | the API grammar (responses, chat-completions, chat, messages, claude-code) |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /context

show the context fill and the token estimate

**Usage:** `/context`

Show the context window of the model and the projected fill of the
next request: the larger of the last measured input and an estimate
of the prompt, and the output allowance.


### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /stats

show the token use and the cost

**Usage:** `/stats`

Show the token use and the cost, summed over the stored turns of the
branch.


### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /list

list providers, models, turns, exchanges, the ref log, or live work

**Usage:** `/list [--full] [WHAT]`

List the configured providers, the models of the catalogue, the
deciders, the stored turns, the exchanges, or the ref log of the
branch. The model and provider lists show which providers have usable
credentials or can run without them. `models` leaves out the decision
models, which cannot chat. `decider-models` lists them, and `deciders`
shows each decider with its model.

In a session, `sessions` lists the live shells and sub-agents, and
`shells`, `agents`, `waits`, `monitors`, `daemons`, `questions`,
`messages` and `sources` list one kind of live work. A verb has no live work and lists none.


### Arguments

| Argument | Description |
| --- | --- |
| `WHAT` | what to list (providers, models, deciders, decider-models, turns, exchanges, reflog, sessions, shells, agents, waits, monitors, daemons, questions, messages, sources); default providers |

### Options

| Option | Description |
| --- | --- |
| `--full` | include the details of each item |
| `-h`, `--help` | show this help |

## /query

ask for rows of data of the arena

**Usage:** `/query [--limit N] [--after CURSOR] [--if-rev REV] [--all] [--dir DIR] [WHAT]`

Ask the process that owns the arena for a page of rows of `WHAT`: this
process, or the worker of a session. The answer has the `rows`, `next`,
the cursor of the following page, `total`, and `rev`, the generation of
the data. A query with `--after` and the cursor gives the next page, and
fails with `stale_cursor` when the data changed since. A query with
`--if-rev` and a `rev` answers `unchanged` when the data is as it was.
A client that has no arena asks for what it shows in the same way.


### Arguments

| Argument | Description |
| --- | --- |
| `WHAT` | the data to ask for (branches); default branches |

### Options

| Option | Description |
| --- | --- |
| `--limit N` | the most rows of the page (default 200) |
| `--after CURSOR` | the cursor `next` of the page before |
| `--if-rev REV` | answer `unchanged` when the data still has this `rev` |
| `--all` | the branches of every directory, not of this one |
| `--dir DIR` | the branches that started in this directory |
| `-h`, `--help` | show this help |

### Examples

    /query branches --limit 20

the 20 newest branches of this directory

    /query branches --all --output json

every branch, as JSON


## /diff

compare two ref-log entries

**Usage:** `/diff [-u] [FROM] [TO]`

Compare the exports of two ref-log entries, by default `HEAD@{1}`
and `HEAD`: the change that the last operation made.


### Arguments

| Argument | Description |
| --- | --- |
| `FROM` | the older entry; default HEAD@{1} |
| `TO` | the newer entry; default HEAD |

### Options

| Option | Description |
| --- | --- |
| `-u`, `--unified` | write unified rows, coloured on a terminal |
| `-h`, `--help` | show this help |

**See also:** `/help refs`

## /log

control the trace logs

**Usage:** `/log [TARGET] {clear|show|start|stop|view} ...`

**Aliases:** `logging`

Show, start, stop, clear, or view the logs under .fyai/logs. TARGET is
wire, stream, conversation, mcp, transport, or all. The logs never hold a
credential: the values of key headers, bearer tokens, and the key itself
are whited out when they are written.


### Commands

| Command | Description |
| --- | --- |
| `clear` | empty the log |
| `show` | show which logs are on |
| `start`, `on` | start logging |
| `stop`, `off` | stop logging |
| `view` | view the log |

### Arguments

| Argument | Description |
| --- | --- |
| `TARGET` | the log (wire, stream, conversation, mcp, transport, all); default all |

With no command, `show` runs.

## /log show

show which logs are on

**Usage:** `/log show`

Show which logs are on.

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /log start

start logging

**Usage:** `/log start`

**Aliases:** `on`

Start writing the log.

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /log stop

stop logging

**Usage:** `/log stop`

**Aliases:** `off`

Stop writing the log.

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /log clear

empty the log

**Usage:** `/log clear`

Remove the content of the log.

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /log view

view the log

**Usage:** `/log view`

Open the log in a viewer.

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /secret

manage secrets without showing their values

**Usage:** `/secret {delete|set|status} ...`

Manage logical secrets in the machine-local secret store. A provider
API key is conventionally named `api-key/<provider>`. A value is read
from the terminal with no echo, or from standard input with `--stdin`;
never from the command line.


### Commands

| Command | Description |
| --- | --- |
| `delete` | remove a secret |
| `set` | store a secret |
| `status` | show the backend, or whether a secret exists |

With no command, `status` runs.

**See also:** `/help api-key`

## /secret status

show the backend, or whether a secret exists

**Usage:** `/secret status [NAME]`

Show the secret backend, or whether NAME exists.

### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the logical name |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /secret set

store a secret

**Usage:** `/secret set NAME`

Store the value of NAME, read from the terminal.

### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the logical name |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /secret delete

remove a secret

**Usage:** `/secret delete NAME`

Remove NAME from the secret store.

### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the logical name |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /compact

summarize the conversation into a fresh chain

**Usage:** `/compact [HINT...]`

Compact the conversation and start a new chain; the old head is kept
as `compacted_from`. The Responses grammar can compact at the server;
the other grammars summarize with one model request. HINT guides the
summary.


### Arguments

| Argument | Description |
| --- | --- |
| `HINT` | what the summary must keep |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /recall

search the conversation, also what a compaction replaced

**Usage:** `/recall [--scope SCOPE] [--branches BRANCHES] [--role ROLE] [--limit N] [--turn TURN] [--branch BRANCH] [QUERY...]`

Find the turns of this session that hold each word of QUERY, in any
case. By default the search looks in the part that the latest compaction
replaced; `--scope` selects the turns since it, or both. A branch below
this one is always searched whole. `--branches
descendants` adds the branches below this one, such as those of
sub-agents. `--role` limits the search to user, assistant or tool
messages. Each row gives the branch, the turn number, and the text
around the first word. `--turn N` shows the messages of turn N of this
branch, or of `--branch`, as a row gave it, in place of a search. The
model has the same search and read as the `history_search` tool.


### Arguments

| Argument | Description |
| --- | --- |
| `QUERY` | the words to find |

### Options

| Option | Description |
| --- | --- |
| `--scope SCOPE` | the turns to search (default earlier) (earlier, current, all) |
| `--branches BRANCHES` | this branch, or also the branches below it (default self) (self, descendants) |
| `--role ROLE` | the messages to search (default any) (any, user, assistant, tool) |
| `--limit N` | the most rows to give (default 20) |
| `--turn TURN` | show this turn, as a row of the search gave it |
| `--branch BRANCH` | the branch of the turn (default this one) |
| `-h`, `--help` | show this help |

## /title

give the session a title that the model writes

**Usage:** `/title [-s] [TEXT...]`

Ask the current model for a title of the session and keep it as the
description of the branch, in place of a name such as `session-1234`.
The `branch` list, the fleet list and the fleet search show it. With
TEXT, keep TEXT as the title and send no request. `--summary` also shows
a short summary of the conversation, which is not kept. The keys
`title/prompt`, `title/summary_prompt` and `title/max_chars` shape the
request.


### Arguments

| Argument | Description |
| --- | --- |
| `TEXT` | the title to keep, with no model request |

### Options

| Option | Description |
| --- | --- |
| `-s`, `--summary` | also show a summary of the conversation |
| `-h`, `--help` | show this help |

## /config

inspect or change the configuration of the branch

**Usage:** `/config {approve|changes|delete|describe|edit|effective|export|get|import|keep|proposals|reject|reset|revert|review|schema|set|show|undo|validate} ...`

The configuration is a document stored with each branch. Paths are
slash-separated keys, and values are YAML flow documents; see
`help config-paths`.


### Commands

| Command | Description |
| --- | --- |
| `approve` | apply a proposal of the model |
| `changes` | list the changes of the model |
| `delete` | remove a key |
| `describe` | describe the keys of the configuration |
| `edit` | edit the configuration in an editor |
| `effective` | write the merged configuration |
| `export` | write the configuration to a file |
| `get` | write the value of a key |
| `import` | store a configuration file |
| `keep` | store a temporary change of the model |
| `proposals` | list the changes that wait for you |
| `reject` | drop a proposal of the model |
| `reset` | return to the built-in configuration |
| `revert` | take back a change of the model |
| `review` | show a proposal of the model with its diff |
| `schema` | write the configuration schema |
| `set` | set the value of a key |
| `show` | write the stored configuration |
| `undo` | return to an earlier configuration |
| `validate` | check the configuration against the schema |

With no command, `show` runs.

**See also:** `/help config-paths`, `/help model`

## /config show

write the stored configuration

**Usage:** `/config show`

Write the configuration document of the branch as YAML.

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /config effective

write the merged configuration

**Usage:** `/config effective`

Write the configuration that this run uses: the branch
configuration, then `--config`, then `--set`. Derived values, such
as the endpoint, are not in it.


### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /config get

write the value of a key

**Usage:** `/config get KEY`

Write the value of a key as one line of YAML flow.

### Arguments

| Argument | Description |
| --- | --- |
| `KEY` | the configuration path |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /config set

set the value of a key

**Usage:** `/config set KEY VALUE...`

Set a key to a value. The value is parsed as a YAML flow
document and checked against the configuration schema.


### Arguments

| Argument | Description |
| --- | --- |
| `KEY` | the configuration path |
| `VALUE` | the value, as a YAML flow document |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

### Examples

    /config set display/theme 'ember:auto'

select a palette theme


## /config delete

remove a key

**Usage:** `/config delete KEY`

Remove a key from the configuration of the branch.

### Arguments

| Argument | Description |
| --- | --- |
| `KEY` | the configuration path |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /config import

store a configuration file

**Usage:** `/config import FILE`

Check a YAML configuration file against the schema and store it as
the configuration of the branch.


### Arguments

| Argument | Description |
| --- | --- |
| `FILE` | the YAML file |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /config reset

return to the built-in configuration

**Usage:** `/config reset`

Store an empty configuration on the branch, so every key takes
its built-in default, and drop the settings that this session
changed. The previous configuration stays in the ref log;
`config undo` returns to it.


### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /config undo

return to an earlier configuration

**Usage:** `/config undo [N]`

Store the configuration that the branch had N changes ago, 1 by
default. A ref-log entry that moved only the conversation is not
a change. The undo is a change itself: a second `config undo`
returns to where the first started.


### Arguments

| Argument | Description |
| --- | --- |
| `N` | the configuration changes to go back; default 1 |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /config changes

list the changes of the model

**Usage:** `/config changes`

List the changes of the configuration or catalogue that the model presented
with the settings tool and that fyai applied: each with its id,
its status, its access, and the keys it changed. The branch keeps
the newest 64.


### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /config proposals

list the changes that wait for you

**Usage:** `/config proposals`

List the configuration and catalogue changes that the model presented when nobody could review
them, with their status. `config review ID` shows one with its
diff; `config approve ID` applies it, and `config reject ID` drops
it.


### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /config review

show a proposal of the model with its diff

**Usage:** `/config review ID`

Show the pending proposal ID: the diff that fyai makes of it over
the configuration or catalogue in force, and the explanation that the model
wrote, quoted.


### Arguments

| Argument | Description |
| --- | --- |
| `ID` | the id of the proposal, such as p1 |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /config approve

apply a proposal of the model

**Usage:** `/config approve ID`

Apply the pending proposal ID. In a session the review panel shows
its diff over the configuration or catalogue in force first; a proposal that is
no longer valid is refused.


### Arguments

| Argument | Description |
| --- | --- |
| `ID` | the id of the proposal, such as p1 |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /config reject

drop a proposal of the model

**Usage:** `/config reject ID`

Mark the pending proposal ID rejected. It stays in the list.


### Arguments

| Argument | Description |
| --- | --- |
| `ID` | the id of the proposal, such as p1 |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /config revert

take back a change of the model

**Usage:** `/config revert [-f] ID`

Take back change ID of the change log: each key to its value
before the change. A key whose value changed since is a conflict,
and then nothing is taken back; with --force the other keys are.
The revert is a change of its own, and keeps every later change,
as `config undo` does not.


### Arguments

| Argument | Description |
| --- | --- |
| `ID` | the id of the change, such as c1 |

### Options

| Option | Description |
| --- | --- |
| `-f`, `--force` | take back the keys that did not change since |
| `-h`, `--help` | show this help |

## /config keep

store a temporary change of the model

**Usage:** `/config keep ID`

Store a trial change or an older session-only change by ID: each
key goes to the configuration of the branch with the value of
that change, and leaves the session layer.


### Arguments

| Argument | Description |
| --- | --- |
| `ID` | the id of the temporary change, such as c1 |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /config export

write the configuration to a file

**Usage:** `/config export [FILE]`

Write the configuration of the branch as YAML to FILE, or to
standard output.


### Arguments

| Argument | Description |
| --- | --- |
| `FILE` | the output file |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /config edit

edit the configuration in an editor

**Usage:** `/config edit`

Edit the configuration with $VISUAL or $EDITOR. A session runs the
editor in the work pane and applies the edit when it ends.


### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /config validate

check the configuration against the schema

**Usage:** `/config validate`

Check the stored configuration against its JSON Schema.

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /config schema

write the configuration schema

**Usage:** `/config schema`

Write the JSON Schema of the configuration document.

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /config describe

describe the keys of the configuration

**Usage:** `/config describe [PATH]`

Show a table of the keys below PATH: the type, the constraints,
the default, and the description. With no path, describe the whole
document.


### Arguments

| Argument | Description |
| --- | --- |
| `PATH` | the configuration path |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /view

create and enter separate project filesystem views

**Usage:** `/view {apply|cp|create|diff|enter|list|ls|mount|remove|rm|show|sync|unmount|update} ...`

Capture a project into immutable CAS objects and use a separate writable
view. Linux uses OverlayFS; macOS uses a cloned directory with native tools.
Commands in a view do not apply changes to the host until view apply.


### Commands

| Command | Description |
| --- | --- |
| `apply` | apply the changes of a view to the project |
| `cp` | copy files between the project and a view |
| `create` | capture a project and create a named view |
| `diff` | compare recorded filesystem view snapshots |
| `enter` | enter a private filesystem view |
| `list` | list the filesystem views of the active branch |
| `ls` | list the files of a view |
| `mount` | mount a view for read-only inspection |
| `remove` | remove a named filesystem view |
| `rm` | remove files in a view |
| `show` | inspect a named filesystem view |
| `sync` | force a filesystem view to persistent storage |
| `unmount` | unmount the recorded inspection view |
| `update` | replace a view with a fresh host snapshot |

With no command, `list` runs.

## /view create

capture a project and create a named view

**Usage:** `/view create [--durability POLICY] [--copy-git-objects] [--debug] [--quiet] [--verify] NAME [PROJECT]`

Capture PROJECT, excluding its reserved .fyai directory, and record
a named view on the active branch. Reject unsupported metadata and
observed concurrent changes. No provider credential is required.
The names that start with agent/ belong to the views of sub-agents;
a view cannot be created there.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the name of the separate view |
| `PROJECT` | the project directory to capture; default . |

### Options

| Option | Description |
| --- | --- |
| `--durability POLICY` | select lazy persistence or a durable filesystem barrier; default from view/durability (lazy, durable) |
| `--copy-git-objects` | copy Git object bytes instead of borrowing host inodes; default false |
| `--debug` | show capture progress and the final summary; default false |
| `--quiet` | suppress debug progress and the summary unless an output format is requested; default false |
| `--verify` | independently verify copied bytes and hashes serially before publication; default false |
| `-h`, `--help` | show this help |

## /view list

list the filesystem views of the active branch

**Usage:** `/view list [--full]`

List view names, projects, and states; use --full for stored details.

### Options

| Option | Description |
| --- | --- |
| `--full` | show complete stored view records; default false |
| `-h`, `--help` | show this help |

## /view show

inspect a named filesystem view

**Usage:** `/view show NAME`

Show a view's baseline and latest recorded result identity.

### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the name of the view to inspect |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /view update

replace a view with a fresh host snapshot

**Usage:** `/view update [--durability POLICY] [--copy-git-objects] [--debug] [--quiet] [--verify] NAME`

Capture the host project again and replace the named view with a fresh
baseline and empty upper. Discard the view's changes without changing
the host project. Refuse the update while the view is in use.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the name of the view to replace |

### Options

| Option | Description |
| --- | --- |
| `--durability POLICY` | select lazy persistence or a durable filesystem barrier; update inherits the view policy (lazy, durable) |
| `--copy-git-objects` | copy Git object bytes instead of borrowing host inodes; default false |
| `--debug` | show capture progress and the final summary; default false |
| `--quiet` | suppress debug progress and the summary unless an output format is requested; default false |
| `--verify` | independently verify copied bytes and hashes serially before publication; default false |
| `-h`, `--help` | show this help |

## /view diff

compare recorded filesystem view snapshots

**Usage:** `/view diff [-u] [--stat] NAME [OTHER]`

Compare NAME's baseline and recorded result, or the recorded results
of NAME and OTHER. Name a view as NAME:PATH to compare only that path
and what is beneath it, in the way that `view ls`, `view cp` and
`view rm` name a path. The path need not exist on both sides: a file
that was added or removed is selected too. NAME and OTHER can also be a reference such as
HEAD~1 or main@{2}: it stands for the project state that its ref-log
entry recorded (see view/track_project). A reference alone is compared
with the head of the branch. Skip .git and .fyai. Show a unified patch, including
binary changes, or a changed-path list with --stat. Output formats
return structured content and metadata changes with the patch.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the view or reference to compare |
| `OTHER` | compare against the recorded result of this view or reference |

### Options

| Option | Description |
| --- | --- |
| `-u`, `--unified` | write unified rows, coloured on a terminal; default false |
| `--stat` | list changed paths instead of emitting a unified patch; default false |
| `-h`, `--help` | show this help |

## /view apply

apply the changes of a view to the project

**Usage:** `/view apply [--dry-run] [--base BASE] [--to DIR] NAME [PATH...]`

Take the changes that NAME recorded, from its baseline to its result,
and write them into the project. NAME can be a reference such as
main@{2}, which stands for the project state that its ref-log entry
recorded; the change is then from BASE, or from the head of the
branch, to that state. Name BASE before NAME. A path that the project still has
as the baseline had it takes the result. A path that already equals
the result is left as it is. A path that the project and the view
changed differently is a conflict: it is reported and not changed.
Name paths to apply only those and what is beneath them. Skip .git
and .fyai. A written file gets the time of the write. The view stays
unchanged; update it to compare again. With --to DIR the changes are
written to DIR instead of the project, and are checked against the
baseline in the same way; the view does not record them as applied.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the view or reference whose changes to apply |
| `PATH` | the paths to apply, relative to the project; omit to apply every change |

### Options

| Option | Description |
| --- | --- |
| `--dry-run` | report what would change and write nothing; default false |
| `--base BASE` | the view or reference that the change starts from |
| `--to DIR` | write the changes to this directory instead of the project |
| `-h`, `--help` | show this help |

## /view remove

remove a named filesystem view

**Usage:** `/view remove NAME`

Remove the named view from the active branch. Keep CAS objects and
cached runtime files for retained history and garbage collection.
Refuse removal while a command is using the view or it is mounted.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the filesystem view to remove |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /view ls

list the files of a view

**Usage:** `/view ls [-a] NAME[:PATH]...`

List what a view holds, from the result that it recorded: nothing is
mounted. Name a path as NAME:PATH, in the way that scp names a file of a
host. A directory lists its entries by name, in the order of ls, and a
file lists itself; NAME, NAME:/ and NAME:. are the root of the view. As
ls does, a name that starts with a dot is left out unless --all is given,
which also lists . and .. . A path that the view does not have is an
error.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME[:PATH]` | the views and paths to list, as NAME or NAME:PATH |

### Options

| Option | Description |
| --- | --- |
| `-a`, `--all` | list the names that start with a dot, and . and ..; default false |
| `-h`, `--help` | show this help |

### Examples

    /view ls session:src

list the directory src of the view session

    /view ls -a session:/

list the root of the view session, the names with a dot included


## /view rm

remove files in a view

**Usage:** `/view rm [-f] NAME:PATH...`

Remove paths, and what they hold, in a view. Name each as NAME:PATH. The
view records the result, so `view apply` removes the same paths from the
project. The project is not changed. A path that the view does not have
is an error, unless --force. The names .git and .fyai are never removed.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME:PATH` | the paths to remove, each as NAME:PATH |

### Options

| Option | Description |
| --- | --- |
| `-f`, `--force` | ignore a path that the view does not have; default false |
| `-h`, `--help` | show this help |

### Examples

    /view rm session:build session:doc/old.md

remove a directory and a file of the view session


## /view cp

copy files between the project and a view

**Usage:** `/view cp SOURCE... DESTINATION...`

Copy paths between the project and a view. Name the view side as NAME:PATH,
in the way that scp names a file of a host; the other side is a path of the
project, whatever the current directory is. The sources are all of the
project, or all of one view, and the destination is the other. A directory
is copied with what it holds, and a path that exists is replaced. A
destination that ends in a slash, or is . (the top of the project or of the
view), is a directory that takes the sources by their names; any other
destination is the new name of one source. Copying
into a view records the result there, and the project is not changed.
Copying to the project replaces its files with no check of what they
held; `view apply` is the copy that compares them. Regular files,
directories and symbolic links are copied, and the names .git and .fyai
are not. A path that begins with a view name and a colon, but is a path
of the project, is written with a leading ./


### Arguments

| Argument | Description |
| --- | --- |
| `SOURCE... DESTINATION` | the sources, then the destination |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

### Examples

    /view cp src/main.c session:src/

put the file of the project in the directory src of the view

    /view cp session:src/main.c src/main.c

replace the file of the project with the one of the view

    /view cp session:notes.txt .

copy the file of the view to the top of the project


## /view sync

force a filesystem view to persistent storage

**Usage:** `/view sync NAME`

Flush the view's CAS objects and backing files before recording that
its current snapshot is synchronized. Keep its configured durability
policy. Refuse synchronization while a command is using the view.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the filesystem view to synchronize |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /view mount

mount a view for read-only inspection

**Usage:** `/view mount NAME PATH`

Mount the named view at an empty directory for inspection and comparison.
The read-only mount persists in the current mount namespace until unmount.
Mount privileges are required; rootless inspection can use an explicitly
started unshare -Urnm sh session. Unmount before entering or updating.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the view to inspect |
| `PATH` | an empty mount directory, created when absent |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /view unmount

unmount the recorded inspection view

**Usage:** `/view unmount NAME`

Verify the recorded namespace, mount IDs, and source before releasing
the inspection mount. Busy mounts are retained. Run in the namespace
that owns the mount and unmount before leaving a rootless inspection shell.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the mounted view to release |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /view enter

enter a private filesystem view

**Usage:** `/view enter [--verify] [--lockdown] [--profile PROFILE] NAME [COMMAND...]`

Mount the named view in private namespaces and start a shell in its project
directory, or execute the remaining command arguments directly. Standard
input, output, and error are inherited on the CLI. In a session, open
the command or shell in a terminal tile. Record the result in CAS on exit.
The host project stays separate. Linux uses user namespaces, OverlayFS,
and Landlock. On macOS, standalone commands use a cloned directory at
a different absolute path, with Seatbelt confinement. Session entry,
--profile, and --lockdown are not supported on macOS.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the name of the view to enter |
| `COMMAND` | the command and arguments to execute; omit to start a shell |

### Options

| Option | Description |
| --- | --- |
| `--verify` | independently verify copied bytes and hashes serially before publication; default false |
| `--lockdown` | confine the command as a tool of a session under /session sandbox profile lockdown, for this run only; the same as --profile lockdown; default false |
| `--profile PROFILE` | confine the command by the named sandbox profile, for this run only, as a tool of a session under /session sandbox profile NAME is confined |
| `-h`, `--help` | show this help |

## /cast

play or inspect a recording of a session

**Usage:** `/cast {start|status|stop} ...`

In a session, `/cast start` records the screen of this session to a file
and `/cast stop` ends it; the header shows `● rec` meanwhile. A key bound
to `fyai.cast.toggle` does the same (`display/keys`). The file is the next
free name of `display/record_file`, `fyai-record-001.cast` by default,
and the recording is for `fyai cast play` and `fyai cast screen`.

A recording is the file that `--cast FILE` writes: what the terminal
showed, and markers of what the program did. `play` shows it again in
this terminal, `markers` lists the markers with their time, and `info`
shows the header, which says what the program knew when it started.
`screen` and `grep` play it into a screen model, for a test or a
script: `screen` writes the screen at a marker, and `grep` finds text
that the screen showed.


### Commands

| Command | Description |
| --- | --- |
| `start` | record the screen of this session |
| `status` | say if the screen is recorded |
| `stop` | end the recording of the screen |

**See also:** `/help list`

## /cast start

record the screen of this session

**Usage:** `/cast start [FILE]`

Record what this terminal shows to FILE, or, with no FILE, to the next
free name of `display/record_file` (`fyai-record-001.cast`, then
`fyai-record-002.cast`). In FILE the last run of X is a number, as in
the setting. The file holds all that the screen shows, so only the
owner can read it. `/cast stop` ends it.


### Arguments

| Argument | Description |
| --- | --- |
| `FILE` | the file, or a name with a run of X for a number |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /cast stop

end the recording of the screen

**Usage:** `/cast stop`

End the recording that `/cast start` began, and name its file.

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /cast status

say if the screen is recorded

**Usage:** `/cast status`

Name the file of the recording, or say that there is none.

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /catalog

inspect or change the model catalogue of the branch

**Usage:** `/catalog {delete|edit|export|get|import|list|refresh|reset|schema|set|show|sync|tools|update|validate} ...`

The catalogue lists the providers, their endpoints, and the models
they offer. Each branch owns its catalogue. A path is slash-separated;
an item of a list is named by its name, such as
`providers/openai/models/gpt-5`, and an offering also by the id its
provider gives it. A '/' in a name is written `~1` and a '~' `~0`:
`providers/fireworks/models/accounts~1fireworks~1models~1glm-5p3`.


### Commands

| Command | Description |
| --- | --- |
| `delete` | remove the value at a path |
| `edit` | edit the catalogue in an editor |
| `export` | write the catalogue to a file |
| `get` | write the value at a path |
| `import` | store a catalogue file |
| `list` | list the models or the providers |
| `refresh` | refresh a provider from its model list |
| `reset` | return to the embedded catalogue |
| `schema` | write the catalogue schema |
| `set` | set the value at a path |
| `show` | summarize the catalogue |
| `sync` | take the changes of the built-in catalogue |
| `tools` | list the tools of a coding agent |
| `update` | update the catalogue from the providers |
| `validate` | check the catalogue against the schema |

With no command, `show` runs.

**See also:** `/help model`, `/help config`

## /catalog show

summarize the catalogue

**Usage:** `/catalog show`

Show a summary of the catalogue of the branch.

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /catalog list

list the models or the providers

**Usage:** `/catalog list [--available] [WHAT]`

List catalogue models or providers with their credential availability.

### Arguments

| Argument | Description |
| --- | --- |
| `WHAT` | what to list (models, providers); default models |

### Options

| Option | Description |
| --- | --- |
| `--available` | list only providers that can run here, or their models |
| `-h`, `--help` | show this help |

## /catalog tools

list the tools of a coding agent

**Usage:** `/catalog tools [--full] [AGENT]`

List the tools of the coding agents of the catalogue.

### Arguments

| Argument | Description |
| --- | --- |
| `AGENT` | the agent |

### Options

| Option | Description |
| --- | --- |
| `--full` | show the complete tool descriptions |
| `-h`, `--help` | show this help |

## /catalog get

write the value at a path

**Usage:** `/catalog get PATH`

Write the value at a path of the catalogue as YAML.

### Arguments

| Argument | Description |
| --- | --- |
| `PATH` | the catalogue path |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /catalog set

set the value at a path

**Usage:** `/catalog set PATH VALUE...`

Set the value at a path. The value is a YAML flow document; the
catalogue is checked against its schema before it is stored.


### Arguments

| Argument | Description |
| --- | --- |
| `PATH` | the catalogue path |
| `VALUE` | the value, as a YAML flow document |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /catalog delete

remove the value at a path

**Usage:** `/catalog delete PATH`

Remove the value at a path of the catalogue.

### Arguments

| Argument | Description |
| --- | --- |
| `PATH` | the catalogue path |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /catalog import

store a catalogue file

**Usage:** `/catalog import FILE`

Check a catalogue file against the schema and store it.

### Arguments

| Argument | Description |
| --- | --- |
| `FILE` | the catalogue file |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /catalog export

write the catalogue to a file

**Usage:** `/catalog export [FILE]`

Write the catalogue as YAML to FILE, or to standard output.

### Arguments

| Argument | Description |
| --- | --- |
| `FILE` | the output file |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /catalog edit

edit the catalogue in an editor

**Usage:** `/catalog edit`

Edit the catalogue with $VISUAL or $EDITOR. A session runs the
editor in the work pane and applies the edit when it ends.


### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /catalog validate

check the catalogue against the schema

**Usage:** `/catalog validate`

Check the catalogue of the branch against its schema.

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /catalog schema

write the catalogue schema

**Usage:** `/catalog schema`

Write the JSON Schema of the catalogue.

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /catalog reset

return to the embedded catalogue

**Usage:** `/catalog reset`

Remove the catalogue of the branch; the embedded one applies.

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /catalog sync

take the changes of the built-in catalogue

**Usage:** `/catalog sync`

Merge what changed in the built-in catalogue since the branch copied
it, such as new models. A value that both changed stays as the branch
has it. A session uses the catalogue of the program that runs it.


### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /catalog update

update the catalogue from the providers

**Usage:** `/catalog update [--curated] [--provider NAME] [PROVIDER...]`

Run `catalog_update/command` and store its output. The program
keeps only the credentials that `catalog_update/credentials`
names. A session runs it in the work pane.


### Arguments

| Argument | Description |
| --- | --- |
| `PROVIDER` | update only these providers |

### Options

| Option | Description |
| --- | --- |
| `--curated` | keep only the curated models |
| `--provider NAME` | update only this provider |
| `-h`, `--help` | show this help |

## /catalog refresh

refresh a provider from its model list

**Usage:** `/catalog refresh [PROVIDER]`

Fetch PROVIDER's `models_url` list and replace that provider's
offerings with the chat models it lists. The provider API key is
sent only when the catalogue says the list needs one (`models_key`),
and only to an address under the provider root. No conversation
identity is sent. A list that only names models keeps the price and
description of each offering, and leaves out a model that the
catalogue does not know (`--output json` names those, and the removed
ones). A failed fetch or validation leaves the catalogue unchanged.
With no PROVIDER, the provider of the selected model is used.


### Arguments

| Argument | Description |
| --- | --- |
| `PROVIDER` | the provider to refresh |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /schema

export the schemas that fyai supports

**Usage:** `/schema [--surface SURFACE] [WHAT]`

Write a schema document. `commands` gives the commands of one surface
with their descriptions and the JSON Schema of their arguments, so a
front end offers them without a list of its own. `config` gives the
schema of the configuration and `catalog` the schema of the catalogue.
Each command names its surfaces and its flags. The hidden commands
and options are left out. Use `--output json` for JSON.


### Arguments

| Argument | Description |
| --- | --- |
| `WHAT` | the schema to write (commands, config, catalog); default commands |

### Options

| Option | Description |
| --- | --- |
| `--surface SURFACE` | the surface whose commands are written; `all` writes every command and names its surfaces in each  (cli, session, all); default all |
| `-h`, `--help` | show this help |

**See also:** `/help config`, `/help catalog`

## /history

show the conversation of the branch

**Usage:** `/history [--first N] [--last N] [--range A,B] [--tool-detail MODE] [SELECTION...]`

**Aliases:** `transcript`, `display`

Render the stored conversation: the exchanges, the tool calls, and
their results. Select the exchanges with `--first N`, `--last N`, or
`--range A,B` (from 0, inclusive), or in a session with `all`,
`first N`, `last N`, or `range A,B`.

With `--output json` or `--output yaml`, write each stored message as
one document, as it streams.


### Arguments

| Argument | Description |
| --- | --- |
| `SELECTION` | all, first N, last N, or range A,B |

### Options

| Option | Description |
| --- | --- |
| `--first N` | the first N exchanges |
| `--last N` | the last N exchanges |
| `--range A,B` | the exchanges A to B, from 0, inclusive |
| `--tool-detail MODE` | how much of each tool result to show (none, brief, default, full) |
| `-h`, `--help` | show this help |

### Examples

    /history --last 2

show the last two exchanges

    /history --output json

write the messages as JSON Lines


**See also:** `/help output`

## /auth

manage the subscription login of a provider

**Usage:** `/auth [PROVIDER] {accounts|info|login|logout|status|usage} ...`

Manage the machine-local ChatGPT subscription credentials. PROVIDER
names the subscription provider. Login and status support only
`openai`; `usage` also supports a provider whose catalogue entry has
a `usage_url`.


### Commands

| Command | Description |
| --- | --- |
| `accounts` | list saved ChatGPT registrations |
| `info` | show the subscription and the account |
| `login` | sign in to the subscription |
| `logout` | sign out and remove the credentials |
| `status` | show the login and the health of the credentials |
| `usage` | show recorded usage and subscription settings |

### Arguments

| Argument | Description |
| --- | --- |
| `PROVIDER` | the subscription provider; default openai |

With no command, `status` runs.

**See also:** `/help api-key`

## /auth status

show the login and the health of the credentials

**Usage:** `/auth status`

Show the login and the health of the stored credentials.

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /auth info

show the subscription and the account

**Usage:** `/auth info`

Show the details of the subscription and the account.

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /auth usage

show recorded usage and subscription settings

**Usage:** `/auth usage`

Show the usage meters of the subscription of the named or selected
provider (ChatGPT, `claude-code` or `opencode-go`), else the token
totals of the selected conversation. The ChatGPT settings link is
shown only for that subscription.


### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /auth login

sign in to the subscription

**Usage:** `/auth login [--device-code] [--account CLIENT_ID] [--new-account] [--no-browser] [--manual]`

Register fyai and authorize ChatGPT plan usage with a browser and
a loopback callback. Reuse the active registration, select one with
`--account`, or add one with `--new-account`. `--no-browser` writes
the URL; `--manual` reads a complete pasted redirect URL. Device-code
registration is not supported. `^C` or Escape cancels.


### Options

| Option | Description |
| --- | --- |
| `--device-code` | reject the unsupported legacy device-code flow |
| `--account CLIENT_ID` | reuse the issued client ID of a saved account |
| `--new-account` | register another ChatGPT account or workspace |
| `--no-browser` | write the URL and start no browser |
| `--manual` | paste the complete redirect URL back without a local browser |
| `-h`, `--help` | show this help |

## /auth accounts

list saved ChatGPT registrations

**Usage:** `/auth accounts`

List saved accounts and workspace registrations without tokens.

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /auth logout

sign out and remove the credentials

**Usage:** `/auth logout`

Revoke the login when the provider allows it, and remove the local
tokens. Keep the client registration and host ID for later sign-in.


### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /inbox

list the deliveries that wait in a branch, or add one

**Usage:** `/inbox {add|list} ...`

The deliveries that a session accepts for its branch wait in the inbox
of the branch until a turn takes them (`help events`). Each lane, one
writer, numbers its deliveries; the fence of a lane is the last that a
turn took, and a delivery past it waits. `inbox list` shows what waits;
`inbox add` writes a delivery as another writer of the branch would, so
that a session that runs the branch, or starts on it later, takes it.


### Commands

| Command | Description |
| --- | --- |
| `add` | add a delivery to the inbox of a branch |
| `list` | list the deliveries that wait, or the fences |

With no command, `list` runs.

## /inbox list

list the deliveries that wait, or the fences

**Usage:** `/inbox list [--fences] [--cursors] [BRANCH]`

List the deliveries of the inbox of BRANCH (the current one) that no
turn has taken, as the published root has them. With `--fences`,
list the fence of each lane instead; with `--cursors`, the cursor
that the branch holds for each source that sends events again.


### Arguments

| Argument | Description |
| --- | --- |
| `BRANCH` | the branch (default the current one) |

### Options

| Option | Description |
| --- | --- |
| `--fences` | list the fence of each lane |
| `--cursors` | list the cursor of each source |
| `-h`, `--help` | show this help |

## /inbox add

add a delivery to the inbox of a branch

**Usage:** `/inbox add [--received TIME] BRANCH LANE TEXT...`

Add TEXT to the inbox of BRANCH, a stored branch, as a delivery of
the lane LANE, which names the writer. The next seq of the lane is
taken in the root that the publish wins on; a lost race reads the
root again. The head of the branch does not move. A session that
runs the branch takes the delivery as an event the next time it
follows the branch, and one that starts later takes it at its
first look. `--received` says when it was received, so that a
delivery that waited can be planted: epoch seconds, or a time
before now such as `-90s`, `-30min`, `-3h` or `-2d`. The model is
told of a delivery that waited past `events.stale`, and does not
get one that waited past `events.max_age`.


### Arguments

| Argument | Description |
| --- | --- |
| `BRANCH` | the stored branch |
| `LANE` | the lane, which names the writer |
| `TEXT` | the text for the model |

### Options

| Option | Description |
| --- | --- |
| `--received TIME` | when it was received: epoch seconds, or -90s, -30min, -3h, -2d (default now) |
| `-h`, `--help` | show this help |

## /event

make an event of an event source, to try its routes

**Usage:** `/event [--id ID] SOURCE KIND JSON...`

Make an event of KIND with JSON, a JSON object, as its data, as if the
event source SOURCE had sent it. SOURCE is an event source of the MCP
client, one that fyai starts or one that attached, or a built-in
source: `fleet` (kind `session_state`), `agents` (kind `message`),
`monitor` (kinds `lines` and `ended`) or `subagents` (kinds `lifecycle`
and `notice`). A source of the MCP client of that name wins over a
built-in one. The event is checked against the schema of its kind and
goes through the principals and the route of the source as any event,
so a route that sends events to their conversations sends it to the
branch of its conversation, and `fleet.events`, `agents.events`,
`monitor.events` or `subagents.events` apply to a built-in source. The
source hears neither its acknowledgement nor its rejection, but a bound
action that the model calls for it runs on the source as for a real
event. The id is `manual-N-TIME` unless `--id` gives one.


### Arguments

| Argument | Description |
| --- | --- |
| `SOURCE` | the event source, an MCP server or a built-in source |
| `KIND` | the kind of the event |
| `JSON` | the data of the event, a JSON object |

### Options

| Option | Description |
| --- | --- |
| `--id ID` | the id of the event |
| `-h`, `--help` | show this help |

## /mcp

inspect and control the MCP servers

**Usage:** `/mcp {event|login|logout|off|on|status|tools} ...`

In a session, show the MCP servers, sign in to or out of one, turn
them all on or off, or make an event of an event source. A verb
imports the OAuth client of a server.


### Commands

| Command | Description |
| --- | --- |
| `event` | make an event of an event source (deprecated, use /event) |
| `login` | sign in to an MCP server |
| `logout` | sign out of an MCP server |
| `off` | turn the MCP servers off |
| `on` | turn the MCP servers on |
| `status`, `show` | show the MCP servers and their state |
| `tools` | list the tools of the MCP servers |

With no command, `status` runs.

## /mcp status

show the MCP servers and their state

**Usage:** `/mcp status`

**Aliases:** `show`

Show the live MCP connections, or the configured servers.

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /mcp tools

list the tools of the MCP servers

**Usage:** `/mcp tools [NAME]`

List the tools of the live MCP servers (of the server NAME, if
given) with their titles and hints: `!` marks a tool that is
destructive and not read-only, `ro` read-only, `idem` idempotent
and `open` one that reaches outside. The hints are the server's
claims; they change no permission.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the server |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /mcp login

sign in to an MCP server

**Usage:** `/mcp login NAME`

Start the OAuth sign-in of the server NAME.

### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the server |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /mcp logout

sign out of an MCP server

**Usage:** `/mcp logout NAME`

Remove the credentials of the server NAME.

### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the server |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /mcp event

make an event of an event source (deprecated, use /event)

**Usage:** `/mcp event [--id ID] NAME KIND JSON...`

Deprecated: `/event` does this for any source, a built-in one too;
this stays as an alias for a source of the MCP client.

Make an event of KIND with JSON, a JSON object, as its data, as if
the event source NAME had sent it. It is checked against the schema of its
kind and goes through the principals and the route of the source as
any event, so a route that sends events to their conversations
sends it to the branch of its conversation. The source hears neither
its acknowledgement nor its rejection, but a bound action that the
model calls for it runs on the source as for a real event. The id
is `manual-N-TIME` unless `--id` gives one.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the event source |
| `KIND` | the kind of the event |
| `JSON` | the data of the event, a JSON object |

### Options

| Option | Description |
| --- | --- |
| `--id ID` | the id of the event |
| `-h`, `--help` | show this help |

## /mcp on

turn the MCP servers on

**Usage:** `/mcp on`

Turn the MCP servers on and store `mcp/enabled`.

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /mcp off

turn the MCP servers off

**Usage:** `/mcp off`

Turn the MCP servers off and store `mcp/enabled`.

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /btw

ask a side question in a tile

**Usage:** `/btw QUESTION...`

Ask QUESTION on a side branch, `agent:btw-N`, forked from the head,
while a turn runs. The answer stays in its tile until Escape, the
close button, or `/kill`.


### Arguments

| Argument | Description |
| --- | --- |
| `QUESTION` | the question |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /branches

open the branch browser

**Usage:** `/branches`

Open the browser of the branches of the arena.

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /resume

resume another session

**Usage:** `/resume [--all] [SESSION]`

**Aliases:** `switch`

Continue a stored session, selected for this invocation: HEAD does
not move, and the working directory does not change. SESSION names
it; with none, the picker selects. `--last` resumes the session
updated last. The sessions that started in this directory are
offered; `--all` offers every one. A session that a server runs is
joined. The session that this command leaves goes on at a server when it
does work, and ends when it is idle.


### Arguments

| Argument | Description |
| --- | --- |
| `SESSION` | the session |

### Options

| Option | Description |
| --- | --- |
| `--all` | offer the sessions of every directory |
| `-h`, `--help` | show this help |

## /background

leave the terminal and let a server keep the session

**Usage:** `/background`

**Aliases:** `detach`

Give the session to a server of this project and leave the terminal, at
any time: a turn and its tools go on as they are. In a session that a
server holds already, it only closes this client. With no turn running,
the server parks the session until `fyai serve stop`. The server stops
when no turn runs, no client is attached and no session is parked.
`fyai resume` lists the session and joins it. A session that runs in the
terminal process (`FYAI_NO_SPLIT`) cannot do this.


### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /jump

go into a session of the fleet

**Usage:** `/jump [--split] NAME`

Go into the session NAME of the fleet (PROJECT:BRANCH, BRANCH of this
project, or PROJECT alone, which takes its `main` session, else its
first) and control it in this terminal; `/root` comes back. This
session goes to a server as `/background` leaves it, and goes on there.
A session that no process runs starts; one that another client drives
is watched. `fleet list` names the sessions. With `--split` this
session stays, and the client of NAME is a tile of the work pane beside
it (see `/split`).


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the session, as PROJECT:BRANCH, BRANCH or PROJECT |

### Options

| Option | Description |
| --- | --- |
| `--split` | open the session in a tile and keep this one |
| `-h`, `--help` | show this help |

## /split

open a second session of this branch in a tile

**Usage:** `/split [NAME]`

Open a session of its own in a tile of the work pane, on the branch of
this session. Both sessions are whole and take every command. The branch
stays one while only one of them commits. The one that commits second
moves to a new `session/` branch that starts where it started, as
`/btw` does at once. With NAME (PROJECT:BRANCH, BRANCH of this project,
or PROJECT alone) the tile watches that session of the fleet, as
`/jump --split` does; that needs a session that runs at a worker.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the session to show, as PROJECT:BRANCH, BRANCH or PROJECT |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /root

go back to the session that the jump came from

**Usage:** `/root`

Leave this session as it was and go back to the session that `/jump`
came from (`$FYAI_FLEET_RETURN` of this client). In a session that no
jump reached, the client says so and ends; the session stays.


### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /continue

continue the conversation without a message

**Usage:** `/continue`

Run the model on the conversation as it stands, with no new message.
It continues a turn that stopped after a round of tools, such as one
that `/background` or the tool limit ended.


### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /zoom

give a live tile the pane and the keys

**Usage:** `/zoom [NAME]`

Give the tile NAME, or the newest tile, the pane and the keys, to
type into a shell or a sub-agent. `Ctrl-]` comes back; `/zoom off`
shows every tile again.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the tile, or off |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /page

show and review the page of the screen

**Usage:** `/page {review|show} ...`

Show the page that draws the screen, or paint and name its areas to
see which part of the page document draws which rows.


### Commands

| Command | Description |
| --- | --- |
| `review` | paint and name the areas of the screen |
| `show` | show the page of the screen and its state |

With no command, `show` runs.

## /page show

show the page of the screen and its state

**Usage:** `/page show`

Show the page document in use, and the state, source, and regions of the last frame.

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /page review

paint and name the areas of the screen

**Usage:** `/page review [ON|OFF]`

Give each area of the live page a colour and write its name at its
top left: each slot, and each row by the flag that shows it or the
page it comes from. Without ON or OFF the review is turned over.


### Arguments

| Argument | Description |
| --- | --- |
| `ON|OFF` | turn the review on or off (on, off) |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /sessions

list the live shell sessions and sub-agents

**Usage:** `/sessions`

List the live shell sessions and sub-agents of the work pane.

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /todo

show or clear the todo list of the branch

**Usage:** `/todo {clear|show} ...`

The todo list is branch state, as the configuration is: `todo_write`
replaces it, `todo` shows it, and `todo clear` drops it. A sub-agent
branch inherits a copy of the list of its parent.


### Commands

| Command | Description |
| --- | --- |
| `clear` | drop the todo list |
| `show`, `list` | show the todo list |

With no command, `show` runs.

## /todo show

show the todo list

**Usage:** `/todo show`

**Aliases:** `list`

Show the todo list of the branch.

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /todo clear

drop the todo list

**Usage:** `/todo clear`

Drop the todo list of the branch.

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /skill

import, show, or remove the skills of the branch

**Usage:** `/skill {disable|edit|enable|exec|export|files|import|list|new|remove|show} ...`

A skill is a SKILL.md with its supporting files: instructions that the
model loads with the `skill` tool when a task needs them, or that you
run with `/NAME ARGS`. Skills are branch state, as the configuration is:
`skill import` reads them into the store of the branch, and a new
session, a new branch, and a sub-agent take them with the
configuration. Nothing is read from the filesystem until you import it.


### Commands

| Command | Description |
| --- | --- |
| `disable` | keep skills stored but unused |
| `edit` | edit a skill in an editor |
| `enable` | let the model and /NAME run skills again |
| `exec` | run a skill as a turn |
| `export` | write a skill, or one of its files, to a directory |
| `files` | list the supporting files of a skill |
| `import` | store skills, or a supporting file, from the filesystem |
| `list` | list the skills |
| `new` | write a new skill in an editor |
| `remove`, `rm` | remove skills, or a supporting file |
| `show` | show a skill |

With no command, `list` runs.

## /skill list

list the skills

**Usage:** `/skill list`

List the skills of the branch.

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /skill show

show a skill

**Usage:** `/skill show NAME [FILE]`

Show the SKILL.md of a skill as it is stored, or one of its
supporting files.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the skill |
| `FILE` | a supporting file of the skill |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /skill import

store skills, or a supporting file, from the filesystem

**Usage:** `/skill import [--claude SCOPE] [-f] [--into NAME] [--as FILE] [PATH]`

Read the skill at PATH into the store of the branch: a SKILL.md, a
directory that holds one, or a directory of such directories. The
text files beside SKILL.md are stored with it. The front matter is
checked against the skill schema. With `--into NAME`, PATH is one
text file that is stored as a supporting file of that skill, under
its base name or the path that `--as` gives.

`--claude SCOPE` takes no PATH: it imports the skills of Claude
Code. `project` reads .claude in the current directory, `user` reads
$CLAUDE_CONFIG_DIR or ~/.claude with the skills that claude.ai
synced, `plugins` reads the installed plugins, each skill named
after its plugin as PLUGIN-NAME, and `all` reads them in that order.
A skills directory gives a skill per SKILL.md, and a commands
directory a skill per Markdown file. The first source of a name
wins. A file that cannot be read is skipped with a warning.

PATH `mcp:SERVER:NAME` stores the skill NAME of a connected MCP
server as a skill of the branch.


### Arguments

| Argument | Description |
| --- | --- |
| `PATH` | the SKILL.md or the directory, or mcp:SERVER:NAME |

### Options

| Option | Description |
| --- | --- |
| `--claude SCOPE` | import the skills and commands of Claude Code (project, user, plugins, all) |
| `-f`, `--force` | replace a stored skill of the same name |
| `--into NAME` | store the file PATH as a supporting file of this skill |
| `--as FILE` | the relative path of the supporting file (with --into) |
| `-h`, `--help` | show this help |

## /skill remove

remove skills, or a supporting file

**Usage:** `/skill remove [--file FILE] NAME...`

**Aliases:** `rm`

Remove skills from the store of the branch. With `--file`, remove
that supporting file of the one skill named.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the skills |

### Options

| Option | Description |
| --- | --- |
| `--file FILE` | remove this supporting file of the skill |
| `-h`, `--help` | show this help |

## /skill new

write a new skill in an editor

**Usage:** `/skill new NAME`

Open $VISUAL or $EDITOR on a SKILL.md template for a new skill, and
store the skill when the editor ends. A session runs the editor in
the work pane. A text that the skill schema refuses is kept in its
file, which the error names.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the name of the new skill |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /skill edit

edit a skill in an editor

**Usage:** `/skill edit NAME [FILE]`

Open $VISUAL or $EDITOR on the SKILL.md of a skill, or on one of its
supporting files, and store the edit when the editor ends. A file
that the skill does not hold yet is added. The front matter is
checked as an import checks it; a text that fails is kept in its
file, which the error names.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the skill |
| `FILE` | a supporting file of the skill, instead of SKILL.md |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /skill exec

run a skill as a turn

**Usage:** `/skill exec NAME [ARGS...]`

Run the skill NAME with ARGS as a turn of the conversation, as
/NAME ARGS does. Use it for a skill whose name a command takes, and
on the command line, where it runs one turn.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the skill |
| `ARGS` | the arguments of the skill |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /skill enable

let the model and /NAME run skills again

**Usage:** `/skill enable NAME...`

Enable skills that `skill disable` disabled.

### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the skills |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /skill disable

keep skills stored but unused

**Usage:** `/skill disable NAME...`

Disable skills: they stay stored, but the model does not see them
and /NAME does not run them. The state belongs to the branch, not to
the SKILL.md, and an export leaves it out.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the skills |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /skill files

list the supporting files of a skill

**Usage:** `/skill files NAME`

List the supporting files of a skill with their sizes.

### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the skill |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /skill export

write a skill, or one of its files, to a directory

**Usage:** `/skill export [--file FILE] NAME DIR`

Write the SKILL.md and the supporting files of a skill under DIR. A
file that exists is not replaced. With `--file`, write that
supporting file alone, as DIR/FILE; a DIR of `-` writes it to
standard output as it stands.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the skill |
| `DIR` | the directory to write, or - for standard output |

### Options

| Option | Description |
| --- | --- |
| `--file FILE` | write this supporting file alone |
| `-h`, `--help` | show this help |

## /undo

take back the changes of a group of tool calls

**Usage:** `/undo [N]`

Take the project back from what the newest group of tool calls left to what it
had before them. A group is a response of the model whose calls ran a program,
and whose changes were shown as a diff (see view/tool_diff). A path that still
has what the group left takes what it had; a path that you or another call
changed since is a conflict and stays as it is. Give N to take back the Nth
newest group; the groups of the session are kept, the newest sixteen.


### Arguments

| Argument | Description |
| --- | --- |
| `N` | which group to take back, 1 for the newest; default 1 |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /kill

stop a shell, a sub-agent, a monitor or a daemon

**Usage:** `/kill [--all] [NAME]`

Stop the live shell session, sub-agent, monitor or background command
NAME. A name that none of them has is a daemon: its label (the
`FYAI_DAEMON` variable of the process), or the pid that `list daemons`
shows. It gets SIGTERM, and SIGKILL after `sandbox_grace_ms`.

`--all` stops all of them, closes the `/btw` panels and finished shell
tiles, and stops the event sources that the model started. It does not
cancel the waits and questions of the model.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | what to stop; a daemon is its label or pid |

### Options

| Option | Description |
| --- | --- |
| `--all` | stop everything instead of one name |
| `-h`, `--help` | show this help |

## /image

attach an image to the next message

**Usage:** `/image {add|clear|list|paste} ...`

Attach an image to the next message the model reads. An attachment is
sent whole, so it is bounded by `media/max_bytes`, and one message
carries at most `media/max_per_message` of them. The message holds
the bytes, so they are kept in the arena with the conversation. A path
that starts with `~/` is under the home directory, here and wherever
a command takes the path of an attachment.

A path in a typed line is text, unless `@` comes before it: `@PATH`
attaches the file as `attach` does. An image also enters through
`image add`, through `image paste`, or through an option that names
it.


### Commands

| Command | Description |
| --- | --- |
| `add` | attach an image from a file |
| `clear` | drop the images that wait for the next message |
| `list` | list the images that wait for the next message |
| `paste` | attach the image in the clipboard |

## /image add

attach an image from a file

**Usage:** `/image add [--media-type TYPE] [--name NAME] PATH`

Attach the image in PATH to the next message. The type is read from
the bytes; a stated type that does not match them is an error.


### Arguments

| Argument | Description |
| --- | --- |
| `PATH` | the file that holds the image |

### Options

| Option | Description |
| --- | --- |
| `--media-type TYPE` | the type of the image; read from the bytes when not given |
| `--name NAME` | what to call the image; the file name when not given |
| `-h`, `--help` | show this help |

### Examples

    /image add shot.png

attach shot.png to the next message


## /image paste

attach the image in the clipboard

**Usage:** `/image paste [--name NAME]`

Attach the image held in the system clipboard to the next message.
No escape sequence reads a clipboard, so this runs a helper: set
`media/clipboard_command`, else `wl-paste`, `xclip`, `xsel`, or
`pngpaste` is used.


### Options

| Option | Description |
| --- | --- |
| `--name NAME` | what to call the image |
| `-h`, `--help` | show this help |

## /image clear

drop the images that wait for the next message

**Usage:** `/image clear`

Drop every attachment that waits for the next message.

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /image list

list the images that wait for the next message

**Usage:** `/image list`

List the attachments that the next message carries.

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /attach

attach a file to the next message

**Usage:** `/attach PATH`

Attach the file at PATH to the next message the model reads, by what
it holds. An image is attached as `image add` does. A UTF-8 text file with
no control character but the blanks of text, of at most 256 KiB or
`media/max_bytes` when that is smaller, is attached as its text, which
the model reads after the words of the message; the transcript shows
one row for it. Any other file is refused. A path that starts with
`~/` is under the home directory.

In a typed line, `@PATH` does the same: `look at @shot.png`. A path
with blanks is quoted, `@"my shot.png"`, or escapes them,
`@my\ shot.png`. `\@` and `@@` are a literal `@`. A line with a mention
that cannot attach is not sent. The task of `agent` is not a typed
line: its `@PATH` is text.


### Arguments

| Argument | Description |
| --- | --- |
| `PATH` | the file to attach |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

### Examples

    /attach notes.txt

attach the text of notes.txt to the next message

    /attach ~/shot.png

attach the image in shot.png in the home directory


## /status

show the model, provider, login, and use

**Usage:** `/status`

Show the model, the provider, the login, and the token use of the session.

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /profiles

list the egress profiles of the credential transport

**Usage:** `/profiles [--agent AGENT]`

List the egress profiles of the credential transport and whether the
agent may use each one. The agent is the session itself, or with
`--agent` a sub-agent that it started, by the name it was delegated
under, its branch, or its transport execution number. A credential
source is named, never its value.


### Options

| Option | Description |
| --- | --- |
| `--agent AGENT` | list for this sub-agent instead of the session |
| `-h`, `--help` | show this help |

## /usage

show recorded usage and subscription settings

**Usage:** `/usage`

Show the usage meters of the subscription of the selected provider,
else the token totals of the selected conversation.


### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /tools

list the tools of a coding agent

**Usage:** `/tools [--full] [AGENT]`

List the tools of the coding agents of the catalogue; `/catalog tools` is the same.

### Arguments

| Argument | Description |
| --- | --- |
| `AGENT` | the agent |

### Options

| Option | Description |
| --- | --- |
| `--full` | show the complete tool descriptions |
| `-h`, `--help` | show this help |

## /exit

leave the session

**Usage:** `/exit`

**Aliases:** `quit`

Leave the session.

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /reload

restart the current session

**Usage:** `/reload`

Commit the current branch and restart fyai on it. Live shells and sub-agents must finish or close first. A transient session and a pinned root cannot be reloaded.

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /session

set the isolation of this session and move work between it and the project

**Usage:** `/session {adopt|answer|interrupt|kill|list|new|pull|push|sandbox|send|status} ...`

The isolation of the session. With no subcommand, show the state.
`sandbox` shows and changes the sandbox of the tools. A session that runs in a view moves work between
its view and the project: `push` writes its changes into the project, and
`pull` replaces the view with the project as it is now.


### Commands

| Command | Description |
| --- | --- |
| `adopt` | make a live session a member of this root session |
| `answer` | answer the question of a live session |
| `interrupt` | interrupt the turn of a live session |
| `kill` | end a live session |
| `list`, `ps` | list the live sessions of the project |
| `new` | start a new session with an empty conversation |
| `pull` | take the project as it is now into the session |
| `push` | apply the changes of the session to the project |
| `sandbox` | show or change the sandbox of this session |
| `send` | send a message to a session |
| `status` | show the isolation of this session |

With no command, `status` runs.

**See also:** `/help view`, `/help reload`

## /session list

list the live sessions of the project

**Usage:** `/session list`

**Aliases:** `ps`

List the sessions that a server of this project runs: the branch,
what it does (`idle`, `running` or `waiting` for an answer), whether a
client is attached, and the process of its worker. A session that no
server runs is not live; `resume` lists the stored ones.


### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /session kill

end a live session

**Usage:** `/session kill [--force] NAME`

End the live session BRANCH at its server: its worker gets SIGTERM, and
its clients see the session end. The branch keeps the turns that were
stored; a turn in flight is lost. With `--force` the worker gets
SIGKILL at once. `PROJECT:BRANCH` names a session of another project
of the fleet (`fleet list`).


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the live session, as BRANCH or PROJECT:BRANCH |

### Options

| Option | Description |
| --- | --- |
| `--force` | send SIGKILL, with no grace |
| `-h`, `--help` | show this help |

## /session send

send a message to a session

**Usage:** `/session send [--from NAME] [--wait] NAME TEXT...`

Send TEXT to the session NAME (BRANCH, or PROJECT:BRANCH of the
fleet), also to one that a client drives. The model gets it as the
event `[message 'FROM']` with the text as its body: an idle session
runs a turn for it, a running one reads it at its next round. A client
of the session sees it as it sees an event. A stored session that no
process runs starts at the server of its project, parked. With
`--wait` the command returns when the session has published the turn
that holds the message, and fails when the session ends first. The
message is an event of the source `agents`: `agents.events` can
route it, and a message that the route drops or the schema rejects
fails the command with the reason.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the live session, as BRANCH or PROJECT:BRANCH |
| `TEXT` | the message |

### Options

| Option | Description |
| --- | --- |
| `--from NAME` | who the message is from (default user) |
| `--wait` | return when the session has published the message |
| `-h`, `--help` | show this help |

## /session interrupt

interrupt the turn of a live session

**Usage:** `/session interrupt NAME`

Interrupt the turn that the live session NAME runs, as Escape does in
the session. A session with no turn is not changed.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the live session, as BRANCH or PROJECT:BRANCH |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /session answer

answer the question of a live session

**Usage:** `/session answer [--request ID] NAME ANSWER...`

Answer the first question that the live session NAME waits on: the
number of an option, from 1, or any other text. A set of several
questions needs its answers in the session. `--request ID` answers the
question ID (`question.id` of `fleet list`) and no other: when that
question is no longer open, because another client answered it,
the command refuses the answer.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the live session, as BRANCH or PROJECT:BRANCH |
| `ANSWER` | the number of an option, or the text of the answer |

### Options

| Option | Description |
| --- | --- |
| `--request ID` | answer only the question ID, as `fleet list` names it |
| `-h`, `--help` | show this help |

## /session adopt

make a live session a member of this root session

**Usage:** `/session adopt NAME [TEXT...]`

Make the live session NAME (PROJECT:BRANCH, or BRANCH of this project)
that a person started a member of this root session: it gets this
session as its parent, and this session keeps a task for it with TEXT
and hears of it as of any member. NAME must run at a server. Only a
root session adopts, and not above `fleet/max_live` members.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the live session, as PROJECT:BRANCH or BRANCH |
| `TEXT` | what the session does, for the task |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /session new

start a new session with an empty conversation

**Usage:** `/session new`

Start a new `session/` branch with the configuration of the current
branch and no conversation, and continue on it. The branch that the
session leaves is not changed: `resume` returns to it. `clear` empties
the current branch instead. A session that does work (a turn, a tool
session, an agent, a question) goes on at a server, and `session list`
shows it; an idle one ends.


### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /session push

apply the changes of the session to the project

**Usage:** `/session push [--dry-run] [PATH...]`

Write the changes of a session that runs in a view into the project, as
`view apply` does: a path that the project still has as the view began
with it takes the result, a path that already equals the result is left
alone, and a path that the project and the session changed differently
is a conflict, reported and not changed. Name paths to apply only those.
The session keeps running on its view. The view cannot reach the project,
so the supervisor of the session, which stays outside it, does the work.


### Arguments

| Argument | Description |
| --- | --- |
| `PATH` | the paths to apply, relative to the project; omit to apply every change |

### Options

| Option | Description |
| --- | --- |
| `--dry-run` | report what would change and write nothing; default false |
| `-h`, `--help` | show this help |

## /session pull

take the project as it is now into the session

**Usage:** `/session pull [--discard]`

Replace the view of the session with a fresh capture of the project, and
start the session again on it, on the same branch. The replacement drops
the changes of the view, so a session that has some is not replaced:
push them first, or give `--discard`. A restart ends the shells and
sub-agents of the session, so they must finish first.


### Options

| Option | Description |
| --- | --- |
| `--discard` | drop the changes of the view instead of refusing; default false |
| `-h`, `--help` | show this help |

## /session status

show the isolation of this session

**Usage:** `/session status`

Show the credential transport, the sandbox, the views of sub-agents and
the view that the session itself runs in, and whether a restart is still
to apply what is stored.


### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /session sandbox

show or change the sandbox of this session

**Usage:** `/session sandbox {layer|profile|show} ...`

The sandbox of the tools of this session. It is a stack: the profile
that `sandbox_profile` names, with the layers that it consists of, and
the layers of `sandbox_layer` on top. With no subcommand, show the
stack and the policy that results. `profile` selects the profile and
`layer` adds or removes layers.


### Commands

| Command | Description |
| --- | --- |
| `layer` | list, add or remove the sandbox layers of the session |
| `profile` | select the sandbox profile of the tools, or list the profiles |
| `show` | show the sandbox stack of this session |

With no command, `show` runs.

## /session sandbox show

show the sandbox stack of this session

**Usage:** `/session sandbox show`

Show what each layer of the sandbox of the session does, in the
order in which they apply, and then the policy that results. A
later row wins over an earlier one for the same path or port.


### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /session sandbox profile

select the sandbox profile of the tools, or list the profiles

**Usage:** `/session sandbox profile [NAME]`

Select the sandbox profile that confines the tools, `sandbox_profile`,
by name. The profile is stored, with the view of the session that it
asks for (`view`), and the session starts again to apply it, as
`/reload` does, so live shells and sub-agents must finish first. A
session that runs in a view is started again by its supervisor, which
first applies the changes of the view to the project, as `/session
push` does, and refuses when a path conflicts: nothing changes then. The
new session runs in a view or outside one as the profile says. The
credential transport stays as it is: `agent/transport_isolation`
or the `transport` layer sets it. The layers of the session are
removed, except a layer that only turns on the transport. With no name, list the profiles and mark the current one. `none` confines
nothing; the others are the built-in `dev` and `lockdown` and those of
`sandbox_profiles`. A profile can use `{{hostname}}`,
`{{os}}`, `{{arch}}` and `{{host_specific}}` in its paths.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the profile to select |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /session sandbox layer

list, add or remove the sandbox layers of the session

**Usage:** `/session sandbox layer {add|clear|list|remove} ...`

The layers of `sandbox_layer`, which apply over the sandbox profile
of the session. A layer is a narrow piece of policy of
`sandbox_layers`, such as the network ports of the package
registries; a later one wins for the same path or port. `add`,
`remove` and `clear` store the list, and the session starts again
to apply it, as `/session sandbox profile` does, so live shells and
sub-agents must finish first.


### Commands

| Command | Description |
| --- | --- |
| `add` | add sandbox layers to the session |
| `clear` | remove all sandbox layers from the session |
| `list` | show the layers of the session and those there are |
| `remove` | remove sandbox layers from the session |

With no command, `list` runs.

## /session sandbox layer list

show the layers of the session and those there are

**Usage:** `/session sandbox layer list`

Show the layers of the session and those there are. `fyai
sandbox layers` lists them with their descriptions.


### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /session sandbox layer add

add sandbox layers to the session

**Usage:** `/session sandbox layer add NAME...`

Add each NAME at the end of the layers of the session, in the
order given. A layer that the session has already stays where
it is.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the layers to add |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /session sandbox layer remove

remove sandbox layers from the session

**Usage:** `/session sandbox layer remove NAME...`

Remove each NAME from the layers of the session. A name that is
not a layer of the session is an error, and then nothing is
removed. A layer that the profile itself consists of cannot be
removed here.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the layers to remove |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /session sandbox layer clear

remove all sandbox layers from the session

**Usage:** `/session sandbox layer clear`

Remove every layer of the session. The layers that the profile
consists of stay.


### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /fleet

the projects and sessions under the root project

**Usage:** `/fleet {create|kill|list|panel|read|scan|search|start|task|tasks|top} ...`

The fleet of the root project: the topmost project above this one, and
every project below it. A project is a directory whose `.fyai` holds an
arena; a scan finds them, so no project is registered by hand
(`fleet/scan` in the configuration). A session is stored in its project
whether a process runs it or not. The stored configuration of the root
sets the scan: `fyai config set fleet/scan/depth 2` there.


### Commands

| Command | Description |
| --- | --- |
| `create` | make a project below the root, and start a session in it |
| `kill` | end every live session of the fleet |
| `list` | list every session under the root |
| `panel` | show or hide the fleet panel |
| `read` | read the last turns of a session of the fleet |
| `scan` | list the projects under the root |
| `search` | find sessions and tasks by their words |
| `start` | start a session of a project with a task |
| `task` | mark a task of this root session |
| `tasks` | list the tasks of the root sessions |
| `top` | watch the fleet and answer it from one overview |

With no command, `list` runs.

## /fleet list

list every session under the root

**Usage:** `/fleet list [PROJECT]`

List the sessions of every project under the root: the project
(relative to the root), the branch, what it does, whether a client
drives it, and the process of its worker. A session that a server
lists is `idle`, `running` or `waiting`. A session that no server
lists is `stored`; one whose stored work names a process that still
runs is `running` with no server, and one whose process was lost is
`lost`: a start restores its work. With PROJECT, list only the
sessions of that project and the projects below it (`.` is the
root project).


### Arguments

| Argument | Description |
| --- | --- |
| `PROJECT` | only the sessions of this project and below |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /fleet panel

show or hide the fleet panel

**Usage:** `/fleet panel [VALUE]`

With no value, show whether the fleet panel of the page is on. With
`on` or `off`, show or hide it for this session. The panel lists the
members that a root session supervises; `fleet/panel` is the key.


### Arguments

| Argument | Description |
| --- | --- |
| `VALUE` | on or off (on, off) |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /fleet kill

end every live session of the fleet

**Usage:** `/fleet kill [-f] [PROJECT]`

End the live sessions of the fleet, as `session kill` ends one: each
worker gets SIGTERM and its clients see the session end. The branches
keep the turns that were stored; a turn in flight is lost. With
PROJECT, end only the sessions of that project and the projects below
it. From a session, the session that runs the command stays. With
`--force` each worker gets SIGKILL at once. A session that refuses is
listed as `refused`.


### Arguments

| Argument | Description |
| --- | --- |
| `PROJECT` | only the sessions of this project and below |

### Options

| Option | Description |
| --- | --- |
| `-f`, `--force` | kill each worker at once (SIGKILL) |
| `-h`, `--help` | show this help |

## /fleet start

start a session of a project with a task

**Usage:** `/fleet start [--branch BRANCH] PROJECT TASK...`

Start a session in PROJECT (a directory relative to the root; `.` is
the root) at the server that runs its sessions, with TASK as its first
message. The session runs with no client, and the server keeps it
after its turn: `fleet list` shows it, `session send` gives it more,
and `resume` joins it. Its branch is `--branch`, or `fleet/` and the
first words of the task. From a session, a project that no server
serves gets a server of its own. From the command line a server must
run for the project or above it: `fyai serve --daemon` in the root;
a project under a server that serves once gets a server of its own.
In a session, the new session
records this one as the session that started it, and a session of
the root keeps the task in its branch (`fleet tasks`).


### Arguments

| Argument | Description |
| --- | --- |
| `PROJECT` | the project, relative to the root |
| `TASK` | the first message of the session |

### Options

| Option | Description |
| --- | --- |
| `--branch BRANCH` | the branch of the session |
| `-h`, `--help` | show this help |

## /fleet create

make a project below the root, and start a session in it

**Usage:** `/fleet create [--branch BRANCH] [--default-config] PROJECT [TASK...]`

Make the directory PROJECT (a path of plain names, relative to the
root; each name is made when it is missing) and create the arena of a
project in it, as `fyai init` does there. A directory that holds a
project is kept as it is. The project takes the configuration of the
session or command that makes it (the root's own, in the root), not
its `fleet/root`; `--default-config` takes the sample configuration
that `fyai init` stores instead. With TASK, start a session in the project as
`fleet start` does, on `--branch` or on `fleet/` and the first words
of the task. In a session of the root, the model calls it with the
`create` action of the `fleet` tool.


### Arguments

| Argument | Description |
| --- | --- |
| `PROJECT` | the project, a path of names relative to the root |
| `TASK` | the first message of a session in the project |

### Options

| Option | Description |
| --- | --- |
| `--branch BRANCH` | the branch of the session |
| `--default-config` | store the sample configuration, not the one of this project |
| `-h`, `--help` | show this help |

## /fleet top

watch the fleet and answer it from one overview

**Usage:** `/fleet top`

Show every session of the fleet, those that wait on a question
first, the longest waiting first, with what each waits on or does.
From the overview, answer a question (`a`), send a message (`m`),
interrupt (`I`), and open panes: join (`Enter`), watch (`c`) or
show the question (`o`) of a session; `n` selects the next session
that waits and gives its pane the keys. A host opens the panes:
`rex` makes blocks beside the overview in Rex, `tiles` makes tiles
of the fyai session that runs the overview (`/fleet top` in a
session), and `none` runs one pane at a time in the terminal of
the overview and comes back when it ends. `auto` takes `tiles` with
`--tiles`, `rex` inside Rex, and `none` otherwise.

With a host that opens panes, the overview opens one for each
session that waits (a question pane) or runs (a watch), up to
`--max-panes` (`fleet/top/max_panes`, 4), and closes it some
seconds after the session stops needing it. It never moves the keys
by itself. A pane that the user closes stays closed while its
session does what it did; a pane opened by a key, or pinned (`p`),
stays until the user closes it (`x`). `A` turns the automatic panes
on and off. Opening the overview starts no session; only joining
a stored or lost session starts it. The automatic panes close with
the overview.


### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /fleet search

find sessions and tasks by their words

**Usage:** `/fleet search [--limit N] WORDS...`

Find the sessions and the tasks of the fleet that hold each word of
QUERY, in any case: in the project, the branch, the description, the
text of a task, or the words of the last 20 turns of a session. Each
row names the session (PROJECT:BRANCH), where the first word is, and
the text around it.


### Arguments

| Argument | Description |
| --- | --- |
| `WORDS` | the words to find |

### Options

| Option | Description |
| --- | --- |
| `--limit N` | the most rows to give (default 20) |
| `-h`, `--help` | show this help |

## /fleet read

read the last turns of a session of the fleet

**Usage:** `/fleet read [--turns N] NAME`

Give the words of the user and assistant messages of the last turns of
the session NAME (BRANCH, or PROJECT:BRANCH of the fleet), oldest
first, whether a process runs it or not.


### Arguments

| Argument | Description |
| --- | --- |
| `NAME` | the session, as BRANCH or PROJECT:BRANCH |

### Options

| Option | Description |
| --- | --- |
| `--turns N` | the number of turns to give (default 4) |
| `-h`, `--help` | show this help |

## /fleet tasks

list the tasks of the root sessions

**Usage:** `/fleet tasks`

List the tasks that the sessions of the root keep: the id, the root
session that keeps it, the session that runs it (PROJECT:BRANCH), its
state (`open`, `queued`, `done` or `dropped`) and its text. A root session makes
a task when it starts a session with `fleet start`.


### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /fleet task

mark a task of this root session

**Usage:** `/fleet task ID STATE`

Mark the task ID of this root session `done` or `dropped`, or `open`
again. Only the root session that keeps a task changes it.


### Arguments

| Argument | Description |
| --- | --- |
| `ID` | the id of the task |
| `STATE` | the new state of the task (open, done, dropped) |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /fleet scan

list the projects under the root

**Usage:** `/fleet scan`

Scan the root for projects and list each one: its directory relative
to the root (`.` is the root), its stored sessions, and the sessions
that a server lists.


### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /reasoning-effort

the reasoning effort of the model

**Usage:** `/reasoning-effort [VALUE]`

**Aliases:** `effort`

With no value, show the reasoning effort of the model. With a value,
change it; the configuration schema gives the values. `reasoning/effort` is the
key; a session-scoped key changes for this session only, any other
key is stored.


### Arguments

| Argument | Description |
| --- | --- |
| `VALUE` | the new value |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /reasoning-summary

the reasoning summary that the model writes

**Usage:** `/reasoning-summary [VALUE]`

**Aliases:** `summary`

With no value, show the reasoning summary that the model writes. With a value,
change it; the configuration schema gives the values. `reasoning/summary` is the
key; a session-scoped key changes for this session only, any other
key is stored.


### Arguments

| Argument | Description |
| --- | --- |
| `VALUE` | the new value |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /temperature

the sampling temperature

**Usage:** `/temperature [VALUE]`

With no value, show the sampling temperature. With a value,
change it; the configuration schema gives the values. `temperature` is the
key; a session-scoped key changes for this session only, any other
key is stored.


### Arguments

| Argument | Description |
| --- | --- |
| `VALUE` | the new value |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /layout

the layout of the page, or auto

**Usage:** `/layout [VALUE]`

With no value, show the layout of the page. With a value, change it:
a layout of the page document by name, or auto for the first that the
terminal is large enough for. `display/page_layout` is the key; a
session-scoped key changes for this session only, any other key is
stored.


### Arguments

| Argument | Description |
| --- | --- |
| `VALUE` | the new value |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /theme

the Markdown theme, name[:auto|dark|light]

**Usage:** `/theme [VALUE]`

With no value, show the Markdown theme, name[:auto|dark|light]. With a value,
change it; the configuration schema gives the values. `display/theme` is the
key; a session-scoped key changes for this session only, any other
key is stored.


### Arguments

| Argument | Description |
| --- | --- |
| `VALUE` | the new value |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /tool-detail

how much of each tool result to show

**Usage:** `/tool-detail [VALUE]`

With no value, show how much of each tool result to show. With a value,
change it; the configuration schema gives the values. `display/tool_detail` is the
key; a session-scoped key changes for this session only, any other
key is stored.


### Arguments

| Argument | Description |
| --- | --- |
| `VALUE` | the new value |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /work-height

the height of the work pane

**Usage:** `/work-height [VALUE]`

With no value, show the height of the work pane. With a value, change
it: `full`, `half`, `quarter` or a number of rows. `display/work_zoom_rows`
is the key; a session-scoped key changes for this session only, any
other key is stored. Ctrl-Shift-T cycles full, half and quarter on a
terminal with the kitty keyboard protocol.


### Arguments

| Argument | Description |
| --- | --- |
| `VALUE` | the new value |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /tool-display

where the work of a call is shown

**Usage:** `/tool-display [VALUE]`

With no value, show where the live work of a call is shown. With a
value, change it: `inline` draws it in the transcript, `pane` in a tile
of the work pane. `display/tool_display` is the key; a session-scoped
key changes for this session only, any other key is stored.


### Arguments

| Argument | Description |
| --- | --- |
| `VALUE` | the new value |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /transcript-system

show the system messages in transcripts

**Usage:** `/transcript-system [VALUE]`

With no value, show show the system messages in transcripts. With a value,
change it; the configuration schema gives the values. `display/transcript_system` is the
key; a session-scoped key changes for this session only, any other
key is stored.


### Arguments

| Argument | Description |
| --- | --- |
| `VALUE` | the new value |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /markdown

render Markdown

**Usage:** `/markdown [VALUE]`

With no value, show render Markdown. With a value,
change it; the configuration schema gives the values. `display/markdown` is the
key; a session-scoped key changes for this session only, any other
key is stored.


### Arguments

| Argument | Description |
| --- | --- |
| `VALUE` | the new value |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /stream

stream the response as it arrives

**Usage:** `/stream [VALUE]`

With no value, show stream the response as it arrives. With a value,
change it; the configuration schema gives the values. `display/stream` is the
key; a session-scoped key changes for this session only, any other
key is stored.


### Arguments

| Argument | Description |
| --- | --- |
| `VALUE` | the new value |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /thinking

show the reasoning of the model

**Usage:** `/thinking [VALUE]`

With no value, show show the reasoning of the model. With a value,
change it; the configuration schema gives the values. `display/thinking` is the
key; a session-scoped key changes for this session only, any other
key is stored.


### Arguments

| Argument | Description |
| --- | --- |
| `VALUE` | the new value |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /print-stats

show the token use at the end of a run

**Usage:** `/print-stats [VALUE]`

With no value, show show the token use at the end of a run. With a value,
change it; the configuration schema gives the values. `display/stats` is the
key; a session-scoped key changes for this session only, any other
key is stored.


### Arguments

| Argument | Description |
| --- | --- |
| `VALUE` | the new value |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

## /token-extents

record the extents of streamed tokens

**Usage:** `/token-extents [VALUE]`

With no value, show record the extents of streamed tokens. With a value,
change it; the configuration schema gives the values. `token_extents` is the
key; a session-scoped key changes for this session only, any other
key is stored.


### Arguments

| Argument | Description |
| --- | --- |
| `VALUE` | the new value |

### Options

| Option | Description |
| --- | --- |
| `-h`, `--help` | show this help |

# Topics

## refs

A reference names one stored state of a branch. Only symbolic
references exist:

- `<branch>`: the head of the branch. `HEAD` names the current branch.
- `<branch>~N`: N stored turns before the head. One exchange of a user
  and the assistant is normally two turns.
- `<branch>^`, `<branch>^^`: one caret for each turn back.
- `<branch>@{N}`: the Nth earlier entry of the ref log of the branch.
  `<branch>@{1}` is the state before the last change.

A branch name is slash-separated: `feature/x` is below `feature`.
Names that start with `session/` are interactive sessions; a name that
holds `agent:` is the conversation of a sub-agent.

## config-paths

A configuration path is a slash-separated list of keys, such as
`display/theme` or `reasoning/effort`. A value is a YAML flow
document: `on`, `42`, `'a string'`, `[a, b]`, `{k: v}`.

`data/config.schema.yaml` defines the keys and their types;
`fyai config describe [PATH]` shows them.

## api-key

fyai never stores a raw API key. The `api_key` setting names the
environment variable that holds the key:

    api_key: {type: env, value: OPENAI_API_KEY}

Without a setting, fyai reads `<PROVIDER>_API_KEY`. `--api-key` gives
a key for one invocation only.

## output

Each verb that is defined in the command registry accepts
`--output FORMAT`. `markdown`, the default, renders the result.
`json` writes it as one compact JSON document, and `yaml` as a YAML
document. A command that streams writes one document for each item:
JSON Lines, or a YAML stream.

## completion

`fyai completion bash`, `zsh`, or `fish` writes a script that
completes fyai in that shell. Load it from the start-up file:

    source <(fyai completion bash)      # ~/.bashrc
    source <(fyai completion zsh)       # ~/.zshrc
    fyai completion fish | source       # config.fish

The script asks `fyai __complete` for the candidates, so branches,
models, and configuration paths come from the arena.
