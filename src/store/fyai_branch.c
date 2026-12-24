/* SPDX-License-Identifier: MIT */
#include <string.h>
#include <ctype.h>
#include <time.h>

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <openssl/rand.h>

#include "fyai_sink.h"
#include "fyai.h"
#include "fyai_branch.h"
#include "fyai_session.h"
#include "fyai_render.h"
#include "fyai_storage.h"
#include "fyai_todo.h"
#include "fyai_turn.h"

#define FYAI_MODULE FYAIEM_UNKNOWN

void fyai_ctx_branch_prev_set(struct fyai_ctx *ctx, fy_generic entry)
{
	ctx->bstate->prev = entry;
	fyai_todo_model_update(ctx);
	fyai_session_head_set(ctx, entry);
}

const char *fyai_ctx_branch(const struct fyai_ctx *ctx)
{
	if (ctx->bstate->name && *ctx->bstate->name)
		return ctx->bstate->name;
	if (ctx->cfg && ctx->cfg->branch && *ctx->cfg->branch)
		return ctx->cfg->branch;
	return FYAI_BRANCH_DEFAULT;
}

const char *fyai_ctx_head_branch(const struct fyai_ctx *ctx)
{
	if (ctx->bstate->head_branch && *ctx->bstate->head_branch)
		return ctx->bstate->head_branch;
	return fyai_ctx_branch(ctx);
}

int fyai_ctx_checkout(struct fyai_ctx *ctx, const char *name)
{
	if (fyai_ctx_set_branch(ctx, name))
		return -1;
	ctx->bstate->head_branch = fyai_ctx_keep_str(ctx, name);
	return ctx->bstate->head_branch ? 0 : -1;
}

int fyai_cfg_set_branch(struct fyai_cfg *cfg, const char *name)
{
	const char *kept;

	/* Selection, thus a sub-agent branch can be named. */
	if (!fyai_branch_name_ref_valid(name)) {
		fyai_cfg_error(cfg, "invalid branch name '%s'", name ? name : "");
		return -1;
	}
	kept = fy_gb_intern_string(cfg->gb, name);
	if (!kept) {
		fyai_cfg_error(cfg, "cannot keep branch '%s'", name);
		return -1;
	}
	cfg->branch = kept;
	cfg->branch_explicit = true;
	return 0;
}

int fyai_cfg_branch_from_env(struct fyai_cfg *cfg)
{
	const char *env;

	if (cfg->branch_explicit)
		return 0;
	env = getenv("FYAI_BRANCH");
	if (!env || !*env)
		return 0;
	return fyai_cfg_set_branch(cfg, env);
}

int fyai_cfg_set_root(struct fyai_cfg *cfg, const char *spec)
{
	char *dup;

	/* Resolve the handle or symbolic reference after the arena opens. */
	if (!spec || !*spec) {
		fyai_cfg_error(cfg, "--root needs a handle from "
			       "`fyai root print`, or a reference like main@{3}");
		return -1;
	}
	dup = strdup(spec);
	if (!dup) {
		fyai_cfg_error(cfg, "out of memory setting --root");
		return -1;
	}
	free(cfg->root_spec);
	cfg->root_spec = dup;
	cfg->root_pinned = true;
	return 0;
}

int fyai_ctx_set_branch(struct fyai_ctx *ctx, const char *name)
{
	const char *kept;

	/* Selection, and the path a sub-agent takes to its own branch. */
	if (!fyai_branch_name_ref_valid(name)) {
		fyai_error(ctx, "invalid branch name '%s'", name ? name : "");
		return -1;
	}
	kept = fyai_ctx_keep_str(ctx, name);
	if (!kept)
		return -1;
	ctx->bstate->name = kept;
	return 0;
}

void fyai_branch_op_set(struct fyai_ctx *ctx, const char *op, const char *from)
{
	ctx->bstate->op = op;
	ctx->bstate->op_from = from;
}

uint64_t fyai_branch_timestamp(void)
{
	struct timespec ts;
	uint64_t usec;

	if (clock_gettime(CLOCK_REALTIME, &ts) || ts.tv_sec < 0)
		return 0;
	usec = (uint64_t)ts.tv_sec * 1000000U + ts.tv_nsec / 1000U;
	return usec <= FYGT_INT_INPLACE_MAX ? usec : 0;
}

/*
 * The directory the invocation runs in, as the starting directory of a branch
 * published for the first time. getcwd() returns an absolute path; no second
 * resolver is applied, so the value does not depend on further filesystem
 * state. Returns fy_invalid when the directory cannot be read, which stores
 * null and reads back as an unknown directory.
 */
fy_generic fyai_branch_cwd_generic(struct fy_generic_builder *gb)
{
	char cwd[PATH_MAX];

	if (!gb || !getcwd(cwd, sizeof(cwd)))
		return fy_invalid;
	return fy_value(gb, cwd);
}

/* Characters git's check-ref-format rejects that also have meaning to us:
 * '~' and '@' introduce the reference suffixes, the rest are reserved so a
 * name can never need quoting on a command line. */
static const char fyai_branch_bad_chars[] = "~^@:?*[\\";

/* Permit fyai-generated agent components only during branch selection. */
static bool branch_name_valid(const char *name, bool allow_agent)
{
	const char *p, *comp;
	size_t len;

	if (!name || !*name)
		return false;
	if (!strcmp(name, "HEAD"))
		return false;

	len = strlen(name);
	/* Keep branch names within the reference parser's fixed limit. */
	if (len > FYAI_BRANCH_NAME_MAX)
		return false;
	if (name[0] == '/' || name[len - 1] == '/')
		return false;

	comp = name;
	for (p = name; ; p++) {
		/* The one ':' of an "agent:" prefix is part of the marker. */
		if (allow_agent && *p == ':' &&
		    (size_t)(p - comp) == strlen(FYAI_BRANCH_AGENT_PREFIX) - 1 &&
		    !strncmp(comp, FYAI_BRANCH_AGENT_PREFIX,
			     strlen(FYAI_BRANCH_AGENT_PREFIX)))
			continue;
		if (*p && (isspace((unsigned char)*p) ||
			   iscntrl((unsigned char)*p) ||
			   strchr(fyai_branch_bad_chars, *p)))
			return false;
		if (*p && *p != '/')
			continue;
		/* Reject empty, "." and ".." path components. */
		if (p == comp)
			return false;
		if ((size_t)(p - comp) == 1 && comp[0] == '.')
			return false;
		if ((size_t)(p - comp) == 2 && comp[0] == '.' && comp[1] == '.')
			return false;
		if (!*p)
			break;
		comp = p + 1;
	}
	return true;
}

bool fyai_branch_name_valid(const char *name)
{
	return branch_name_valid(name, false);
}

bool fyai_branch_name_ref_valid(const char *name)
{
	return branch_name_valid(name, true);
}

bool fyai_branch_name_has_agent(const char *name)
{
	const char *comp;
	size_t len = strlen(FYAI_BRANCH_AGENT_PREFIX);

	for (comp = name; comp && *comp; comp = strchr(comp, '/') ? strchr(comp, '/') + 1 : NULL)
		if (!strncmp(comp, FYAI_BRANCH_AGENT_PREFIX, len))
			return true;
	return false;
}

bool fyai_branch_is_below(const char *name, const char *parent)
{
	size_t plen;

	if (!parent || !*parent)
		return true;
	if (!name)
		return false;
	plen = strlen(parent);
	if (strncmp(name, parent, plen))
		return false;
	return !name[plen] || name[plen] == '/';
}

unsigned int fyai_branch_depth(const char *name)
{
	unsigned int depth = 0;
	const char *p;

	if (!name)
		return 0;
	for (p = name; *p; p++) {
		if (*p == '/')
			depth++;
	}
	return depth;
}

