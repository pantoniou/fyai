/* SPDX-License-Identifier: MIT */
/*
 * Search the turns of a session, also those that a compaction replaced, and
 * those of the branches below it.
 *
 * A compaction restarts the chain: its turn has no `previous` and keeps the
 * old head as `compacted_from`. This file walks the chain of a head and
 * follows each `compacted_from`. A turn is numbered from the oldest one of
 * its branch, from 0. A turn that an earlier walk met is not met again, so a
 * branch that forked from another one reports only its own turns.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "fyai.h"
#include "fyai_branch.h"
#include "fyai_history.h"
#include "fyai_media.h"
#include "fyai_provider.h"
#include "fyai_turn.h"

#define FYAI_MODULE FYAIEM_TOOLS

#define HISTORY_SNIPPET		80
#define HISTORY_WORDS		8
#define HISTORY_LIMIT_DEFAULT	20
#define HISTORY_READ_MAX	16000

struct history_chain {
	fy_generic *turns;	/* newest first */
	size_t count;
	size_t cap;
	size_t current;		/* the turns [0, current) are not compacted */
};

/* The turns that a walk met, sorted by value. */
struct history_seen {
	fy_generic_value *v;
	size_t count;
	size_t cap;
};

/* Make an empty chain; it owns nothing until a turn is added. */
static void history_chain_reset(struct history_chain *c)
{
	memset(c, 0, sizeof(*c));
}

static void history_chain_free(struct history_chain *c)
{
	free(c->turns);
	history_chain_reset(c);
}

static void history_seen_reset(struct history_seen *s)
{
	memset(s, 0, sizeof(*s));
}

static void history_seen_free(struct history_seen *s)
{
	free(s->v);
	history_seen_reset(s);
}

int fyai_history_scope_parse(const char *name)
{
	if (!name || !*name || !strcmp(name, "earlier"))
		return FYAI_HISTORY_EARLIER;
	if (!strcmp(name, "current"))
		return FYAI_HISTORY_CURRENT;
	if (!strcmp(name, "all"))
		return FYAI_HISTORY_ALL;
	return -1;
}

int fyai_history_branches_parse(const char *name)
{
	if (!name || !*name || !strcmp(name, "self"))
		return FYAI_HISTORY_SELF;
	if (!strcmp(name, "descendants"))
		return FYAI_HISTORY_DESCENDANTS;
	return -1;
}

int fyai_history_role_parse(const char *name)
{
	if (!name || !*name || !strcmp(name, "any"))
		return FYAI_HISTORY_ANY;
	if (!strcmp(name, "user"))
		return FYAI_HISTORY_USER;
	if (!strcmp(name, "assistant"))
		return FYAI_HISTORY_ASSISTANT;
	if (!strcmp(name, "tool"))
		return FYAI_HISTORY_TOOL;
	return -1;
}

static int history_value_cmp(const void *a, const void *b)
{
	fy_generic_value x = *(const fy_generic_value *)a;
	fy_generic_value y = *(const fy_generic_value *)b;

	return x < y ? -1 : x > y;
}

static bool history_seen_has(const struct history_seen *s, fy_generic turn)
{
	return s->count && bsearch(&turn.v, s->v, s->count, sizeof(*s->v),
				   history_value_cmp);
}

/* Remember the turns of @c, which are all new. */
static int history_seen_add(struct history_seen *s,
			    const struct history_chain *c)
{
	fy_generic_value *grown;
	size_t i;

	if (s->count + c->count > s->cap) {
		s->cap = (s->count + c->count) * 2;
		grown = realloc(s->v, s->cap * sizeof(*s->v));
		if (!grown)
			return -1;
		s->v = grown;
	}
	for (i = 0; i < c->count; i++)
		s->v[s->count++] = c->turns[i].v;
	qsort(s->v, s->count, sizeof(*s->v), history_value_cmp);
	return 0;
}

static int history_chain_add(struct history_chain *c, fy_generic turn)
{
	fy_generic *grown;

	if (c->count == c->cap) {
		c->cap = c->cap ? c->cap * 2 : 64;
		grown = realloc(c->turns, c->cap * sizeof(*c->turns));
		if (!grown)
			return -1;
		c->turns = grown;
	}
	c->turns[c->count++] = turn;
	return 0;
}

/*
 * Collect the turns of @head, newest first, and follow each compaction to
 * the chain that it replaced. A turn in @seen ends the walk.
 */
static int history_chain_collect(fy_generic head,
				 const struct history_seen *seen,
				 struct history_chain *c)
{
	fy_generic cur, from, next;
	bool compacted = false, stop;
	size_t guard = 0;

	history_chain_reset(c);
	next = head;
	while (fy_is_valid(next) && !fy_is_null(next)) {
		from = fy_invalid;
		stop = false;
		fyai_turn_foreach(cur, next) {
			if (seen && history_seen_has(seen, cur)) {
				stop = true;
				break;
			}
			if (history_chain_add(c, cur))
				return -1;
			if (fyai_turn_compacted(cur)) {
				from = fy_get(fyai_turn_meta(cur),
					      "compacted_from", fy_invalid);
				if (!compacted) {
					c->current = c->count;
					compacted = true;
				}
				break;
			}
		}
		if (stop)
			break;
		next = from;
		if (++guard > FYAI_TURN_CHAIN_MAX)
			return -1;
	}
	if (!compacted)
		c->current = c->count;
	return 0;
}

