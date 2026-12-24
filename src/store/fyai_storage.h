/* SPDX-License-Identifier: MIT */
#ifndef FYAI_STORAGE_H
#define FYAI_STORAGE_H

#include "fyai.h"

struct fyai_event_age;

char *fyai_default_arena_dir(void);
char *fyai_history_path(void);
void fyai_reserve_arena_ranges(void);
int fyai_setup_storage(struct fyai_ctx *ctx);

/*
 * Prompt on the local terminal to confirm creating a missing project before
 * spawning a headless worker (which receives --bootstrap on approval).
 * Returns 0 if the project exists or the user confirmed, else -1 with diag.
 */
int fyai_storage_bootstrap_confirm(struct fyai_ctx *ctx);
int fyai_publish_state(struct fyai_ctx *ctx);

/*
 * Return the active conversation ID in @out, creating and publishing one
 * when absent. A transient or pinned context keeps it in memory only.
 */
int fyai_conversation_id_ensure(struct fyai_ctx *ctx, fy_generic *out);
int fyai_close_storage(struct fyai_ctx *ctx);
/*
 * Re-read the branch table, which a sub-agent may have added to. The entry
 * that the next publish of this session builds on stays as it was.
 */
int fyai_branches_refresh(struct fyai_ctx *ctx);

/* What fyai_branch_follow() took. */
#define FYAI_FOLLOW_HEAD	(1u << 0)	/* new turns */
#define FYAI_FOLLOW_CONFIG	(1u << 1)	/* configuration or catalogue */
#define FYAI_FOLLOW_INBOX	(1u << 2)	/* pending inbox deliveries */

/*
 * Re-read the branch table and follow the branch of this session: when
 * another invocation moved it and this session has no turns that it has not
 * stored, take its head, and merge its store three ways. A session with
 * turns of its own keeps them; its publish meets branch/on_conflict. The
 * caller re-derives the configuration when @changedp has
 * FYAI_FOLLOW_CONFIG. Returns 0, or -1 with a diagnostic.
 */
int fyai_branch_follow(struct fyai_ctx *ctx, unsigned int *changedp);
/* Borrow a validated root without changing the current publication baseline. */
fy_generic fyai_branches_snapshot(struct fyai_ctx *ctx);
/* Re-open the arena in a forked child that must write to it. */
int fyai_arena_reopen(struct fyai_ctx *ctx);

/* Decoded container-root fields. */
struct fyai_root {
	fy_generic branches;	/* mapping: branch name -> branch entry */
	fy_generic head;	/* the raw HEAD string generic */
	fy_generic created;	/* when this root was published */
};

/* Return true if @v is a mapping stored in the arena of @a. */
bool fyai_arena_mapping_contained(struct fy_allocator *a, fy_generic v);

/* Decode a versioned container root. */
int fyai_root_decode(fy_generic root, struct fyai_root *r);

/* Return the root HEAD name. @r must outlive the result. */
const char *fyai_root_head_name(const struct fyai_root *r);

/* The predecessor root in the ref log, or fy_invalid at the chain start. */
fy_generic fyai_root_prev(fy_generic root);

/* Find @want in the root ref log without dereferencing it first. */
fy_generic fyai_root_find(struct fy_allocator *a, fy_generic_value from,
			  fy_generic_value want);

/*
 * Find the oldest ref-log root in which branch @name has head @head. The
 * value is compared raw and the matching root is fully validated.
 */
fy_generic fyai_root_find_head(struct fy_allocator *a, fy_generic_value from,
			       const char *name, fy_generic_value head);

/* Resolve a root handle or symbolic reference without a context. */
int fyai_root_resolve_spec(struct fy_allocator *a, fy_generic_value from,
			   const char *spec, fy_generic_value *outp);

/* Check @depth branch ref-log entries for arena containment. */
bool fyai_branch_entry_contained(struct fy_allocator *a, fy_generic entry,
				 unsigned int depth);

/*
 * Validate a root ref before trusting it: a mapping, contained in @a (pass NULL
 * to skip containment), with a good version and integrity checksum and all
 * referenced parts contained. True if safe to decode/dereference.
 */
bool fyai_root_validate(struct fy_allocator *a, fy_generic root);

/*
 * Publish the branch with @config, @catalog and @head in place of the values
 * of the context; fy_invalid keeps the value of the context, and a null
 * catalogue removes it. A lost race reconciles as fyai_publish_state() does:
 * the store merges three ways, and a conflict follows branch/on_conflict.
 */
int fyai_publish_root(struct fyai_ctx *ctx, fy_generic config,
		      fy_generic catalog, fy_generic head);

/*
 * List persisted inbox state for @branch (active branch if NULL) into *@rowsp:
 *   default:  {branch, lane, seq, id, kind, age, text}
 *   @fences:  {branch, lane, fence}
 *   @cursors: {branch, source, cursor}
 * Returns 0 on success, or -1 with a diagnostic.
 */
int fyai_inbox_list(struct fyai_ctx *ctx, struct fy_generic_builder *gb,
		    const char *branch, bool fences, bool cursors,
		    fy_generic *rowsp);
