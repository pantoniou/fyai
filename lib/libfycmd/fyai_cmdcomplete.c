/*
 * fyai_cmdcomplete.c - completion from the command definitions
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <libfyaml.h>
#include <libfyaml/libfyaml-util.h>

#include "fyai_cmdline.h"

struct fyai_cmd_completion {
	fy_generic reg;
	const struct fyai_cmd_complete_ops *ops;
	void *user;
	fy_generic def;			/* the command being completed */
	struct fy_generic_builder *gb;	/* scratch, for this completion */
	enum fyai_cmd_surface surface;
	const char *partial;
	size_t plen;
	fyai_cmd_candidate_fn add;
	void *arg;
	unsigned int directives;
	/* The words that an array argument took before the partial one. */
	const char *const *given;
	size_t ngiven;
};

void fyai_cmd_completion_add(struct fyai_cmd_completion *c, const char *value,
			     const char *description)
{
	size_t len;

	if (!value || strncmp(value, c->partial, c->plen))
		return;
	len = strlen(value);
	/* A path segment or an assignment goes on in the same word. */
	if (len && (value[len - 1] == '/' || value[len - 1] == '='))
		c->directives |= FYAI_CMD_COMPLETE_NOSPACE;
	c->add(c->arg, value, description);
}

#define cand fyai_cmd_completion_add

void fyai_cmd_completion_directive(struct fyai_cmd_completion *c,
				   unsigned int directives)
{
	c->directives |= directives;
}

enum fyai_cmd_surface
fyai_cmd_completion_surface(const struct fyai_cmd_completion *c)
{
	return c->surface;
}

const char *fyai_cmd_completion_partial(const struct fyai_cmd_completion *c)
{
	return c->partial;
}

const char *const *
fyai_cmd_completion_given(const struct fyai_cmd_completion *c, size_t *countp)
{
	*countp = c->ngiven;
	return c->given;
}

fy_generic fyai_cmd_completion_def(const struct fyai_cmd_completion *c)
{
	return c->def;
}

static void complete_fail(struct fyai_cmd_completion *c)
{
	if (c->ops && c->ops->failed)
		c->ops->failed(c->user);
}

static const char *gstr(fy_generic *v)
{
	return fy_is_string(*v) ? fy_castp(v, "") : "";
}

static void complete_value(struct fyai_cmd_completion *r,
			   struct fyai_cmd_prop *cp, const char *prev_value)
{
	fy_generic en, v, kind, items;
	const char *k;

	en = fy_get(cp->p, "enum", fy_invalid);
	if (!fy_is_valid(en) && cp->array) {
		items = fy_get(cp->p, "items", fy_invalid);
		en = fy_get(items, "enum", fy_invalid);
	}
	fy_foreach(v, en)
		if (fy_is_string(v))
			cand(r, gstr(&v), NULL);
	kind = fy_get(cp->p, "x-fyai-complete", fy_invalid);
	k = gstr(&kind);
	if (*k && r->ops && r->ops->kind)
		r->ops->kind(r->user, r, k, prev_value);
}

static void complete_options(struct fyai_cmd_completion *r, struct fyai_cmd_prop *props,
			     int n, fy_generic given)
{
	fy_generic d;
	int i;

	for (i = 0; i < n; i++) {
		if (props[i].pos >= 0 || props[i].hidden)
			continue;
		if (!props[i].repeat &&
		    fy_is_valid(fy_get(given, props[i].name, fy_invalid)))
			continue;
		d = fy_get(props[i].p, "description", fy_invalid);
		cand(r, fy_sprintfa("--%s", props[i].lname), gstr(&d));
	}
	if (r->surface == FYAI_CMD_CLI)
		cand(r, "--output", "markdown, json, or yaml");
	cand(r, "--help", "show the help of the command");
}

/* A word that names a command, with the title of the command. Both are owned. */
struct cmd_word {
	char *name;
	char *title;
};

struct cmd_words {
	struct cmd_word *v;
	size_t n, cap;
};

static int cmd_words_push(struct cmd_words *ws, const char *name,
			  const char *title)
{
	struct cmd_word *v;
	size_t cap;

	if (ws->n == ws->cap) {
		cap = ws->cap ? ws->cap * 2 : 64;
		v = realloc(ws->v, cap * sizeof(*v));
		if (!v)
			return -1;
		ws->v = v;
		ws->cap = cap;
	}
	ws->v[ws->n].name = strdup(name);
	ws->v[ws->n].title = strdup(title);
	if (!ws->v[ws->n].name || !ws->v[ws->n].title) {
		free(ws->v[ws->n].name);
		free(ws->v[ws->n].title);
		return -1;
	}
	ws->n++;
	return 0;
}