void fyai_branch_sanitize(const char *raw, const char *fallback, char *buf,
			  size_t size)
{
	size_t n;
	char c;

	n = 0;
	if (raw) {
		for (; *raw && n + 1 < size && n < FYAI_BRANCH_COMPONENT_MAX;
		     raw++) {
			c = *raw;
			if (c >= 'A' && c <= 'Z')
				c += 'a' - 'A';
			if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')))
				c = '-';
			if (c == '-' && (!n || buf[n - 1] == '-'))
				continue;
			buf[n++] = c;
		}
	}
	while (n && buf[n - 1] == '-')	/* and never end with one */
		n--;
	buf[n] = '\0';

	if (!n)
		snprintf(buf, size, "%s", fallback && *fallback ?
			 fallback : "agent");
}

int fyai_branch_alloc_child(struct fyai_ctx *ctx, const char *parent,
			    const char *raw, unsigned int max_depth,
			    char *buf, size_t size, bool *existsp)
{
	char slug[FYAI_BRANCH_COMPONENT_MAX + 1];
	struct fyai_branch b;
	bool taken;
	int len;

	if (existsp)
		*existsp = false;
	fyai_error_check(ctx, parent && *parent, err_out,
			 "no parent branch for a sub-agent");
	fyai_error_check(ctx, fyai_branch_depth(parent) + 1 <= max_depth,
			 err_out,
			 "sub-agent nesting deeper than %u below '%s'",
			 max_depth, parent);

	fyai_branch_sanitize(raw, "agent", slug, sizeof(slug));

	/* An agent name is a stable handle and must be unique. */
	len = snprintf(buf, size, "%s/%s%s", parent,
		       FYAI_BRANCH_AGENT_PREFIX, slug);
	fyai_error_check(ctx, len >= 0 && len < (int)size, err_out,
			 "sub-agent branch name too long below '%s'", parent);

	taken = fyai_branch_lookup(ctx->bstate->branches, buf, &b);
	if (existsp) {
		*existsp = taken;
		return 0;
	}
	fyai_error_check(ctx, !taken, err_out,
			 "a sub-agent named '%s' already exists below '%s'",
			 slug, parent);
	return 0;

err_out:
	return -1;
}

/* Return a branch member and normalize null to fy_invalid. */
static fy_generic fyai_branch_member(fy_generic entry, const char *key)
{
	fy_generic v;

	v = fy_get(entry, key);
	if (fy_is_valid(v) && fy_is_null(v))
		v = fy_invalid;
	return v;
}

bool fyai_branch_decode(fy_generic entry, struct fyai_branch *b)
{
	fy_generic store;

	memset(b, 0, sizeof(*b));
	b->entry = fy_invalid;
	b->head = fy_invalid;
	b->updated = fy_invalid;
	b->op = fy_invalid;
	b->from = fy_invalid;
	b->prev = fy_invalid;
	b->project = fy_invalid;
	b->store = fy_invalid;
	b->config = fy_invalid;
	b->catalog = fy_invalid;
	b->catalog_base = fy_invalid;
	b->todos = fy_invalid;
	b->pending = fy_invalid;
	b->skills = fy_invalid;
	b->created = fy_invalid;
	b->conversation_id = fy_invalid;
	b->cwd = fy_invalid;
	b->description = fy_invalid;
	b->agent = fy_invalid;
	b->import = fy_invalid;
	b->fleet = fy_invalid;
	b->tasks = fy_invalid;
	b->inbox = fy_invalid;
	b->fence = fy_invalid;
	b->cursor = fy_invalid;

	if (!fy_is_mapping(entry))
		return false;
	store = fyai_branch_member(entry, "store");
	if (fy_is_valid(store) && !fy_is_mapping(store))
		return false;

	b->entry = entry;
	b->head = fyai_branch_member(entry, "head");
	b->updated = fyai_branch_member(entry, "updated");
	b->op = fyai_branch_member(entry, "op");
	b->from = fyai_branch_member(entry, "from");
	b->prev = fyai_branch_member(entry, "prev");
	b->project = fyai_branch_member(entry, "project");
	return fyai_branch_decode_store(store, b);
}

bool fyai_branch_decode_store(fy_generic store, struct fyai_branch *b)
{
	if (fy_is_invalid(store))
		return true;
	if (!fy_is_mapping(store))
		return false;
	b->store = store;
	b->config = fyai_branch_member(store, "config");
	b->catalog = fyai_branch_member(store, "catalog");
	b->catalog_base = fyai_branch_member(store, "catalog_base");
	b->todos = fyai_branch_member(store, "todos");
	b->pending = fyai_branch_member(store, "pending");
	b->skills = fyai_branch_member(store, "skills");
	b->created = fyai_branch_member(store, "created");
	b->conversation_id = fyai_branch_member(store, "conversation_id");
	b->cwd = fyai_branch_member(store, "cwd");
	b->description = fyai_branch_member(store, "description");
	b->agent = fyai_branch_member(store, "agent");
	b->import = fyai_branch_member(store, "import");
	b->fleet = fyai_branch_member(store, "fleet");
	b->tasks = fyai_branch_member(store, "tasks");
	b->inbox = fyai_branch_member(store, "inbox");
	b->fence = fyai_branch_member(store, "fence");
	b->cursor = fyai_branch_member(store, "cursor");
	return true;
}

bool fyai_branch_lookup(fy_generic branches, const char *name,
			struct fyai_branch *b)
{
	fy_generic entry;

	entry = fy_invalid;
	if (name && fy_is_mapping(branches))
		entry = fy_get(branches, name);
	return fyai_branch_decode(entry, b);
}

uint64_t fyai_branch_updated(const struct fyai_branch *b)
{
	return (uint64_t)fy_number(b->updated, 0);
}

uint64_t fyai_branch_created(const struct fyai_branch *b)
{
	return (uint64_t)fy_number(b->created, 0);
}

fy_generic fyai_branch_new_conversation_id(struct fy_generic_builder *gb)
{
	static const char hex[] = "0123456789abcdef";
	unsigned char random[16];
	char id[sizeof(random) * 2 + 1];
	size_t i;

	if (RAND_bytes(random, sizeof(random)) != 1)
		return fy_invalid;
	for (i = 0; i < sizeof(random); i++) {
		id[2 * i] = hex[random[i] >> 4];
		id[2 * i + 1] = hex[random[i] & 15];
	}
	id[sizeof(id) - 1] = '\0';
	return fy_value(gb, id);
}

const char *fyai_branch_cwd(const struct fyai_branch *b)
{
	/* Reference the stored generic: a by-value cast of a short string has
	 * no storage outside this frame to point at. */
	return fy_castp(&b->cwd, (const char *)NULL);
}

static fy_generic store_member_set(struct fy_generic_builder *gb,
				   fy_generic store, const char *key,
				   fy_generic v)
{
	if (fy_is_invalid(store))
		return store;
	if (fy_is_valid(v) && !fy_is_null(v)) {
		if (fy_get(store, key).v == v.v)
			return store;
		return fy_assoc(gb, store, key, v);
	}
	if (fy_is_invalid(fy_get(store, key)))
		return store;
	return fy_disassoc(gb, store, key);
}

fy_generic fyai_branch_store_build(struct fy_generic_builder *gb,
				   const struct fyai_branch *b)
{
	fy_generic store;

	store = fy_is_mapping(b->store) ? b->store : fy_map_empty;
	store = store_member_set(gb, store, "config", b->config);
	store = store_member_set(gb, store, "catalog", b->catalog);
	store = store_member_set(gb, store, "catalog_base", b->catalog_base);
	store = store_member_set(gb, store, "todos", b->todos);
	store = store_member_set(gb, store, "pending", b->pending);
	store = store_member_set(gb, store, "skills", b->skills);
	store = store_member_set(gb, store, "created", b->created);
	store = store_member_set(gb, store, "conversation_id", b->conversation_id);
	store = store_member_set(gb, store, "cwd", b->cwd);
	store = store_member_set(gb, store, "description", b->description);
	store = store_member_set(gb, store, "agent", b->agent);
	store = store_member_set(gb, store, "import", b->import);
	store = store_member_set(gb, store, "fleet", b->fleet);
	store = store_member_set(gb, store, "tasks", b->tasks);
	store = store_member_set(gb, store, "inbox", b->inbox);
	store = store_member_set(gb, store, "fence", b->fence);
	store = store_member_set(gb, store, "cursor", b->cursor);
	return store;
}

