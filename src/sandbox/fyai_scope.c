/*
 * fyai_scope.c - the scope of an exchange and the processes that it keeps
 *
 * SPDX-License-Identifier: MIT
 */
#define FYAI_MODULE FYAIEM_UNKNOWN

#include "config.h"

#include <stdbool.h>

#include "fyai.h"
#include "fyai_cover.h"
#include "fyai_event.h"
#include "fyai_loop.h"
#include "fyai_orphan.h"
#include "fyai_scope.h"

/* Poll interval (ms) for reaping released cover holder processes. */
#define SCOPE_REAP_MS 500

static void scope_reap_arm(struct fyai_scope *scope);

static enum fyai_event_action scope_reap_cb(const struct fyai_event *ev)
{
	struct fyai_scope *scope = ev->userdata;

	scope->cover_reap = NULL;
	if (fyai_cover_reap(scope->cover))
		scope_reap_arm(scope);
	return FYAIEA_STOP;
}

/*
 * Arm a one-shot timer to reap released cover holders after their grace
 * period so idle processes do not retain zombies until the next exchange.
 */
static void scope_reap_arm(struct fyai_scope *scope)
{
	struct fyai_event_loop *el = fyai_loop_get(scope->loop);

	if (el && !scope->cover_reap)
		(void)fyai_event_add_timer(el, SCOPE_REAP_MS, 0, scope_reap_cb,
					   scope, &scope->cover_reap);
}

/* End the scope when no exchange runs and no object keeps it. */
static void fyai_scope_settle(struct fyai_scope *scope)
{
	if (scope->open || scope->pins > 0 ||
	    scope->cfg->sandbox_scope_kind == FYAI_SCOPE_SESSION)
		return;
	/* A process that did not start the holder does not end it. */
	if (fyai_cover_owner(scope->cover)) {
		fyai_diag_tracef(scope->diag,
				"scope", "end, holder %ld", (long)fyai_cover_holder(scope->cover));
		fyai_cover_release(scope->cover);
		if (fyai_cover_reap(scope->cover))
			scope_reap_arm(scope);
	}
	if (fyai_orphans_count(scope->orphans))
		fyai_diag_tracef(scope->diag,
				 "scope", "stop %zu tracked daemons",
				 fyai_orphans_count(scope->orphans));
	fyai_orphans_sweep(scope->orphans, (long)scope->cfg->sandbox_grace_ms);
}

void fyai_scope_exchange(struct fyai_scope *scope, bool begin)
{
	scope->open = begin;
	if (!begin)
		fyai_scope_settle(scope);
}

void fyai_scope_pin(struct fyai_scope *scope, struct fyai_scope_pin *pin)
{
	if (pin->held)
		return;
	pin->held = true;
	scope->pins++;
}

void fyai_scope_unpin(struct fyai_scope *scope, struct fyai_scope_pin *pin)
{
	if (!pin->held)
		return;
	pin->held = false;
	/* A forked child resets the count and drops the objects of its parent. */
	if (scope->pins > 0)
		scope->pins--;
	fyai_scope_settle(scope);
}

/* The processes of the scope: the ones its holder holds, and the ones that it tracks. */
fy_generic fyai_scope_rows(struct fyai_scope *scope, struct fy_generic_builder *gb)
{
	pid_t pids[64];
	char name[32], label[64];
	size_t n, i;
	fy_generic rows;

	rows = fyai_orphans_rows(scope->orphans, gb);
	n = fyai_cover_members(scope->cover, pids, ARRAY_SIZE(pids));
	for (i = 0; i < n; i++) {
		fyai_orphan_name(pids[i], name, sizeof(name));
		fyai_orphan_label(pids[i], label, sizeof(label));
		rows = fy_append(gb, rows, fy_mapping(gb, "pid", (long long)pids[i],
						      "name", fy_value(gb, name),
						      "label", fy_value(gb, label),
						      "held", "scope"));
	}
	return rows;
}

size_t fyai_scope_stop(struct fyai_scope *scope, const char *which)
{
	pid_t members[FYAI_ORPHANS_MEMBERS_MAX];
	size_t n;

	n = fyai_cover_members(scope->cover, members, ARRAY_SIZE(members));
	return fyai_orphans_stop(scope->orphans, which, members, n,
				 (long)scope->cfg->sandbox_grace_ms);
}