/*
 * Collect the name of @def and its aliases. An alias is a word that names
 * the command, so it completes as one.
 */
static int cmd_words_add(struct cmd_words *ws, fy_generic def)
{
	fy_generic gname, gtitle;
	const char *alias;
	int rc;

	gname = fy_get(def, "command", fy_invalid);
	gtitle = fy_get(def, "title", fy_invalid);
	rc = cmd_words_push(ws, gstr(&gname), gstr(&gtitle));
	fy_foreach(alias, fy_get(def, "aliases", fy_invalid))
		rc |= cmd_words_push(ws, alias, gstr(&gtitle));
	return rc;
}

static int cmd_word_cmp(const void *a, const void *b)
{
	return strcmp(((const struct cmd_word *)a)->name,
		      ((const struct cmd_word *)b)->name);
}

/* Offer the collected words in order, and release them. */
static void cmd_words_emit(struct fyai_cmd_completion *r, struct cmd_words *ws)
{
	size_t i;

	qsort(ws->v, ws->n, sizeof(*ws->v), cmd_word_cmp);
	for (i = 0; i < ws->n; i++) {
		cand(r, ws->v[i].name, ws->v[i].title);
		free(ws->v[i].name);
		free(ws->v[i].title);
	}
	free(ws->v);
	memset(ws, 0, sizeof(*ws));
}

static void complete_subcommands(struct fyai_cmd_completion *r, fy_generic group,
				 fy_generic surfaces)
{
	struct cmd_words ws = { 0 };
	fy_generic sub, *subs;
	size_t n, i;

	subs = fyai_cmd_defs_sorted(fy_get(group, "commands", fy_invalid),
				    "command", &n);
	for (i = 0; i < n; i++) {
		sub = subs[i];
		if (!fyai_cmd_def_on(sub, surfaces, r->surface) ||
		    fy_get(sub, "hidden", false))
			continue;
		if (cmd_words_add(&ws, sub))
			complete_fail(r);
	}
	free(subs);
	cmd_words_emit(r, &ws);
}

/* The next positional argument of the innermost group on the path. */
static void complete_group_arg(struct fyai_cmd_completion *r, struct fyai_cmd_walk *w)
{
	struct fyai_cmd_prop props[FYAI_CMD_MAX_PROPS];
	int n, k;

	if (!fy_is_valid(w->last_group))
		return;
	n = fyai_cmd_props(w->last_group, r->surface, props,
			   ARRAY_SIZE(props));
	for (k = 0; k < n; k++)
		if (props[k].pos == w->last_group_pos)
			complete_value(r, &props[k], NULL);
}

/* Complete the arguments of the command @def after @i words. */
static void complete_args(struct fyai_cmd_completion *r, fy_generic def,
			  size_t nwords, const char *const *words, size_t i)
{
	struct fyai_cmd_prop props[FYAI_CMD_MAX_PROPS], *cp, *pending;
	fy_generic given;
	const char *w, *last_value;
	bool opts_done, neg;
	long long npos;
	size_t array_start;
	int n, k;

	n = fyai_cmd_props(def, r->surface, props, ARRAY_SIZE(props));
	if (n < 0)
		return;
	r->def = def;
	given = fy_map_empty;
	pending = NULL;
	opts_done = false;
	npos = 0;
	last_value = NULL;
	array_start = SIZE_MAX;
	for (; i + 1 < nwords; i++) {
		w = words[i];
		if (pending) {
			last_value = w;
			pending = NULL;
			continue;
		}
		if (!opts_done && !strcmp(w, "--")) {
			opts_done = true;
			continue;
		}
		if (!opts_done && w[0] == '-' && w[1]) {
			if (!strcmp(w, "--output") && r->surface == FYAI_CMD_CLI) {
				if (i + 2 == nwords) {
					cand(r, "markdown", NULL);
					cand(r, "json", NULL);
					cand(r, "yaml", NULL);
					return;
				}
				i++;
				continue;
			}
			cp = NULL;
			neg = false;
			for (k = 0; k < n; k++) {
				if (props[k].pos >= 0)
					continue;
				if ((w[1] == '-' && !strcmp(w + 2,
							    props[k].lname)) ||
				    (w[1] != '-' && !w[2] &&
				     w[1] == props[k].sname)) {
					cp = &props[k];
					break;
				}
			}
			if (!cp)
				continue;
			given = fy_assoc(r->gb, given, cp->name, fy_true);
			if (!cp->boolean && !strchr(w, '='))
				pending = cp;
			(void)neg;
			continue;
		}
		cp = fyai_cmd_prop_positional(props, n, npos);
		if (cp && (cp->rest))
			return;
		last_value = w;
		if (cp && !cp->array)
			npos++;
		else if (cp && array_start == SIZE_MAX)
			array_start = i;
	}
	if (pending) {
		complete_value(r, pending, last_value);
		return;
	}
	if (!opts_done && r->partial[0] == '-') {
		if (!strcmp(r->partial, "--output=") ||
		    !strncmp(r->partial, "--output=", 9))
			return;
		complete_options(r, props, n, given);
		return;
	}
	cp = fyai_cmd_prop_positional(props, n, npos);
	if (cp && cp->array && array_start != SIZE_MAX) {
		r->given = words + array_start;
		r->ngiven = nwords - 1 - array_start;
	}
	if (cp)
		complete_value(r, cp, last_value);
}