static bool store_value_same(fy_generic a, fy_generic b)
{
	if (a.v == b.v)
		return true;
	if (fy_is_invalid(a) || fy_is_invalid(b))
		return false;
	return fy_equal(a, b);
}


/* Most nested values that a store merge descends, and its longest path. */
#define STORE_MERGE_DEPTH_MAX	32
#define FYAI_STORE_PATH_MAX	256

static fy_generic store_merge3(struct fy_generic_builder *gb, fy_generic base,
			       fy_generic ours, fy_generic theirs,
			       const char *path, unsigned int depth,
			       fy_generic *conflictsp, bool *failp);

/* The name of an item of a named sequence: its "name" or "canonical_id". */
static fy_generic store_item_name(fy_generic item)
{
	fy_generic v;

	if (!fy_is_mapping(item))
		return fy_invalid;
	v = fy_get(item, "name", fy_invalid);
	if (!fy_is_string(v))
		v = fy_get(item, "canonical_id", fy_invalid);
	return fy_is_string(v) ? v : fy_invalid;
}

/*
 * A provider can offer one model under more than one id, so an offering is
 * keyed by both ids. A count tells true repeats apart.
 */
static fy_generic store_offering_key(struct fy_generic_builder *gb,
				     fy_generic idx, fy_generic item,
				     fy_generic canonical)
{
	char key[FYAI_STORE_PATH_MAX];
	fy_generic id, v;
	unsigned int n;

	id = fy_get(item, "provider_model_id", fy_invalid);
	n = 0;
	do {
		snprintf(key, sizeof(key), "%s %s %u",
			 fy_castp(&canonical, ""),
			 fy_is_string(id) ? fy_castp(&id, "") : "", n++);
		v = fy_value(gb, key);
	} while (fy_is_valid(v) && fy_is_valid(fy_get(idx, v, fy_invalid)));
	return v;
}

/*
 * Index a sequence whose items are mappings with distinct names. fy_invalid
 * when it is not one, which makes the sequence one value.
 */
static fy_generic store_seq_index(struct fy_generic_builder *gb, fy_generic seq)
{
	fy_generic idx, item, name;

	if (fy_is_invalid(seq))
		return fy_map_empty;
	if (!fy_is_sequence(seq))
		return fy_invalid;
	idx = fy_map_empty;
	fy_foreach(item, seq) {
		name = store_item_name(item);
		if (fy_is_invalid(name))
			return fy_invalid;
		if (fy_is_string(fy_get(item, "name", fy_invalid))) {
			if (fy_is_valid(fy_get(idx, name, fy_invalid)))
				return fy_invalid;
		} else {
			name = store_offering_key(gb, idx, item, name);
			if (fy_is_invalid(name))
				return name;
		}
		idx = fy_assoc(gb, idx, name, item);
		if (fy_is_invalid(idx))
			return idx;
	}
	return idx;
}

/*
 * Merge a named sequence item by item: the order of @ours, then the items
 * that only they added, in their order. fy_invalid when a side is not a
 * named sequence.
 */
static fy_generic store_merge_named(struct fy_generic_builder *gb,
				    fy_generic base, fy_generic ours,
				    fy_generic theirs, const char *path,
				    unsigned int depth, fy_generic *conflictsp,
				    bool *failp)
{
	char sub[FYAI_STORE_PATH_MAX];
	fy_generic bi, oi, ti, out, v, name, key;
	int pass;

	bi = store_seq_index(gb, base);
	oi = store_seq_index(gb, ours);
	ti = store_seq_index(gb, theirs);
	if (fy_is_invalid(bi) || fy_is_invalid(oi) || fy_is_invalid(ti))
		return fy_invalid;

	out = fy_seq_empty;
	for (pass = 0; pass < 2; pass++) {
		fy_foreach(key, pass ? ti : oi) {
			/* The second pass adds what only they have. */
			if (pass && fy_is_valid(fy_get(oi, key, fy_invalid)))
				continue;
			name = store_item_name(fy_get(pass ? ti : oi, key,
						      fy_invalid));
			snprintf(sub, sizeof(sub), "%s/%s", path,
				 fy_castp(&name, ""));
			v = store_merge3(gb, fy_get(bi, key, fy_invalid),
					 fy_get(oi, key, fy_invalid),
					 fy_get(ti, key, fy_invalid),
					 sub, depth + 1, conflictsp, failp);
			if (*failp)
				return fy_invalid;
			if (fy_is_invalid(v))
				continue;
			out = fy_append(gb, out, v);
			if (fy_is_invalid(out)) {
				*failp = true;
				return out;
			}
		}
	}
	return out;
}

/*
 * Merge one value three ways. fy_invalid is an absent value. A mapping that
 * both sides changed is merged key by key; any other value that both sides
 * changed differently is a conflict: its path goes to @conflictsp and the
 * value of @ours is kept.
 */
static fy_generic store_merge3(struct fy_generic_builder *gb, fy_generic base,
			       fy_generic ours, fy_generic theirs,
			       const char *path, unsigned int depth,
			       fy_generic *conflictsp, bool *failp)
{
	char sub[FYAI_STORE_PATH_MAX];
	fy_generic key, v, merged, keys;
	const char *name;

	if (store_value_same(ours, theirs) || store_value_same(base, theirs))
		return ours;
	if (store_value_same(base, ours))
		return theirs;
	/*
	 * The todo list is one value: a rewrite on either side wins over the
	 * base without a key-by-key merge. Two rewrites conflict, and the
	 * value of this run is kept.
	 */
	/* Pending work is process-local; keep our value without conflict. */
	if (!strcmp(path, "pending"))
		return ours;
	if (!strcmp(path, "todos")) {
		*conflictsp = fy_append(gb, *conflictsp, fy_value(gb, path));
		if (fy_is_invalid(*conflictsp))
			*failp = true;
		return ours;
	}
	/* A sequence of named items, such as the models, merges by name. */
	if (fy_is_sequence(ours) && fy_is_sequence(theirs) &&
	    depth < STORE_MERGE_DEPTH_MAX) {
		merged = store_merge_named(gb, base, ours, theirs, path, depth,
					   conflictsp, failp);
		if (*failp)
			return ours;
		if (fy_is_valid(merged))
			return merged;
	}
	if (!fy_is_mapping(ours) || !fy_is_mapping(theirs) ||
	    (fy_is_valid(base) && !fy_is_mapping(base)) ||
	    depth >= STORE_MERGE_DEPTH_MAX) {
		*conflictsp = fy_append(gb, *conflictsp,
					fy_value(gb, *path ? path : "/"));
		if (fy_is_invalid(*conflictsp))
			*failp = true;
		return ours;
	}
	if (fy_is_invalid(base))
		base = fy_map_empty;

	/* Every key of either side and of the base, one time each. */
	keys = fy_map_empty;
	fy_foreach(key, ours)
		keys = fy_assoc(gb, keys, key, true);
	fy_foreach(key, theirs)
		keys = fy_assoc(gb, keys, key, true);
	fy_foreach(key, base)
		keys = fy_assoc(gb, keys, key, true);
	if (fy_is_invalid(keys)) {
		*failp = true;
		return ours;
	}

	merged = fy_map_empty;
	fy_foreach(key, keys) {
		name = fy_is_string(key) ? fy_castp(&key, "") : "?";
		snprintf(sub, sizeof(sub), "%s%s%s", path, *path ? "/" : "",
			 name);
		v = store_merge3(gb, fy_get(base, key, fy_invalid),
				 fy_get(ours, key, fy_invalid),
				 fy_get(theirs, key, fy_invalid),
				 sub, depth + 1, conflictsp, failp);
		if (*failp)
			return ours;
		if (fy_is_invalid(v))
			continue;
		merged = fy_assoc(gb, merged, key, v);
		if (fy_is_invalid(merged)) {
			*failp = true;
			return ours;
		}
	}
	return merged;
}

