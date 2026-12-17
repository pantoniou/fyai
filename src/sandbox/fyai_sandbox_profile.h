/* SPDX-License-Identifier: MIT */
#ifndef FYAI_SANDBOX_PROFILE_H
#define FYAI_SANDBOX_PROFILE_H

#include "fyai.h"

/* The name that selects no profile: the tools are not confined. */
#define FYAI_SANDBOX_PROFILE_NONE	"none"
/* The profile that a configuration names when it names none. */
#define FYAI_SANDBOX_PROFILE_DEFAULT	"dev"

/*
 * Resolve the sandbox profile @name against the configuration @root and return
 * its policy: {enabled, description, deny, allow, network}, built in the
 * builder of @cfg. A profile is the entry of `sandbox_profiles` of the
 * configuration, else the built-in one of that name from config.yaml.sample. A
 * key that it names replaces the one of the profile that `extends` names, except
 * `allow`, which adds to it; with no `extends` it starts from nothing, and
 * `extends` its own name starts from the built-in profile. The legacy key
 * `sandbox_lockdown` is applied to `lockdown` over the result.
 * The layers that the profile names in `layers` apply in order before its own
 * keys, and those of `sandbox_layer` of @root apply last. A layer is an entry of
 * `sandbox_layers`, of the configuration or else built in; a later one wins
 * for the same path or port. `layers` of the policy names those applied.
 * `view` says whether the session runs in a view of the project; it is false
 * when no profile names it.
 * A path may use {{hostname}}, {{os}}, {{arch}} and {{host_specific}}.
 * Returns fy_invalid and reports the cause when the name is unknown, a chain of
 * `extends` is a cycle, a layer is unknown, or a placeholder is unknown.
 */
fy_generic fyai_sandbox_profile_policy(struct fyai_cfg *cfg, fy_generic root,
				       const char *name);

/* Required tmpfs entries are Linux-only. The caller owns the list and strings. */
/*
 * The stack that fyai_sandbox_profile_policy() composes for @name, in the order
 * in which it applies: a sequence of {kind: layer|profile, name, from, spec}.
 * `from` is the profile that brings the step in, or `session` for a layer of
 * `sandbox_layer`. `spec` is the layer or the profile as written. Call it for a
 * profile that has a policy.
 */
fy_generic fyai_sandbox_profile_stack(struct fyai_cfg *cfg, fy_generic root,
				      const char *name);

/*
 * The `transport` level that the layers of @root ask for, or NULL: the last
 * layer that names one wins. @name is the selected profile, which has a policy,
 * or NULL for no profile, when only the layers of `sandbox_layer` count.
 */
const char *fyai_sandbox_profile_transport(struct fyai_cfg *cfg, fy_generic root,
					   const char *name);

/*
 * True when the layer @name of @root turns on the credential transport and
 * does nothing else. A change of profile keeps such a layer of the session.
 */
bool fyai_sandbox_layer_transport_only(struct fyai_cfg *cfg, fy_generic root,
				       const char *name);

bool fyai_sandbox_has_tmpfs(fy_generic policy);
int fyai_sandbox_tmpfs_paths(fy_generic policy, struct fyai_sandbox_path **pathsp, size_t *np);
void fyai_sandbox_tmpfs_free(struct fyai_sandbox_path *paths, size_t n);

/*
 * Call @fn once for each profile name, `normal` first, the built-in ones and
 * then those of @root. @desc is NULL when the profile has no description.
 */
void fyai_sandbox_profile_names(struct fyai_cfg *cfg, fy_generic root,
				void (*fn)(void *arg, const char *name,
					   const char *desc),
				void *arg);

/* Call @fn once for each layer name, the built-in ones and then those of @root. */
void fyai_sandbox_layer_names(struct fyai_cfg *cfg, fy_generic root,
			      void (*fn)(void *arg, const char *name,
					 const char *desc),
			      void *arg);

/*
 * True when the `network.udp` mapping @udp permits a destination or a local
 * port. A seccomp filter denies UDP whole and cannot enforce such a list.
 */
bool fyai_sandbox_udp_ports_listed(fy_generic udp);

/*
 * True when the `network.udp` mapping @udp restricts UDP and this host cannot
 * enforce it: Landlock ABI 10 is unavailable, and the seccomp filter cannot
 * deny UDP or the mapping permits a port.
 */
bool fyai_sandbox_udp_open(fy_generic udp);

#endif
