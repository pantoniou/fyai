# Plan: MCP skills

The target is the Skills extension `io.modelcontextprotocol/skills`
(SEP-2640) on base revision 2026-07-28. fyai is the host. See `doc/skills.md`
for the skills of the branch, and `doc/mcp-modern-plan.md` for the client.

## 1. Decisions

- Approval is asked once for each skill, at load. It covers the load and the
  code that the skill tells the model to run. It is stored in the branch and
  bound to the `{uri, digest}` set of the entry.
- The skills of a configured server are listed to the model by default.
- When nobody can answer, a skill without an approval does not load.
- The first version has forked skills, dynamic skills, directory reads, and
  `skill import` from a server.

## 2. Discovery

A server has skills when it is modern, declares `resources` and declares the
extension. fyai then sends `skills/list`, all pages, in the startup of the
server. Each invocation asks again: nothing is cached outside the arena.

An entry is kept only when `uri` ends in `/NAME/SKILL.md`, NAME is
`frontmatter.name` and a valid skill name, `description` is a string, and
`resources` is `"dynamic"` or a complete list inside the skill directory,
with at most 512 files and 16 MiB. A refused entry gives a warning with the
cause.

## 3. Names

The model and the user see `SERVER:NAME`. SERVER is the name of the server
in the configuration, never `serverInfo.name`. A stored skill cannot hold
`:`, so a server cannot shadow it. Two entries of one server with the same
NAME are both left out of the short form and named `SERVER:PATH/NAME`.

## 4. Settings

`mcp/servers/NAME/skills` is `true` (default), `false`, or:

```yaml
skills:
  approval: ask          # ask | allow | deny
  dynamic: true          # false: do not offer skills without digests
  overrides:
    refunds:
      approval: allow
      enabled: true
      context: fork
      agent: reviewer
      model: NAME
      allowed-tools: [read_file]
```

The front matter of the server gives the defaults and the user wins:
`disable-model-invocation`, `user-invocable`, `argument-hint`, `context`,
`agent`, `isolated`, `background` and `timeout` are taken from the server.
`allowed-tools` and `model` of a server have no effect: they apply only from
`overrides`. The model cannot change this key.

## 5. Load

The `skill` tool takes `SERVER:NAME`. A load is asynchronous, as an MCP call:

1. Approval: the override, an approval of the branch with the same resource
   set, or a question to the person. The question names the server, the
   skill, its description and its files.
2. `resources/read` of the SKILL.md.
3. Verify the size and the SHA-256 digest, parse the front matter, and compare
   it with the entry. A mismatch refreshes the entry with `skills/get` once;
   a changed resource set needs a new approval.
4. The result is the body, framed with its origin:
   `<mcp-skill server="S" name="N" uri="U">`.

A `dynamic` skill has no digests. Its approval is not stored, and each load
asks.

## 6. Files

A file is read only when the model asks: `{skill, file}`. fyai reads it from
the server of the skill, verifies it against the entry, returns the text and
writes it into the private directory of the skill, so that a script can run.
A file that the entry does not list is refused. fyai never serves a file from
that directory: each read asks the server again.

A `file` that ends in `/` lists a directory. The answer comes from the entry;
for a `dynamic` skill from `resources/directory/read`, when the server
declares `directoryRead`.

## 7. Reads of another server

While a skill of server A is in the context (its frame is in the conversation
after the last compaction), an `mcp_resource` read of server B asks the
person, and is refused when nobody can answer. This is derived from the
conversation: there is no flag to keep.

## 8. Forked skills

The parent gets the approval, then runs the skill as an `agent` call, as for
a stored forked skill. The sub-agent loads the skill. For a `dynamic` skill
the call carries the approval to the sub-agent.

## 9. User invocation

`/SERVER:NAME ARGS` and `skill exec SERVER:NAME` send a user turn that tells
the model to load the skill with the `skill` tool. Completion and `help` offer
the names when the servers are connected.

## 10. Import

`skill import mcp:SERVER:NAME` reads all files, verifies them, and stores an
ordinary skill of the branch named NAME. It drops `allowed-tools` and `model`
with a note. `--force` replaces a stored skill.

## 11. As built

- An approval given during a response lets a skill fork from the next request
  to the model, not in the same response. The first call of an unapproved
  forked skill asks, and tells the model to call again.
- A `dynamic` approval is memory of the invocation. An executed sub-agent does
  not get it.
- The front matter of the SKILL.md must pass `data/skill.schema.yaml`, as an
  import requires.
- Completion and `help` offer server skills only when the servers are already
  connected.

## 12. Out of scope

- A cache of skill content across invocations.
- Skills from a URI that only server instructions name (`skills/get` alone).
- Nested skills beyond their listing: a nested SKILL.md is a file of its
  parent, and it loads as a skill only through its own entry.
- Audit of code that a loaded skill makes the model run.