fy_generic fyai_branch_store_merge(struct fy_generic_builder *gb,
				   fy_generic base, fy_generic ours,
				   fy_generic theirs, fy_generic *conflictsp)
{
	fy_generic conflicts, merged;
	bool fail;

	if (!fy_is_mapping(base))
		base = fy_map_empty;
	if (!fy_is_mapping(theirs))
		theirs = fy_map_empty;
	if (!fy_is_mapping(ours))
		ours = fy_map_empty;
	conflicts = fy_seq_empty;
	fail = false;
	merged = store_merge3(gb, base, ours, theirs, "", 0, &conflicts, &fail);
	if (conflictsp)
		*conflictsp = conflicts;
	if (fail)
		return fy_invalid;
	return fy_is_valid(merged) ? merged : fy_map_empty;
}

fy_generic fyai_branch_build(struct fy_generic_builder *gb,
			     const struct fyai_branch *b)
{
	fy_generic store, entry;

	store = fyai_branch_store_build(gb, b);
	if (fy_is_invalid(store))
		return fy_invalid;
	entry = fy_mapping(gb,
			   "head", fyai_generic_or_null(b->head),
			   "updated", fyai_generic_or_null(b->updated),
			   "op", fyai_generic_or_null(b->op),
			   "from", fyai_generic_or_null(b->from),
			   "prev", fyai_generic_or_null(b->prev),
			   "store", store);
	/* An entry that records no project state has no such member. */
	if (fy_is_mapping(b->project))
		entry = fy_assoc(gb, entry, "project", b->project);
	return entry;
}

/* Cap on ref-log entries reported for one branch. */
#define FYAI_BRANCH_REFLOG_MAX 4096

/*
 * Name the branch a fresh interactive session publishes to, as
 * "session/<YYYYMMDD>T<HHMMSS>.<microseconds>" in UTC. The time states when
 * the session started and orders the names as it orders the sessions. A name
 * already in @branches is resolved by a numeric suffix, so the caller always
 * receives a free one. Returns 0 on success, -1 when the name cannot be
 * formed.
 */
int fyai_branch_session_name(fy_generic branches, char *buf, size_t size)
{
	struct fyai_branch b;
	struct tm tm;
	uint64_t usec;
	time_t secs;
	char stamp[32];
	unsigned int n;
	int len;

	usec = fyai_branch_timestamp();
	secs = (time_t)(usec / 1000000U);
	if (!gmtime_r(&secs, &tm))
		return -1;
	if (!strftime(stamp, sizeof(stamp), "%Y%m%dT%H%M%S", &tm))
		return -1;
	len = snprintf(buf, size, "%s/%s.%06u", FYAI_BRANCH_SESSION_PREFIX,
		       stamp, (unsigned int)(usec % 1000000U));
	if (len < 0 || (size_t)len >= size)
		return -1;
	/* The clock can repeat a microsecond across two invocations. */
	for (n = 2; fyai_branch_lookup(branches, buf, &b); n++) {
		if (n > 1000)
			return -1;
		len = snprintf(buf, size, "%s/%s.%06u-%u",
			       FYAI_BRANCH_SESSION_PREFIX, stamp,
			       (unsigned int)(usec % 1000000U), n);
		if (len < 0 || (size_t)len >= size)
			return -1;
	}
	return 0;
}

/* One candidate session, for ordering the resume rows. */
struct branch_pick {
	fy_generic name;
	fy_generic entry;
	uint64_t updated;
};

/*
 * Newest first, then by name. The name breaks a tie so that a listing of
 * entries published in the same microsecond keeps a stable order.
 */
static int branch_pick_compare(const void *a, const void *b)
{
	const struct branch_pick *pa = a, *pb = b;

	if (pa->updated != pb->updated)
		return pa->updated > pb->updated ? -1 : 1;
	return strcmp(fy_castp(&pa->name, ""), fy_castp(&pb->name, ""));
}

/*
 * Collect the resumable branches of @branches into @pickp, newest first. A
 * sub-agent branch is work of a turn and not a session, so it is left out.
 * With @cwd and without @all, only a branch that started in that directory is
 * a candidate; a branch that records no directory is unknown and matches only
 * @all. Returns the count, or -1 when the array cannot be allocated. @ctx may
 * be NULL on a path that selects a branch before a context exists.
 */
static ssize_t branch_collect(struct fyai_ctx *ctx, fy_generic branches,
			      const char *cwd, bool all, const char *prefix,
			      struct branch_pick **pickp)
{
	struct branch_pick *picks;
	struct fyai_branch b;
	fy_generic name, entry;
	const char *nm, *dir;
	size_t cap;
	ssize_t n;

	*pickp = NULL;
	if (!fy_is_mapping(branches))
		return 0;
	cap = fy_generic_mapping_get_pair_count(branches);
	if (!cap)
		return 0;
	picks = malloc(cap * sizeof(*picks));
	fyai_error_check(ctx, picks, err_out,
			 "cannot allocate %zu branch candidates", cap);

	n = 0;
	fy_foreach_key_value(name, entry, branches) {
		nm = fy_castp(&name, "");
		if (fy_str_empty(nm))
			continue;
		if (prefix && strncmp(nm, prefix, strlen(prefix)))
			continue;
		if (!fyai_branch_decode(entry, &b))
			continue;
		if (fy_is_valid(b.agent))
			continue;
		if (!all && cwd) {
			dir = fyai_branch_cwd(&b);
			if (!dir || strcmp(dir, cwd))
				continue;
		}
		picks[n].name = name;
		picks[n].entry = entry;
		picks[n].updated = fyai_branch_updated(&b);
		n++;
	}
	qsort(picks, n, sizeof(*picks), branch_pick_compare);
	*pickp = picks;
	return n;

err_out:
	return -1;
}

fy_generic fyai_branch_select_page(struct fyai_ctx *ctx,
				   struct fy_generic_builder *gb,
				   fy_generic branches, const char *cwd,
				   bool all, size_t first, size_t count,
				   bool with_rev, size_t *totalp)
{
	struct branch_pick *picks;
	struct fyai_branch b;
	fy_generic out, row;
	size_t from, to, i;
	ssize_t n;

	out = fy_seq_empty;
	if (totalp)
		*totalp = 0;
	if (!gb)
		return out;
	n = branch_collect(ctx, branches, cwd, all, NULL, &picks);
	if (n < 0)
		return out;
	if (totalp)
		*totalp = (size_t)n;
	from = first < (size_t)n ? first : (size_t)n;
	to = (size_t)n - from > count ? from + count : (size_t)n;
	for (i = from; i < to; i++) {
		if (!fyai_branch_decode(picks[i].entry, &b))
			continue;
		row = fy_mapping(gb,
				 "branch", picks[i].name,
				 "updated", fy_value(gb, (long long)
					picks[i].updated),
				 "created", fy_value(gb, (long long)
					fyai_branch_created(&b)),
				 "cwd", fy_value(gb,
					fyai_branch_cwd(&b) ? : ""),
				 "turns", fy_value(gb,
					fyai_branch_turn_count(b.head,
						FYAI_BRANCH_WALK_MAX)),
				 "model", fy_value(gb,
					fy_get(b.config, "model", "-")),
				 "description", fy_value(gb,
					fy_castp(&b.description, "")));
		/* The word of the entry: it moves when the entry does. */
		if (with_rev)
			row = fy_assoc(gb, row, "rev",
				       fy_value(gb, (long long)picks[i].entry.v));
		out = fy_append(gb, out, row);
	}
	free(picks);
	return out;
}

fy_generic fyai_branch_select_rows(struct fyai_ctx *ctx,
				   struct fy_generic_builder *gb,
				   fy_generic branches, const char *cwd,
				   bool all)
{
	return fyai_branch_select_page(ctx, gb, branches, cwd, all, 0,
				       (size_t)-1, false, NULL);
}

fy_generic fyai_branch_pick_last(struct fyai_ctx *ctx, fy_generic branches,
				 const char *cwd, bool all, const char *prefix)
{
	struct branch_pick *picks;
	fy_generic name;
	ssize_t n;

	n = branch_collect(ctx, branches, cwd, all, prefix, &picks);
	name = fy_invalid;
	if (n > 0)
		name = picks[0].name;
	free(picks);
	return name;
}

