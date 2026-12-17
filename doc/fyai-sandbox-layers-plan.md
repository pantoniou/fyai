# Sandbox layers: composing profiles

Status: plan. Pre-alpha: no compatibility with the old merge rules.

## Problem

A profile is built by one `extends` chain. In it `allow` and `expose` add,
and every other key (`deny`, `mounts`, the port lists of `network`, `view`,
`home`) replaces that of the parent. Two capabilities cannot be combined:
each must be a profile, and a profile extends one other. "dev with Rex",
"dev with tmux", "lockdown with the registries" each need a copy.

## Layers

A **layer** is a narrow, named piece of sandbox policy. A profile is its
parent, then its layers in order, then its own keys, which replace theirs. The session adds the layers of `sandbox_layer` last.

```yaml
sandbox_layers:
  scratch:     # private /tmp, /var/tmp, /dev/shm
    mounts: [{kind: tmpfs, target: /tmp}, ...]
  runtime:     # hide the host runtime sockets
    mounts: [{kind: tmpfs, target: /run}, {kind: tmpfs, target: /var/run, if_exists: true}]
  secrets:
    deny: [~/.ssh, ~/.aws, ...]
  toolchains:
    allow: [{path: ~/.cargo/bin, mode: ro}, ...]
  registries:
    network: {tcp: {ports: [80, 443, 9418]}, udp: {ports: [53]}}
  offline:
    network: {tcp: {only: [], bind_only: []}, udp: {only: [], bind_only: []}}
  docker:      # phase 2: reveal
    reveal: [/var/run/docker.sock]
  rex:         # phase 2: reveal, env, placeholders
    reveal: ["{{runtime_dir}}/rex"]
    env: [XDG_RUNTIME_DIR, REX_SESSION, REX_BLOCK]
  tmux:
    reveal: ["/tmp/tmux-{{uid}}"]
    env: [TMUX, TMUX_PANE]

sandbox_profiles:
  dev:
    list_root: true
    layers: [runtime, scratch, secrets, toolchains, offline, registries]
  lockdown:
    view: true
    layers: [runtime, scratch]
    deny: [~/.ssh]
  docker: {extends: dev, layers: [docker]}

sandbox_layer: [rex]   # on top of whatever profile is selected
```

## How a layer applies

Layers apply in order; a later one wins for the same path or port. A layer
may widen or narrow.

| Key | A layer... |
| --- | --- |
| `allow P` | grants P. A deny of exactly P is lifted. A deny of a directory above P stays, and P is revealed through it (phase 2; until then an error). A deny below P stays: a broad allow never lifts a deny. |
| `deny P` | denies P, and drops the allows of P and of paths below it. |
| `network.PROTO.ports` / `bind_ports` | add ports. A protocol or list that is unrestricted stays unrestricted. |
| `network.PROTO.drop` / `bind_drop` | remove ports. Unrestricted stays unrestricted. |
| `network.PROTO.only` / `bind_only` | set the list exactly, restricting an unrestricted protocol. |
| `mounts` | add mounts; a tmpfs target that is already covered is not added twice. |
| `expose`, `env`, `reveal` | add. |
| `view`, `list_root` | set; the last one wins. |
| `description` | describes the layer only. |

`home` and `extends` belong to profiles; a layer that names them is an error.
A layer that names another layer is an error too: layers do not nest, so a
profile's list is the whole story.

A profile's own keys keep their rules: a key that it names replaces that of
the profile it extends (its layers included), except `allow` and `expose`,
which add. Arenas store profiles, so their meaning must not change. A
profile is thus: the profile it extends, composed; its layers in order; then
its own keys over them, so `sandbox_profiles/dev/mounts=[]` still drops the
covers. `dev` lists `offline` before `registries`: the first closes the
network, the second opens what dev needs.

## Selection

- `sandbox_profile` selects the profile, as now.
- `sandbox_layer` (sequence of names) adds layers after the profile.
- `/session sandbox layer` lists the layers. `/session sandbox layer add rex`,
  `remove rex` and `clear` change them, store `sandbox_layer`, and restart the
  session as `/session sandbox profile` does.
- A change of profile clears `sandbox_layer`, except layers that only set `transport`.
- `fyai sandbox layers` lists them; `fyai sandbox show [PROFILE] [--layer L]...`
  shows the composed policy.

## Phases

1. Composition: `sandbox_layers`, `layers:`, `sandbox_layer`, the ordered
   merge, the built-ins decomposed, the schema, `/session sandbox layer`, `fyai
   sandbox layers`, docs and tests.
2. Host access: `{{uid}}` and `{{runtime_dir}}` placeholders; `env` (kept
   variables, in `fyai_env_sanitize`); `reveal` (bind made by the holder after
   the covers: an `O_PATH` fd taken before the tmpfs, bound back after; with
   bwrap, `--bind` after `--tmpfs`); the `docker`, `rex` and `tmux` layers.
   The holder identity (`holder_tmpfs_match`) includes the reveals.

## Warnings

`docker`, `rex` and `tmux` let a tool run commands outside the sandbox: the
daemon or the multiplexer runs them. Their descriptions say so, as `docker`'s
does today.
