/*
 * fyai_scope.h - the tool scope component
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_SCOPE_H
#define FYAI_SCOPE_H

#include <stdbool.h>

#include <libfyaml.h>
#include <libfyaml/libfyaml-generic.h>

#include "fyai_ns.h"
#include "fyai_cover.h"
#include "fyai_orphan.h"

struct fyai_cfg;
struct fyai_diag;
struct fyai_event_source;
struct fyai_home;
struct fyai_loop;

/*
 * What confines and ends the processes that the tools start: the cover that
 * hides the arena and its holder, the pins that keep the scope of an
 * exchange, the processes a tool left and the timer that ends them, the home
 * of the tools, and the state of the sandbox. The component stands on the
 * loop for the kill timer and on the diagnostics. The owner is struct
 * fyai_app.
 */
struct fyai_scope {
	/* Dependencies. */
	struct fyai_loop *loop;
	struct fyai_diag *diag;
	const struct fyai_cfg *cfg;	/* the grace time of the processes it ends */

	struct fyai_cover *cover;	/* how a tool hides the arena, and the holder of it */
	int pins;			/* objects that keep the scope of an exchange */
	bool open;			/* an exchange runs */
	struct fyai_orphans *orphans;	/* processes that a tool left, to end with the scope */
	struct fyai_event_source *cover_reap;	/* cover holder reap timer */
	struct fyai_home *home;		/* the home of the tools, when a profile gives them one */
	struct fyai_ns_exit parent_exit;	/* what removes the private home */
	/*
	 * Set inside a forked tool sub-execution once the environment has been
	 * sanitized and the sandbox applied, so inner steps do not derive and
	 * apply the confinement again.
	 */
	bool sandbox_applied;
	bool sandbox_warned;		/* the failure of the sandbox was reported */
};

/* Returns 0, or -1 when the objects cannot be made. */
int fyai_scope_state_init(struct fyai_scope *scope, struct fyai_loop *loop,
			  struct fyai_diag *diag, const struct fyai_cfg *cfg);
/* Free the cover and the set of orphans. */
void fyai_scope_state_cleanup(struct fyai_scope *scope);
/* The child owns neither the holder nor the pins of its parent. */
void fyai_scope_abandon(struct fyai_scope *scope);

/*
 * The scope of an exchange (doc/exchange-scope.md). fyai_scope_exchange() says
 * that an exchange begins or ends: the processes of its tools end with it
 * unless an object keeps the scope. A terminal session, a monitor and a
 * background sub-agent pin the scope from the time they start until they go.
 */
void fyai_scope_exchange(struct fyai_scope *scope, bool begin);

/*
 * A pin handle owns the one count that its object adds to the scope. A zeroed
 * handle holds nothing. Pinning a held handle and unpinning a free one change
 * nothing, so every pair is balanced by the handle and not by a clamp.
 */
struct fyai_scope_pin {
	bool held;
};

void fyai_scope_pin(struct fyai_scope *scope, struct fyai_scope_pin *pin);
void fyai_scope_unpin(struct fyai_scope *scope, struct fyai_scope_pin *pin);

/*
 * Stop the daemons of the scope that @which names (fyai_orphans_stop()).
 * Returns how many processes it signalled.
 */
size_t fyai_scope_stop(struct fyai_scope *scope, const char *which);

/* The processes of the scope as rows of pid, name and how the scope holds them. */
fy_generic fyai_scope_rows(struct fyai_scope *scope, struct fy_generic_builder *gb);


#endif