long long fyai_branch_turn_count(fy_generic head, long long limit)
{
	fy_generic cur;
	long long n;

	n = 0;
	fyai_turn_foreach(cur, head) {
		if (++n >= limit)
			break;
	}
	return n;
}

fy_generic fyai_branches_set(struct fy_generic_builder *gb, fy_generic branches,
			     const char *name, fy_generic entry)
{
	if (!gb || !name)
		return fy_invalid;

	if (!fy_is_mapping(branches)) {
		if (fy_is_invalid(entry))
			return branches;
		branches = fy_gb_mapping(gb);
		if (!fy_is_valid(branches))
			return fy_invalid;
	}

	if (fy_is_invalid(entry))
		return fy_disassoc(gb, branches, name);
	return fy_assoc(gb, branches, name, entry);
}

/* Length of a branch entry's own ref-log chain, bounded so a corrupt or
 * cyclic prev link cannot spin here. */
static long long branch_chain_len(fy_generic entry)
{
	struct fyai_branch b;
	long long n;

	for (n = 0; n < FYAI_BRANCH_REFLOG_MAX; n++) {
		if (!fyai_branch_decode(entry, &b))
			break;
		entry = b.prev;
	}
	return n;
}

int fyai_ref_parse(const char *spec, char *buf, size_t size, long long *np)
{
	const char *sep, *num;
	char *end;
	size_t len;

	*np = 0;
	sep = strpbrk(spec, "~^@");
	len = sep ? (size_t)(sep - spec) : strlen(spec);
	if (len >= size)
		return -1;
	memcpy(buf, spec, len);
	buf[len] = '\0';
	if (!sep)
		return 0;

	/* Treat each '^' as one '~' step. */
	if (*sep == '^') {
		for (num = sep; *num == '^'; num++)
			(*np)++;
		return *num ? -1 : '~';
	}

	if (*sep == '~') {
		num = sep + 1;
	} else {
		if (sep[1] != '{')
			return -1;
		num = sep + 2;
	}
	if (!isdigit((unsigned char)*num))
		return -1;
	errno = 0;
	*np = strtoll(num, &end, 10);
	if (errno || *np < 0)
		return -1;
	if (*sep == '~')
		return *end ? -1 : '~';
	return (end[0] == '}' && !end[1]) ? '@' : -1;
}

/* True when @spec looks like a raw arena address rather than a branch name. */
static bool ref_looks_numeric(const char *spec)
{
	const char *p;

	for (p = spec; *p; p++) {
		if (!isxdigit((unsigned char)*p))
			return false;
	}
	return *spec != '\0';
}

int fyai_resolve_ref(struct fyai_ctx *ctx, const char *spec, fy_generic *headp)
{
	return fyai_resolve_ref_state(ctx, spec, headp, NULL);
}

int fyai_resolve_ref_state(struct fyai_ctx *ctx, const char *spec,
			   fy_generic *headp, fy_generic *storep)
{
	char parsed[256];
	struct fyai_branch b;
	fy_generic cur;
	const char *name;
	bool found, decoded;
	long long n, i;
	int kind;

	*headp = fy_invalid;
	if (storep)
		*storep = fy_invalid;
	fyai_error_check(ctx, spec && *spec, err_out, "empty reference");

	kind = fyai_ref_parse(spec, parsed, sizeof(parsed), &n);
	fyai_error_check(ctx, kind >= 0, err_out,
			 "malformed reference '%s'; use <branch>, "
			 "<branch>~N or <branch>@{N}", spec);
	name = !strcmp(parsed, "HEAD") ?
	       fy_sprintfa("%s", fyai_ctx_branch(ctx)) : parsed;
	fyai_error_check(ctx, fyai_branch_name_ref_valid(name), err_out,
			 "invalid branch name '%s'", name);

	found = fyai_branch_lookup(ctx->bstate->branches, name, &b);
	if (!found) {
		/*
		 * A bare hex string that names no branch is almost certainly
		 * someone reaching for a commit id. There are none: gc
		 * relocates arena objects, so an address is not a stable name.
		 * Say that rather than just "no such branch".
		 */
		if (ref_looks_numeric(name))
			fyai_error(ctx, "'%s' is not a reference; fyai has no "
				   "numeric ids - use <branch>, <branch>~N or "
				   "<branch>@{N}", name);
		else
			fyai_error(ctx, "no such branch '%s'", name);
		goto err_out;
	}

	if (kind == '@') {
		for (i = 0; i < n; i++) {
			decoded = fyai_branch_decode(b.prev, &b);
			fyai_error_check(ctx, decoded, err_out,
					 "%s: ref log has no entry %lld",
					 name, n);
		}
		if (storep)
			*storep = b.store;
		*headp = b.head;
		return 0;
	}

	if (kind == '~') {
		cur = b.head;
		for (i = 0; i < n; i++) {
			fyai_error_check(ctx, fy_is_valid(cur) &&
					 !fy_is_null(cur),
					 err_out,
					 "%s: only %lld turns, cannot go "
					 "back %lld", name, i, n);
			cur = fy_get(cur, "previous");
		}
		if (fy_is_valid(cur) && fy_is_null(cur))
			cur = fy_invalid;
		if (storep)
			*storep = b.store;
		*headp = cur;
		return 0;
	}

	if (storep)
		*storep = b.store;
	*headp = b.head;
	return 0;

err_out:
	return -1;
}

int fyai_resolve_ref_entry(struct fyai_ctx *ctx, const char *spec,
			   fy_generic *entryp)
{
	char parsed[256];
	struct fyai_branch b;
	const char *name;
	long long n, i;
	bool found, ok;
	int kind;

	*entryp = fy_invalid;
	fyai_error_check(ctx, spec && *spec, err_out, "empty reference");
	kind = fyai_ref_parse(spec, parsed, sizeof(parsed), &n);
	fyai_error_check(ctx, kind == 0 || kind == '@', err_out,
			 "'%s' does not name a ref-log entry; use <branch> or "
			 "<branch>@{N}", spec);
	name = !strcmp(parsed, "HEAD") ?
	       fy_sprintfa("%s", fyai_ctx_branch(ctx)) : parsed;
	fyai_error_check(ctx, fyai_branch_name_ref_valid(name), err_out,
			 "invalid branch name '%s'", name);
	found = fyai_branch_lookup(ctx->bstate->branches, name, &b);
	fyai_error_check(ctx, found, err_out, "no such branch '%s'", name);
	for (i = 0; kind == '@' && i < n; i++) {
		/* A stored link is data: check it before following it. */
		ok = fyai_branch_entry_contained(ctx->arena->durable_allocator,
						 b.prev, 1);
		if (ok)
			ok = fyai_branch_decode(b.prev, &b);
		fyai_error_check(ctx, ok, err_out,
				 "%s: ref log has no entry %lld", name, n);
	}
	*entryp = b.entry;
	return 0;

err_out:
	return -1;
}

fy_generic fyai_branch_list_data(struct fyai_ctx *ctx,
				  struct fy_generic_builder *gb,
				  const char *under, bool all)
{
	struct fyai_branch b;
	fy_generic out, name, entry;
	const char *nm, *active;

	out = fy_seq_empty;
	active = fyai_ctx_branch(ctx);
	if (!fy_is_mapping(ctx->bstate->branches))
		return out;

	fy_foreach_key_value(name, entry, ctx->bstate->branches) {
		/* Short strings require the address of the stored generic. */
		nm = fy_castp(&name, "");
		if (fy_str_empty(nm))
			continue;
		if (under && !fyai_branch_is_below(nm, under))
			continue;
		if (!fyai_branch_decode(entry, &b))
			continue;
		if (!all && fy_is_valid(b.agent))
			continue;

		out = fy_append(gb, out,
			fy_mapping(gb,
				   "current", fy_value(gb, (bool)!strcmp(nm, active)),
				   "branch", name,
				   "turns", fy_value(gb,
					fyai_branch_turn_count(b.head,
						FYAI_BRANCH_WALK_MAX)),
				   "model", fy_value(gb,
					fy_get(b.config, "model", "-")),
				   "updated", fy_value(gb, (long long)
					fyai_branch_updated(&b)),
				   "description", fy_value(gb,
					fy_castp(&b.description, ""))));
	}
	return out;
}