/* Skip the global options of a verb line; returns the index of the verb. */
static size_t complete_globals(struct fyai_cmd_completion *r, size_t nwords,
			       const char *const *words, bool *donep)
{
	struct fyai_cmd_prop props[FYAI_CMD_MAX_PROPS], *cp;
	fy_generic global;
	const char *w;
	size_t i;
	int n, k;

	*donep = false;
	global = fy_get(r->reg, "global", fy_invalid);
	n = fyai_cmd_props(global, FYAI_CMD_CLI, props, ARRAY_SIZE(props));
	if (n < 0)
		n = 0;
	for (i = 0; i + 1 < nwords && words[i][0] == '-'; i++) {
		w = words[i];
		cp = NULL;
		for (k = 0; k < n; k++)
			if ((w[1] == '-' && !strcmp(w + 2, props[k].lname)) ||
			    (w[1] != '-' && !w[2] && w[1] == props[k].sname))
				cp = &props[k];
		if (!cp || cp->boolean || strchr(w, '='))
			continue;
		if (i + 2 == nwords) {
			complete_value(r, cp, NULL);
			*donep = true;
			return i;
		}
		i++;
	}
	if (i + 1 == nwords && r->partial[0] == '-') {
		complete_options(r, props, n, fy_map_empty);
		*donep = true;
	}
	return i;
}

unsigned int fyai_cmd_complete_words(fy_generic reg,
				     const struct fyai_cmd_complete_ops *ops,
				     void *user,
				     enum fyai_cmd_surface surface,
			       size_t nwords, const char *const *words,
			       fyai_cmd_candidate_fn add, void *arg)
{
	struct fy_generic_builder_cfg cfg = {
		.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED,
	};
	struct fyai_cmd_completion r;
	struct fyai_cmd_walk w;
	struct cmd_words ws = { 0 };
	fy_generic def, *defs;
	size_t start, nd, d;
	bool done;

	if (!nwords || !fy_is_valid(reg))
		return 0;
	memset(&r, 0, sizeof(r));
	r.reg = reg;
	r.ops = ops;
	r.user = user;
	r.def = fy_invalid;
	r.surface = surface;
	r.partial = words[nwords - 1];
	r.plen = strlen(r.partial);
	r.add = add;
	r.arg = arg;
	r.gb = fy_generic_builder_create(&cfg);
	if (!r.gb)
		return 0;

	start = 0;
	if (surface == FYAI_CMD_CLI) {
		start = complete_globals(&r, nwords, words, &done);
		if (done)
			goto out;
	}
	if (start + 1 == nwords) {
		defs = fyai_cmd_defs_sorted(fy_get(reg, "commands",
						   fy_invalid), "command", &nd);
		for (d = 0; d < nd; d++) {
			def = defs[d];
			if (!fyai_cmd_def_on(def, fy_invalid, surface) ||
			    fy_get(def, "hidden", false))
				continue;
			if (cmd_words_add(&ws, def))
				complete_fail(&r);
		}
		free(defs);
		cmd_words_emit(&r, &ws);
		/* The caller can have more words that a session line starts with. */
		if (surface == FYAI_CMD_SESSION && ops && ops->commands)
			ops->commands(user, &r);
		goto out;
	}
	if (fyai_cmd_walk(reg, surface, nwords - start, words + start,
			  nwords - start - 1, &w))
		goto out;
	/* A group with no default: its subcommands. */
	if (fy_is_valid(fy_get(w.def, "commands", fy_invalid))) {
		if (start + w.consumed + 1 == nwords) {
			complete_subcommands(&r, w.def, w.surfaces);
			complete_group_arg(&r, &w);
		}
		goto out;
	}
	/* A word that a default took can still name a subcommand. */
	if (fy_is_valid(w.group) && start + w.consumed + 1 == nwords &&
	    r.partial[0] != '-') {
		complete_subcommands(&r, w.group, w.group_surfaces);
		complete_group_arg(&r, &w);
	}
	complete_args(&r, w.def, nwords - start, words + start, w.consumed);
out:
	fy_generic_builder_destroy(r.gb);
	return r.directives;
}