/* The text of one message, or "" when it has none. */
static const char *history_message_text(struct fy_generic_builder *gb,
					fy_generic msg)
{
	fy_generic text;

	text = fyai_media_text(gb, fy_get(msg, "content", fy_invalid));
	if (!*fy_castp(&text, ""))
		text = fy_get(msg, "output", fy_invalid);
	return fy_gb_intern_string(gb, fy_castp(&text, ""));
}

static bool history_role_is(fy_generic msg, int role)
{
	fy_generic r = fy_get(msg, "role", fy_invalid);
	fy_generic type = fy_get(msg, "type", fy_invalid);

	switch (role) {
	case FYAI_HISTORY_USER:
		return fy_equal(r, "user");
	case FYAI_HISTORY_ASSISTANT:
		return fy_equal(r, "assistant");
	case FYAI_HISTORY_TOOL:
		return fy_equal(r, "tool") || fyai_item_type_is_call_output(type);
	default:
		return fy_any_equal(r, "user", "assistant", "tool") ||
		       fyai_item_type_is_call_output(type);
	}
}

/* The words of the messages of @turn that @role selects, as an allocation. */
static char *history_turn_text(struct fy_generic_builder *gb, fy_generic turn,
			       int role, bool labels)
{
	fy_generic msg, r;
	const char *s;
	char *buf = NULL;
	size_t len = 0;
	FILE *f;

	f = open_memstream(&buf, &len);
	if (!f)
		return NULL;
	fy_foreach(msg, fy_get(turn, "messages", fy_seq_empty)) {
		if (!history_role_is(msg, role))
			continue;
		s = history_message_text(gb, msg);
		if (!*s)
			continue;
		if (labels) {
			r = fy_get(msg, "role", fy_invalid);
			fprintf(f, "%s: ", fy_is_valid(r) ?
				fy_castp(&r, "tool") : "tool");
		}
		fprintf(f, "%s\n", s);
	}
	fclose(f);
	return buf;
}

/* The words of @query, split in place. */
static size_t history_words(char *query, char **words)
{
	size_t n = 0;
	char *save = NULL, *w;

	for (w = strtok_r(query, " \t\r\n", &save); w && n < HISTORY_WORDS;
	     w = strtok_r(NULL, " \t\r\n", &save))
		words[n++] = w;
	return n;
}

/* The text around the first word, in @gb. */
static fy_generic history_snippet(struct fy_generic_builder *gb, const char *s,
				  const char *word)
{
	const char *at = strcasestr(s, word);
	size_t start, len, max;

	if (!at)
		return fy_value(gb, "");
	start = (size_t)(at - s) > HISTORY_SNIPPET ?
		(size_t)(at - s) - HISTORY_SNIPPET : 0;
	max = 2 * HISTORY_SNIPPET + strlen(word);
	len = strlen(s + start);
	if (len > max)
		len = max;
	return fy_stringf(gb, "%s%.*s%s", start ? "..." : "", (int)len,
			  s + start, s[start + len] ? "..." : "");
}

/* The head of @branch: the live head for the branch of the session. */
static fy_generic history_head(struct fyai_ctx *ctx, const char *branch,
			       bool *foundp)
{
	struct fyai_branch b;

	*foundp = true;
	if (!branch || !strcmp(branch, fyai_ctx_branch(ctx)))
		return ctx->turn->last_message;
	if (!fyai_branch_lookup(ctx->bstate->branches, branch, &b)) {
		*foundp = false;
		return fy_invalid;
	}
	return b.head;
}

/* Search the turns of one branch; rows go on @rows. */
static int history_search_branch(struct fy_generic_builder *gb,
				 const struct history_chain *c,
				 const char *branch, bool own, char **words,
				 size_t n,
				 const struct fyai_history_query *q,
				 long long limit, long long *foundp,
				 fy_generic *rows)
{
	size_t i, w, from, to;
	char *text;
	bool all;

	/* The whole of another branch is outside this context. */
	from = own && q->scope == FYAI_HISTORY_EARLIER ? c->current : 0;
	to = own && q->scope == FYAI_HISTORY_CURRENT ? c->current : c->count;
	for (i = from; i < to && *foundp < limit; i++) {
		text = history_turn_text(gb, c->turns[i], q->role, false);
		if (!text)
			return -1;
		all = true;
		for (w = 0; w < n && all; w++)
			all = strcasestr(text, words[w]) != NULL;
		if (all) {
			*rows = fy_append(gb, *rows, fy_mapping(gb,
				"branch", branch,
				"turn", (long long)(c->count - 1 - i),
				"where", i < c->current ? "current" : "earlier",
				"role", q->role == FYAI_HISTORY_USER ? "user" :
					q->role == FYAI_HISTORY_ASSISTANT ?
					"assistant" :
					q->role == FYAI_HISTORY_TOOL ? "tool" :
					"any",
				"text", history_snippet(gb, text, words[0])));
			(*foundp)++;
		}
		free(text);
	}
	return 0;
}