int fyai_branch_list(struct fyai_ctx *ctx, const char *under, bool all)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	fy_generic opts, keys, columns, c_current, c_branch, c_turns, c_model;
	fy_generic c_updated, c_desc;

	/* Each level is built apart: a nested builder call expands to megabytes. */
	keys = fy_sequence(gb, "current", "branch", "turns", "model", "updated",
			   "description");
	c_current = fy_mapping(gb, "name", "*", "format", "mark");
	c_branch = fy_mapping(gb, "name", "Branch", "align", "left");
	c_turns = fy_mapping(gb, "name", "Turns");
	c_model = fy_mapping(gb, "name", "Model", "align", "left");
	c_updated = fy_mapping(gb, "name", "Updated", "align", "left",
			       "format", "time");
	c_desc = fy_mapping(gb, "name", "Description", "align", "left");
	columns = fy_mapping(gb, "current", c_current, "branch", c_branch,
			     "turns", c_turns, "model", c_model,
			     "updated", c_updated, "description", c_desc);
	opts = fy_mapping(gb, "title", "Branches", "empty", "no branches",
			  "keys", keys, "columns", columns);
	return fyai_generic_to_markdown(ctx, opts,
			fyai_branch_list_data(ctx, gb, under, all));
}

int fyai_branch_show_data(struct fyai_ctx *ctx, struct fy_generic_builder *gb,
			  const char *name, fy_generic *datap)
{
	struct fyai_branch b;

	if (!name)
		name = fyai_ctx_branch(ctx);
	if (!fyai_branch_lookup(ctx->bstate->branches, name, &b)) {
		fyai_error(ctx, "no such branch '%s'", name);
		return -1;
	}

	*datap = fy_mapping(gb,
		"branch", fy_value(gb, name),
		"current", fy_value(gb, (bool)!strcmp(name,
					fyai_ctx_branch(ctx))),
		"turns", fy_value(gb, fyai_branch_turn_count(b.head,
					FYAI_BRANCH_WALK_MAX)),
		"model", fy_value(gb, fy_get(b.config, "model", "-")),
		"conversation_id", fy_value(gb, fy_castp(&b.conversation_id, "-")),
		"created", fy_value(gb, (long long)fyai_branch_created(&b)),
		"updated", fy_value(gb, (long long)fyai_branch_updated(&b)),
		"directory", fy_value(gb, fyai_branch_cwd(&b) ? : "-"),
		"description", fy_value(gb, fy_castp(&b.description, "-")),
		"agent", fy_value(gb, fy_get(b.agent, "persona", "-")),
		"reflog_entries", fy_value(gb, branch_chain_len(b.entry)));
	fyai_error_check(ctx, fy_is_valid(*datap), err_out,
			 "cannot build the details of branch '%s'", name);
	return 0;

err_out:
	return -1;
}

int fyai_branch_show(struct fyai_ctx *ctx, const char *name)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	fy_generic data, opts;

	if (fyai_branch_show_data(ctx, gb, name, &data))
		return -1;
	opts = fy_mapping(gb, "title", "Branch", "key_header", "Field",
			  "value_header", "Value",
			  "columns", fy_mapping(gb,
				"created", fy_mapping(gb, "format", "time"),
				"updated", fy_mapping(gb, "format", "time")));
	return fyai_generic_to_markdown(ctx, opts, data);
}

/* Publish changes to branches other than the active branch. */
static int branches_publish(struct fyai_ctx *ctx, fy_generic branches)
{
	fy_generic base;

	if (!fy_is_valid(branches)) {
		fyai_error(ctx, "cannot build the branch table");
		return -1;
	}
	base = ctx->bstate->branches;
	return fyai_publish_branches(ctx, base, branches);
}

static size_t branch_parent_len(const char *name)
{
	const char *slash;

	slash = strrchr(name, '/');
	return slash ? (size_t)(slash - name) : 0;
}

/*
 * Create branch @name from @start (or the current branch if NULL).
 * When @empty is true, copy configuration, catalog, and skills from @start
 * without inheriting its conversation history.
 */
static int branch_create(struct fyai_ctx *ctx, const char *name,
			 const char *start, const char *description,
			 bool switch_to, bool empty)
{
	struct fyai_branch b, cur, nb;
	fy_generic head, entry, branches, desc, store, now;
	bool found;
	int rc;

	fyai_error_check(ctx, fyai_branch_name_valid(name), err_out,
			 "invalid branch name '%s'", name ? name : "");
	found = fyai_branch_lookup(ctx->bstate->branches, name, &b);
	fyai_error_check(ctx, !found, err_out,
			 "branch '%s' already exists", name);

	/*
	 * A start point supplies both the conversation and the store: the
	 * configuration, the catalogue and every member this program does not
	 * know.
	 */
	head = fy_invalid;
	store = fy_invalid;
	fyai_branch_decode(fy_invalid, &nb);
	if (start) {
		rc = fyai_resolve_ref_state(ctx, start, &head, &store);
		fyai_error_check(ctx, !rc, err_out,
				 "could not resolve start point '%s'", start);
		fyai_branch_decode_store(store, &nb);
	} else if (fyai_branch_lookup(ctx->bstate->branches,
				      fyai_ctx_branch(ctx), &cur)) {
		head = cur.head;
		fyai_branch_decode_store(cur.store, &nb);
	} else {
		/* A session not stored yet starts the branch from its context. */
		found = ctx->bstate->session_unstored &&
			!strcmp(ctx->bstate->session_unstored, fyai_ctx_branch(ctx));
		fyai_error_check(ctx, found, err_out,
				 "current branch '%s' is missing",
				 fyai_ctx_branch(ctx));
		head = ctx->turn->last_message;
		nb.config = ctx->bstate->config;
		nb.catalog = ctx->bstate->catalog;
		nb.catalog_base = ctx->bstate->catalog_base;
		nb.skills = ctx->bstate->skills;
	}

	if (empty)
		head = fy_invalid;
	desc = description ? fy_value(ctx->arena->gb, description) : fy_invalid;

	now = fy_value(ctx->arena->gb, (long long)fyai_branch_timestamp());
	nb.head = head;
	nb.created = now;
	nb.conversation_id = fyai_branch_new_conversation_id(ctx->arena->gb);
	fyai_error_check(ctx, fy_is_valid(nb.conversation_id), err_out,
			 "could not allocate a conversation ID for '%s'", name);
	nb.updated = now;
	nb.cwd = fyai_branch_cwd_generic(ctx->arena->gb);
	nb.description = desc;
	nb.agent = fy_invalid;
	nb.import = fy_invalid;
	/* New branches start with empty inbox, fence, and cursor maps. */
	nb.inbox = fy_invalid;
	nb.fence = fy_invalid;
	nb.cursor = fy_invalid;
	nb.op = fy_value(ctx->arena->gb, FYAI_BRANCH_OP_CREATE);
	nb.from = fy_invalid;
	nb.prev = fy_invalid;
	entry = fyai_branch_build(ctx->arena->gb, &nb);
	branches = fyai_branches_set(ctx->arena->gb, ctx->bstate->branches, name, entry);
	rc = branches_publish(ctx, branches);
	fyai_error_check(ctx, !rc, err_out,
			 "could not publish branch '%s'", name);

	if (switch_to)
		return fyai_branch_checkout(ctx, name, false, NULL);
	return 0;

err_out:
	return -1;
}

int fyai_branch_create(struct fyai_ctx *ctx, const char *name,
		       const char *start, const char *description,
		       bool switch_to)
{
	return branch_create(ctx, name, start, description, switch_to, false);
}

int fyai_branch_create_empty(struct fyai_ctx *ctx, const char *name,
			     const char *start)
{
	return branch_create(ctx, name, start, NULL, false, true);
}