/* ---- the session ------------------------------------------------------------ */

struct session_cands {
	const char *line;
	size_t keep;			/* bytes of the line before the word */
	fyai_cmd_candidate_fn add;
	void *arg;
};

static void session_cand(void *arg, const char *value, const char *desc)
{
	struct session_cands *sc = arg;
	size_t len = strlen(value);
	bool more = len && (value[len - 1] == '/' || value[len - 1] == '=');

	/*
	 * A taken candidate ends the word, so the next one can follow at once. A
	 * path segment or an assignment goes on in the same word.
	 */
	sc->add(sc->arg, fy_sprintfa("%.*s%s%s", (int)sc->keep, sc->line, value,
				     more ? "" : " "), desc);
}

void fyai_cmd_complete_line(fy_generic reg,
			    const struct fyai_cmd_complete_ops *ops, void *user,
			    const char *buf, fyai_cmd_candidate_fn add,
			    void *arg)
{
	struct session_cands sc;
	char **words;
	size_t *offs;
	int n;

	if (!buf || buf[0] != '/')
		return;
	n = fyai_cmd_split(buf + 1, true, &words, &offs);
	if (n <= 0) {
		fyai_cmd_split_free(words, n, offs);
		return;
	}
	sc.line = buf;
	sc.keep = 1 + offs[n - 1];
	sc.add = add;
	sc.arg = arg;
	(void)fyai_cmd_complete_words(reg, ops, user, FYAI_CMD_SESSION,
				      (size_t)n, (const char *const *)words,
				      session_cand, &sc);
	fyai_cmd_split_free(words, n, offs);
}

void fyai_cmd_complete_help_topics(fy_generic reg,
				   const char *const *path, size_t npath,
				   const char *partial,
				   fyai_cmd_candidate_fn add, void *arg)
{
	fy_generic level, def, found, topic, name, title, *defs;
	size_t len = strlen(partial);
	size_t i, nd, d;

	/* A command path descends into the commands of each group it names. */
	level = reg;
	for (i = 0; i < npath; i++) {
		found = fy_invalid;
		fy_foreach(def, fy_get(level, "commands", fy_invalid)) {
			name = fy_get(def, "command", fy_invalid);
			if (!strcmp(gstr(&name), path[i])) {
				found = def;
				break;
			}
		}
		/* A topic, or a command without subcommands, ends the path. */
		if (!fy_is_valid(found))
			return;
		level = found;
	}
	defs = fyai_cmd_defs_sorted(fy_get(level, "commands", fy_invalid),
				    "command", &nd);
	for (d = 0; d < nd; d++) {
		def = defs[d];
		if (fy_get(def, "hidden", false))
			continue;
		name = fy_get(def, "command", fy_invalid);
		title = fy_get(def, "title", fy_invalid);
		if (!strncmp(gstr(&name), partial, len))
			add(arg, gstr(&name), gstr(&title));
	}
	free(defs);
	/* A topic stands alone: it is not a step of a command path. */
	if (npath)
		return;
	defs = fyai_cmd_defs_sorted(fy_get(reg, "topics", fy_invalid),
				    "topic", &nd);
	for (d = 0; d < nd; d++) {
		topic = defs[d];
		name = fy_get(topic, "topic", fy_invalid);
		title = fy_get(topic, "title", fy_invalid);
		if (!strncmp(gstr(&name), partial, len))
			add(arg, gstr(&name), gstr(&title));
	}
	free(defs);
}