/*
 * Atomically append a text delivery to @branch's inbox under @lane without
 * moving the branch head, retrying on root CAS races. Writes the assigned
 * sequence number to *@seqp. @received is the epoch-seconds timestamp
 * (0 uses current time). Returns 0 on success, or -1 on error.
 */
int fyai_inbox_add(struct fyai_ctx *ctx, const char *branch, const char *lane,
		   const char *text, long long received,
		   unsigned long long *seqp);

/* Delivery state of a conversation event in durable storage. */
enum fyai_inbox_state {
	FYAI_INBOX_NONE,	/* not present in turns or inbox */
	FYAI_INBOX_QUEUED,	/* queued in inbox; not yet in a turn */
	FYAI_INBOX_DONE,	/* already recorded in a committed turn */
};

/*
 * Look up event (@source, @id) on @branch in @lane. Returns FYAI_INBOX_DONE
 * if recorded in a turn, FYAI_INBOX_QUEUED (setting *@seqp) if present in
 * the inbox, FYAI_INBOX_NONE otherwise, or -1 on error.
 */
int fyai_inbox_lookup(struct fyai_ctx *ctx, const char *branch,
		      const char *lane, const char *source, const char *id,
		      unsigned long long *seqp);
/*
 * Read the current published root's inbox map for @lane and its fence on the
 * active branch into *@lanep and *@fencep. Returns 1 if the lane has queued
 * entries, or 0 otherwise.
 */
int fyai_inbox_peek(struct fyai_ctx *ctx, const char *lane,
		    fy_generic *lanep, long long *fencep);
/*
 * Atomically append conversation event (@source, @id) with model text @text
 * to @branch's inbox under @lane without moving the branch head. Writes the
 * assigned sequence number to *@seqp. @age specifies optional per-kind stale
 * and max_age overrides (-1 defers to config), or NULL. Returns 0 or -1.
 */
int fyai_inbox_deliver(struct fyai_ctx *ctx, const char *branch,
		       const char *lane, const char *source, const char *id,
		       const char *text, const struct fyai_event_age *age,
		       unsigned long long *seqp);

/* Publish a branch-table edit without updating the active branch. */
int fyai_publish_branches(struct fyai_ctx *ctx, fy_generic base,
			  fy_generic branches);

int fyai_init_storage(struct fyai_ctx *ctx);

/*
 * Return @config with fleet/root set to true (@root true) or removed (@root
 * false; unchanged if absent). Returns fy_invalid on allocation failure.
 */
fy_generic fyai_config_fleet_root(struct fy_generic_builder *gb,
				  fy_generic config, bool root);

/*
 * Create a new project arena in @project_dir with branch `main` seeded from
 * @config (or the default sample config if fy_invalid). Safe to call while
 * @ctx has another arena open: picks a non-overlapping mmap base for the new
 * arena without disturbing @ctx's arena. Returns 0 on success, -1 if an arena
 * already exists or creation fails.
 */
int fyai_arena_create(struct fyai_ctx *ctx, const char *project_dir,
		      fy_generic config);

/* Return true if a configuration contains a literal api_key. */
bool fyai_config_has_raw_secret(fy_generic doc);

/*
 * Read a branch configuration without a context. Internalize results into
 * @gb. @branchp receives the selected branch name, interned in @gb.
 */
/*
 * The most recently updated resumable branch, without a context. @cwd and @all
 * select as fyai_branch_select_rows() does, and @prefix, when given, starts
 * its name. Returns an allocated name, or NULL when no branch matches.
 */
char *fyai_peek_branch_pick(const char *arena_dir_opt, const char *root_spec,
			    const char *cwd, bool all, const char *prefix);

/*
 * Read session rows from @arena_dir without a context, internalized into @gb.
 * Produces fyai_branch_select_rows() output (all branches, newest first; or
 * only @only if non-NULL), augmented with optional `owner` ({pid, start} from
 * pending), `fleet` (lineage), and `tasks`. If @turns > 0, adds `texts`:
 * user/assistant message text from the last @turns turns (oldest first) as
 * {role, text}, truncated to FYAI_PEEK_TEXT_MAX bytes.
 * Returns 0 with *@rowsp populated (empty if no root), or -1 on read error.
 */
#define FYAI_PEEK_TEXT_MAX	4000
#define FYAI_PEEK_TURNS_MAX	200
int fyai_peek_sessions(const char *arena_dir, struct fy_generic_builder *gb,
		       const char *only, size_t turns, fy_generic *rowsp);

int fyai_peek_arena_config(const char *arena_dir_opt, const char *branch_opt,
			   const char *root_spec, struct fy_generic_builder *gb,
			   fy_generic *configp, fy_generic *catalogp,
			   const char **branchp, fy_generic_value *rootp);
/*
 * Compact the arena, after cutting the ref log to the count that the gc
 * arguments keep. Returns 0 when compacted, 1 when there is no arena, and
 * -1 with the cause raised.
 */
int fyai_gc_storage(struct fyai_ctx *ctx);

#endif