int fyai_branch_import(struct fyai_ctx *ctx, const char *name, fy_generic head,
		       fy_generic provenance, fy_generic cwd,
		       const char *description)
{
	struct fyai_branch existing, nb;
	fy_generic entry, branches, now;
	bool valid, found;
	int rc;

	valid = fyai_branch_name_valid(name);
	fyai_error_check(ctx, valid, err_out,
			 "invalid import branch name '%s'", name ? name : "");
	found = fyai_branch_lookup(ctx->bstate->branches, name, &existing);
	fyai_error_check(ctx, !found,
			 err_out, "import branch '%s' already exists", name);

	head = fy_gb_internalize(ctx->arena->gb, head);
	provenance = fy_gb_internalize(ctx->arena->gb, provenance);
	if (fy_is_valid(cwd))
		cwd = fy_gb_internalize(ctx->arena->gb, cwd);
	fyai_error_check(ctx, fy_is_valid(head) && fy_is_valid(provenance),
			 err_out, "cannot store imported session on branch '%s'",
			 name);

	now = fy_value(ctx->arena->gb, (long long)fyai_branch_timestamp());
	fyai_branch_decode(fy_invalid, &nb);
	nb.config = ctx->bstate->config;
	nb.catalog = ctx->bstate->catalog;
	nb.catalog_base = ctx->bstate->catalog_base;
	nb.head = head;
	nb.created = now;
	nb.conversation_id = fyai_branch_new_conversation_id(ctx->arena->gb);
	fyai_error_check(ctx, fy_is_valid(nb.conversation_id), err_out,
			 "could not allocate a conversation ID for '%s'", name);
	nb.updated = now;
	nb.cwd = fy_is_valid(cwd) ? cwd : fyai_branch_cwd_generic(ctx->arena->gb);
	nb.description = description ?
		fy_value(ctx->arena->gb, description) : fy_invalid;
	nb.agent = fy_invalid;
	nb.import = provenance;
	nb.op = fy_value(ctx->arena->gb, "import");
	nb.from = fy_invalid;
	nb.prev = fy_invalid;
	entry = fyai_branch_build(ctx->arena->gb, &nb);
	fyai_error_check(ctx, fy_is_valid(entry), err_out,
			 "cannot build imported branch '%s'", name);
	branches = fyai_branches_set(ctx->arena->gb, ctx->bstate->branches, name, entry);
	fyai_error_check(ctx, fy_is_valid(branches), err_out,
			 "cannot place imported branch '%s'", name);
	rc = fyai_publish_branches(ctx, ctx->bstate->branches, branches);
	fyai_error_check(ctx, !rc, err_out,
			 "cannot publish imported branch '%s'", name);
	fyai_result(ctx, "imported foreign session as branch %s\n", name);
	return 0;

err_out:
	return -1;
}

int fyai_branch_delete(struct fyai_ctx *ctx, const char *name, bool force)
{
	struct fyai_branch b;
	fy_generic branches, entry;
	const char *nm, *newname;
	size_t plen;
	bool found;
	int rc;

	fyai_error_check(ctx, strcmp(name, fyai_ctx_branch(ctx)), err_out,
			 "cannot delete the current branch '%s'", name);
	found = fyai_branch_lookup(ctx->bstate->branches, name, &b);
	fyai_error_check(ctx, found, err_out, "no such branch '%s'", name);
	fyai_error_check(ctx, force || fy_is_invalid(b.head), err_out,
			 "branch '%s' has turns; use --force to delete it",
			 name);

	/* Children move to the deleted branch's parent, or to the empty root. */
	plen = branch_parent_len(name);
	fy_foreach(nm, ctx->bstate->branches) {
		if (fy_str_empty(nm) || !strcmp(nm, name) ||
		    !fyai_branch_is_below(nm, name))
			continue;
		newname = plen ?
			  fy_sprintfa("%.*s%s", (int)plen, name,
				      nm + strlen(name)) :
			  fy_sprintfa("%s", nm + strlen(name) + 1);
		found = fyai_branch_lookup(ctx->bstate->branches, newname, &b);
		fyai_error_check(ctx, !found, err_out,
				 "cannot reparent '%s': branch '%s' exists",
				 nm, newname);
	}

	branches = ctx->bstate->branches;
	fy_foreach_key_value(nm, entry, ctx->bstate->branches) {
		if (fy_str_empty(nm) || !fyai_branch_is_below(nm, name))
			continue;
		branches = fyai_branches_set(ctx->arena->gb, branches, nm, fy_invalid);
		if (!strcmp(nm, name))
			continue;
		newname = plen ?
			  fy_sprintfa("%.*s%s", (int)plen, name,
				      nm + strlen(name)) :
			  fy_sprintfa("%s", nm + strlen(name) + 1);
		found = fyai_branch_decode(entry, &b);
		fyai_error_check(ctx, found, err_out,
				 "could not decode child branch '%s'", nm);
		b.updated = fy_value(ctx->arena->gb, (long long)
				     fyai_branch_timestamp());
		b.op = fy_value(ctx->arena->gb, FYAI_BRANCH_OP_RENAME);
		b.from = fy_value(ctx->arena->gb, nm);
		b.prev = entry;
		entry = fyai_branch_build(ctx->arena->gb, &b);
		fyai_error_check(ctx, fy_is_valid(entry), err_out,
				 "could not record reparenting of '%s'", nm);
		branches = fyai_branches_set(ctx->arena->gb, branches, newname, entry);
		if (!strcmp(nm, fyai_ctx_branch(ctx))) {
			rc = fyai_ctx_set_branch(ctx, newname);
			fyai_error_check(ctx, !rc, err_out,
					 "could not reparent current branch");
		}
		if (ctx->bstate->head_branch && !strcmp(nm, ctx->bstate->head_branch)) {
			ctx->bstate->head_branch = fyai_ctx_keep_str(ctx, newname);
			fyai_error_check(ctx, ctx->bstate->head_branch, err_out,
					 "could not reparent HEAD");
		}
	}
	fyai_error_check(ctx, fy_generic_mapping_get_pair_count(branches),
			 err_out, "cannot delete the last branch");
	rc = branches_publish(ctx, branches);
	fyai_error_check(ctx, !rc, err_out,
			 "could not publish deletion of '%s'", name);
	return 0;

err_out:
	return -1;
}

int fyai_branch_rename(struct fyai_ctx *ctx, const char *from, const char *to)
{
	struct fyai_branch b;
	fy_generic branches, entry;
	char newname[512];
	const char *nm;
	bool found, renamed_current;
	int rc;

	found = fyai_branch_lookup(ctx->bstate->branches, from, &b);
	fyai_error_check(ctx, found, err_out, "no such branch '%s'", from);
	fyai_error_check(ctx, fyai_branch_name_valid(to), err_out,
			 "invalid branch name '%s'", to);
	found = fyai_branch_lookup(ctx->bstate->branches, to, &b);
	fyai_error_check(ctx, !found, err_out,
			 "branch '%s' already exists", to);

	/* Check every renamed child before changing the mapping. */
	fy_foreach(nm, ctx->bstate->branches) {
		if (fy_str_empty(nm) || !fyai_branch_is_below(nm, from))
			continue;
		if (snprintf(newname, sizeof(newname), "%s%s", to,
			     nm + strlen(from)) >= (int)sizeof(newname)) {
			fyai_error_check(ctx, false, err_out,
					 "renamed branch name too long");
		}
		found = fyai_branch_lookup(ctx->bstate->branches, newname, &b);
		fyai_error_check(ctx, !found, err_out,
				 "branch '%s' already exists", newname);
	}

	branches = ctx->bstate->branches;
	renamed_current = false;
	fy_foreach_key_value(nm, entry, ctx->bstate->branches) {
		if (fy_str_empty(nm) || !fyai_branch_is_below(nm, from))
			continue;
		snprintf(newname, sizeof(newname), "%s%s", to,
			 nm + strlen(from));
		/* Record the previous name in the branch ref log. */
		if (strcmp(nm, fyai_ctx_branch(ctx))) {
			fyai_branch_decode(entry, &b);
			b.updated = fy_value(ctx->arena->gb, (long long)
					     fyai_branch_timestamp());
			b.op = fy_value(ctx->arena->gb, FYAI_BRANCH_OP_RENAME);
			b.from = fy_value(ctx->arena->gb, nm);
			b.prev = entry;
			entry = fyai_branch_build(ctx->arena->gb, &b);
			if (!fy_is_valid(entry)) {
				fyai_error(ctx, "could not record the rename "
					   "of '%s'", nm);
				return -1;
			}
		}
		branches = fyai_branches_set(ctx->arena->gb, branches, nm, fy_invalid);
		branches = fyai_branches_set(ctx->arena->gb, branches, newname, entry);
		if (!strcmp(nm, fyai_ctx_branch(ctx))) {
			renamed_current = true;
			rc = fyai_ctx_set_branch(ctx, newname);
			fyai_error_check(ctx, !rc, err_out,
					 "could not rename current branch");
		}
		if (ctx->bstate->head_branch && !strcmp(nm, ctx->bstate->head_branch)) {
			ctx->bstate->head_branch = fyai_ctx_keep_str(ctx, newname);
			fyai_error_check(ctx, ctx->bstate->head_branch, err_out,
					 "could not rename HEAD");
		}
	}
	/*
	 * When the current branch moved, the publish that follows rebuilds its
	 * entry under the new name; re-point the ref-log link at the entry now
	 * carrying it, or the chain would restart.
	 */
	if (renamed_current) {
		fyai_branch_lookup(branches, fyai_ctx_branch(ctx), &b);
		fyai_ctx_branch_prev_set(ctx, b.entry);
		fyai_branch_op_set(ctx, FYAI_BRANCH_OP_RENAME, from);
	}
	rc = branches_publish(ctx, branches);
	fyai_error_check(ctx, !rc, err_out,
			 "could not publish rename of '%s'", from);
	return 0;

err_out:
	return -1;
}