bool fyai_history_context_find(struct fyai_ctx *ctx,
			       fyai_history_match_fn match, void *userdata)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	struct history_chain c;
	fy_generic head;
	char *text;
	size_t i;
	bool ok, found = false;

	history_chain_reset(&c);
	head = history_head(ctx, NULL, &ok);
	/* A context that cannot be read is taken to hold what is looked for. */
	if (history_chain_collect(head, NULL, &c))
		found = true;
	for (i = 0; !found && i < c.current; i++) {
		text = history_turn_text(gb, c.turns[i], FYAI_HISTORY_ANY,
					 false);
		found = !text || match(text, userdata);
		free(text);
	}
	history_chain_free(&c);
	return found;
}

int fyai_history_search(struct fyai_ctx *ctx, struct fy_generic_builder *gb,
			const struct fyai_history_query *q, fy_generic *rowsp)
{
	struct history_chain c;
	struct history_seen seen;
	const char *self = fyai_ctx_branch(ctx), *name;
	char *words[HISTORY_WORDS], *qs = NULL;
	fy_generic rows = fy_seq_empty, head, nm, bname;
	long long found = 0, limit = q->limit;
	size_t n;
	bool ok;
	int err, rc = -1;

	if (limit <= 0)
		limit = HISTORY_LIMIT_DEFAULT;
	if (limit > FYAI_HISTORY_LIMIT_MAX)
		limit = FYAI_HISTORY_LIMIT_MAX;
	history_chain_reset(&c);
	history_seen_reset(&seen);
	qs = q->query ? strdup(q->query) : NULL;
	fyai_error_check(ctx, qs, out, "history: search needs a query");
	n = history_words(qs, words);
	fyai_error_check(ctx, n, out, "history: search needs a query");

	/* The branch of the session first, then those below it. */
	head = history_head(ctx, NULL, &ok);
	err = history_chain_collect(head, NULL, &c);
	fyai_error_check(ctx, !err, out, "history: cannot walk the turns");
	err = history_search_branch(gb, &c, self, true, words, n, q, limit,
				    &found, &rows);
	fyai_error_check(ctx, !err, out, "history: out of memory");
	if (q->branches == FYAI_HISTORY_DESCENDANTS) {
		err = history_seen_add(&seen, &c);
		fyai_error_check(ctx, !err, out, "history: out of memory");
		fy_foreach(nm, ctx->bstate->branches) {
			name = fy_castp(&nm, "");
			if (!*name || !strcmp(name, self) ||
			    !fyai_branch_is_below(name, self))
				continue;
			history_chain_free(&c);
			bname = fy_stringf(gb, "%s", name);
			head = history_head(ctx, name, &ok);
			if (!ok)
				continue;
			err = history_chain_collect(head, &seen, &c);
			fyai_error_check(ctx, !err, out,
					 "history: cannot walk the turns");
			err = history_search_branch(gb, &c,
						    fy_castp(&bname, ""), false,
						    words, n, q, limit, &found,
						    &rows);
			fyai_error_check(ctx, !err, out,
					 "history: out of memory");
			err = history_seen_add(&seen, &c);
			fyai_error_check(ctx, !err, out,
					 "history: out of memory");
			if (found >= limit)
				break;
		}
	}
	*rowsp = rows;
	rc = 0;
out:
	history_chain_free(&c);
	history_seen_free(&seen);
	free(qs);
	return rc;
}

int fyai_history_read(struct fyai_ctx *ctx, struct fy_generic_builder *gb,
		      const char *branch, long long index, fy_generic *resultp)
{
	struct history_chain c;
	fy_generic head;
	char *text = NULL;
	size_t pos;
	bool ok, in_range;
	int err, rc = -1;

	history_chain_reset(&c);
	if (!branch || !*branch)
		branch = fyai_ctx_branch(ctx);
	head = history_head(ctx, branch, &ok);
	fyai_error_check(ctx, ok, out, "history: no branch '%s'", branch);
	err = history_chain_collect(head, NULL, &c);
	fyai_error_check(ctx, !err, out, "history: cannot walk the turns");
	in_range = index >= 0 && (size_t)index < c.count;
	fyai_error_check(ctx, in_range, out,
			 "history: no turn %lld; the branch has %zu turns",
			 index, c.count);
	pos = c.count - 1 - (size_t)index;
	text = history_turn_text(gb, c.turns[pos], FYAI_HISTORY_ANY, true);
	fyai_error_check(ctx, text, out, "history: out of memory");
	if (strlen(text) > HISTORY_READ_MAX)
		text[HISTORY_READ_MAX] = '\0';
	*resultp = fy_mapping(gb, "branch", fy_stringf(gb, "%s", branch),
			      "turn", index,
			      "where", pos < c.current ? "current" : "earlier",
			      "text", fy_value(gb, text));
	rc = 0;
out:
	free(text);
	history_chain_free(&c);
	return rc;
}