int fyai_branch_adopt(struct fyai_ctx *ctx, const char *name, bool keep_head)
{
	struct fyai_branch b;
	int rc;

	fyai_error_check(ctx, fyai_branch_name_ref_valid(name), err_out,
			 "invalid branch name '%s'", name ? name : "");
	rc = fyai_branch_lookup(ctx->bstate->branches, name, &b);
	fyai_error_check(ctx, rc, err_out, "no such branch '%s'", name);
	/* Resuming a session selects it for this invocation, as --branch does.
	 * Only a checkout moves the branch the next invocation starts on. */
	rc = keep_head ? fyai_ctx_set_branch(ctx, name) :
			 fyai_ctx_checkout(ctx, name);
	fyai_error_check(ctx, !rc, err_out,
			 "could not adopt branch '%s'", name);

	/* A stored branch ends the session that no publish stored. */
	ctx->bstate->session_unstored = NULL;
	ctx->turn->last_message = b.head;
	ctx->bstate->config = b.config;
	ctx->bstate->catalog = b.catalog;
	ctx->bstate->catalog_base = b.catalog_base;
	ctx->bstate->skills = b.skills;
	ctx->bstate->desc = b.description;
	ctx->bstate->agent = b.agent;
	fyai_ctx_branch_prev_set(ctx, b.entry);
	fyai_background_reset(ctx);
	return 0;

err_out:
	return -1;
}

int fyai_branch_checkout(struct fyai_ctx *ctx, const char *name, bool create,
			 const char *start)
{
	struct fyai_branch b;
	bool exists;
	int rc;

	/* -b creates, thus it takes the strict test; a plain checkout selects. */
	fyai_error_check(ctx, create ? fyai_branch_name_valid(name) :
			      fyai_branch_name_ref_valid(name), err_out,
			 "invalid branch name '%s'", name ? name : "");
	exists = fyai_branch_lookup(ctx->bstate->branches, name, &b);
	fyai_error_check(ctx, exists || create, err_out,
			 "no such branch '%s'; use -b to create it", name);
	if (!exists && create) {
		rc = fyai_branch_create(ctx, name, start, NULL, false);
		fyai_error_check(ctx, !rc, err_out,
				 "could not create branch '%s'", name);
		exists = fyai_branch_lookup(ctx->bstate->branches, name, &b);
		fyai_error_check(ctx, exists, err_out,
				 "created branch '%s' is missing", name);
	} else if (start) {
		fyai_error_check(ctx, create, err_out,
				 "a start point needs -b to make '%s'", name);
		fyai_error_check(ctx, false, err_out,
				 "branch '%s' already exists", name);
	}
	rc = fyai_branch_adopt(ctx, name, false);
	fyai_error_check(ctx, !rc, err_out,
			 "could not check out branch '%s'", name);

	fyai_branch_op_set(ctx, FYAI_BRANCH_OP_CHECKOUT, NULL);
	rc = fyai_publish_state(ctx);
	fyai_error_check(ctx, !rc, err_out,
			 "could not publish checkout of '%s'", name);
	return 0;

err_out:
	return -1;
}

int fyai_branch_reset(struct fyai_ctx *ctx, const char *spec)
{
	fy_generic head;

	if (fyai_resolve_ref(ctx, spec, &head))
		return -1;

	/* The previous head remains available as "<branch>@{1}". */
	ctx->turn->last_message = head;
	fyai_background_reset(ctx);
	fyai_branch_op_set(ctx, FYAI_BRANCH_OP_RESET, NULL);
	if (fyai_publish_state(ctx))
		return -1;

	return fyai_request_identity_sync(ctx);
}

int fyai_branch_describe(struct fyai_ctx *ctx, const char *name,
			 const char *description)
{
	struct fyai_branch b;
	fy_generic entry, branches, desc;

	if (!name)
		name = fyai_ctx_branch(ctx);
	if (!fyai_branch_lookup(ctx->bstate->branches, name, &b)) {
		fyai_error(ctx, "no such branch '%s'", name);
		return -1;
	}

	desc = description && *description ?
	       fy_value(ctx->arena->gb, description) : fy_invalid;

	if (!strcmp(name, fyai_ctx_branch(ctx))) {
		ctx->bstate->desc = desc;
		fyai_branch_op_set(ctx, FYAI_BRANCH_OP_DESCRIBE, NULL);
		return fyai_publish_state(ctx);
	}

	b.updated = fy_value(ctx->arena->gb, (long long)fyai_branch_timestamp());
	b.description = desc;
	b.op = fy_value(ctx->arena->gb, FYAI_BRANCH_OP_DESCRIBE);
	b.from = fy_invalid;
	b.prev = b.entry;
	entry = fyai_branch_build(ctx->arena->gb, &b);
	branches = fyai_branches_set(ctx->arena->gb, ctx->bstate->branches, name, entry);
	return branches_publish(ctx, branches);
}

/* Report the current root or the root named by @spec. */
int fyai_root_data(struct fyai_ctx *ctx, struct fy_generic_builder *gb,
		   const char *spec, bool verbose, fy_generic *datap)
{
	struct fyai_root r;
	fy_generic root;
	const char *handle;
	fy_generic_value v;
	int rc;

	fyai_error_check(ctx, ctx->arena->refs_head, err_out,
			 "no arena root yet; run fyai init");

	/* A symbolic reference selects the root that produced its value. */
	v = ctx->arena->refs_head;
	if (spec) {
		rc = fyai_root_resolve_spec(ctx->arena->durable_allocator,
					    ctx->arena->refs_head, spec, &v);
		fyai_error_check(ctx, !rc, err_out,
				 "'%s' names no root in this arena", spec);
	}
	handle = fy_sprintfa("%llx", (unsigned long long)v);
	if (!verbose) {
		*datap = fy_value(gb, handle);
		return 0;
	}

	root = (fy_generic){ .v = v };
	rc = fyai_root_decode(root, &r);
	fyai_error_check(ctx, rc >= 0, err_out, "unrecognized arena root");
	*datap = fy_mapping(gb,
		"root", fy_value(gb, handle),
		"head", fy_value(gb, fyai_root_head_name(&r) ?
				fyai_root_head_name(&r) : ""),
		"branches", fy_value(gb, (long long)
			fy_generic_mapping_get_pair_count(r.branches)),
		"pinned", fy_value(gb, ctx->cfg->root_pinned));
	return 0;

err_out:
	return -1;
}
