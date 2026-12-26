/*
 * fyai_cmddef.c - the command definitions: lookup, walk and arguments
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <libfyaml.h>
#include <libfyaml/libfyaml-util.h>

#include "fyai_cmdline.h"

/* ---- definitions ---------------------------------------------------------- */

const char *fyai_cmd_surface_name(enum fyai_cmd_surface surface)
{
	return surface == FYAI_CMD_SESSION ? "session" : "cli";
}

struct def_sort {
	const char *key;
	fy_generic def;
	size_t order;
};

static int defs_cmp(const void *a, const void *b)
{
	const struct def_sort *sa = a, *sb = b;
	int rc;

	rc = strcmp(sa->key, sb->key);
	if (rc)
		return rc;
	return sa->order < sb->order ? -1 : sa->order > sb->order;
}

fy_generic *fyai_cmd_defs_sorted(fy_generic list, const char *key, size_t *np)
{
	struct def_sort *tmp = NULL;
	fy_generic item, v, *arr = NULL;
	const char *s;
	size_t n = 0, i = 0;

	fy_foreach(item, list)
		n++;
	tmp = malloc((n ? n : 1) * sizeof(*tmp));
	arr = malloc((n ? n : 1) * sizeof(*arr));
	if (!tmp || !arr)
		goto err_out;
	fy_foreach(item, list) {
		arr[i] = item;
		v = fy_get(arr[i], key, fy_invalid);
		/* A short string is in the value: keep a pointer that lasts. */
		s = fy_is_string(v) ? fy_sprintfa("%s", fy_castp(&v, "")) : "";
		tmp[i].key = s;
		tmp[i].def = arr[i];
		tmp[i].order = i;
		i++;
	}
	qsort(tmp, n, sizeof(*tmp), defs_cmp);
	for (i = 0; i < n; i++)
		arr[i] = tmp[i].def;
	free(tmp);
	*np = n;
	return arr;
err_out:
	free(tmp);
	free(arr);
	*np = 0;
	return NULL;
}

bool fyai_cmd_def_on(fy_generic def, fy_generic inherited,
		     enum fyai_cmd_surface surface)
{
	fy_generic surfaces;

	surfaces = fy_get(def, "surfaces", fy_invalid);
	if (!fy_is_valid(surfaces))
		surfaces = inherited;
	if (!fy_is_valid(surfaces))
		return true;
	return fyai_cmd_seq_has(surfaces, fyai_cmd_surface_name(surface));
}

bool fyai_cmd_seq_has(fy_generic seq, const char *word)
{
	fy_generic item;

	fy_foreach(item, seq)
		if (fy_equal(item, word))
			return true;
	return false;
}

fy_generic fyai_cmd_def_surfaces(fy_generic def, fy_generic inherited)
{
	fy_generic surfaces;

	surfaces = fy_get(def, "surfaces", fy_invalid);
	return fy_is_valid(surfaces) ? surfaces : inherited;
}

bool fyai_cmd_def_names(fy_generic def, const char *word)
{
	fy_generic name, alias;

	name = fy_get(def, "command", fy_invalid);
	if (fy_equal(name, word))
		return true;
	fy_foreach(alias, fy_get(def, "aliases", fy_invalid))
		if (fy_equal(alias, word))
			return true;
	return false;
}

static bool def_name_has_prefix(fy_generic def, const char *word, size_t len)
{
	fy_generic name;
	const char *s;

	name = fy_get(def, "command", fy_invalid);
	s = fy_castp(&name, "");
	return !strncmp(s, word, len);
}

/*
 * The command of the list @defs that @word names on @surface. The session
 * also takes a unique prefix of a name. *@hitsp receives the number of
 * prefix matches when there is no exact match.
 */
fy_generic fyai_cmd_def_find(fy_generic defs, fy_generic inherited,
			     const char *word, size_t len,
			     enum fyai_cmd_surface surface, size_t *hitsp)
{
	fy_generic def, found;
	char *exact;
	size_t hits;

	if (hitsp)
		*hitsp = 0;
	exact = alloca(len + 1);
	memcpy(exact, word, len);
	exact[len] = '\0';
	fy_foreach(def, defs) {
		if (!fyai_cmd_def_on(def, inherited, surface))
			continue;
		if (fyai_cmd_def_names(def, exact))
			return def;
	}
	if (surface != FYAI_CMD_SESSION || !len)
		return fy_invalid;
	hits = 0;
	found = fy_invalid;
	fy_foreach(def, defs) {
		if (!fyai_cmd_def_on(def, inherited, surface) ||
		    fy_get(def, "hidden", false))
			continue;
		if (def_name_has_prefix(def, word, len)) {
			found = def;
			hits++;
		}
	}
	if (hitsp)
		*hitsp = hits;
	return hits == 1 ? found : fy_invalid;
}

/* The subcommand name that @key ("default" or "fallback") selects. */
static fy_generic def_default(fy_generic group, const char *key,
			      enum fyai_cmd_surface surface)
{
	fy_generic d;

	d = fy_get(group, key, fy_invalid);
	if (fy_is_mapping(d))
		d = fy_get(d, fyai_cmd_surface_name(surface), fy_invalid);
	return fy_is_string(d) ? d : fy_invalid;
}

static fy_generic def_sub_named(fy_generic group, fy_generic inherited,
				fy_generic name, enum fyai_cmd_surface surface)
{
	const char *s;

	s = fy_castp(&name, "");
	return fyai_cmd_def_find(fy_get(group, "commands", fy_invalid),
				 inherited, s, strlen(s), surface, NULL);
}

static bool word_is_help(const char *w)
{
	return !strcmp(w, "--help") || !strcmp(w, "-h");
}

int fyai_cmd_walk(fy_generic reg, enum fyai_cmd_surface surface, size_t nwords,
		  const char *const *words, size_t limit,
		  struct fyai_cmd_walk *w)
{
	struct fyai_cmd_prop props[FYAI_CMD_MAX_PROPS], *cp;
	fy_generic def, sub, dflt, name_v;
	const char *name;
	long long gpos;
	size_t i, len, plen = 0;
	char *pbuf = NULL;
	FILE *pf;
	int np, k;

	memset(w, 0, sizeof(*w));
	w->def = fy_invalid;
	w->surfaces = fy_invalid;
	w->group = fy_invalid;
	w->group_surfaces = fy_invalid;
	w->last_group = fy_invalid;
	if (!nwords || !fy_is_valid(reg))
		return -1;
	def = fyai_cmd_def_find(fy_get(reg, "commands", fy_invalid),
				fy_invalid, words[0], strlen(words[0]),
				surface, NULL);
	if (!fy_is_valid(def))
		return -1;
	w->surfaces = fyai_cmd_def_surfaces(def, fy_invalid);
	name_v = fy_get(def, "command", fy_invalid);
	name = fy_castp(&name_v, "");
	pf = open_memstream(&pbuf, &plen);
	if (!pf)
		return -1;
	fputs(name, pf);
	gpos = 0;
	for (i = 1; fy_is_valid(fy_get(def, "commands", fy_invalid)); ) {
		if (!fy_equal(w->last_group, def) &&
		    w->ngroups < ARRAY_SIZE(w->groups))
			w->groups[w->ngroups++] = def;
		w->last_group = def;
		w->last_group_pos = gpos;
		if (i < limit && !word_is_help(words[i])) {
			len = strlen(words[i]);
			sub = fyai_cmd_def_find(fy_get(def, "commands",
						       fy_invalid),
						w->surfaces, words[i], len,
						surface, NULL);
			cp = NULL;
			if (!fy_is_valid(sub) && words[i][0] != '-' &&
			    w->ngargs < ARRAY_SIZE(w->gargs)) {
				np = fyai_cmd_props(def, surface, props,
						    ARRAY_SIZE(props));
				for (k = 0; k < np; k++)
					if (props[k].pos == gpos)
						cp = &props[k];
			}
			if (cp) {
				w->gargs[w->ngargs].group = def;
				w->gargs[w->ngargs].name = cp->name;
				w->gargs[w->ngargs].word = words[i];
				w->ngargs++;
				gpos++;
				i++;
				continue;
			}
			if (fy_is_valid(sub)) {
				gpos = 0;
				def = sub;
				w->surfaces = fyai_cmd_def_surfaces(def,
							w->surfaces);
				name_v = fy_get(def, "command", fy_invalid);
				name = fy_castp(&name_v, "");
				fprintf(pf, " %s", name);
				i++;
				continue;
			}
		}
		/* No subcommand word: the default, else the fallback. */
		if (i < limit && word_is_help(words[i]))
			break;
		dflt = i >= limit || words[i][0] == '-' ?
		       def_default(def, "default", surface) :
		       def_default(def, "fallback", surface);
		if (!fy_is_valid(dflt))
			break;
		sub = def_sub_named(def, w->surfaces, dflt, surface);
		if (!fy_is_valid(sub))
			break;
		w->group = def;
		w->group_surfaces = w->surfaces;
		gpos = 0;
		def = sub;
		w->surfaces = fyai_cmd_def_surfaces(def, w->surfaces);
		name_v = fy_get(def, "command", fy_invalid);
		name = fy_castp(&name_v, "");
		fprintf(pf, " %s", name);
	}
	fclose(pf);
	if (plen >= sizeof(w->path))
		plen = sizeof(w->path) - 1;
	memcpy(w->path, pbuf, plen);
	w->path[plen] = '\0';
	free(pbuf);
	w->def = def;
	w->consumed = i;
	return 0;
}

/* ---- properties ----------------------------------------------------------- */

int fyai_cmd_props(fy_generic def, enum fyai_cmd_surface surface,
		   struct fyai_cmd_prop *props, size_t max)
{
	fy_generic map, p, v;
	const char *name;
	struct fyai_cmd_prop *cp;
	size_t n;

	map = fy_get(fy_get(def, "arguments", fy_invalid), "properties",
		     fy_invalid);
	n = 0;
	fy_foreach_key_value(name, p, map) {
		v = fy_get(p, "x-fyai-surfaces", fy_invalid);
		if (fy_is_valid(v) &&
		    !fyai_cmd_seq_has(v, fyai_cmd_surface_name(surface)))
			continue;
		if (n >= max)
			return -1;
		cp = &props[n++];
		memset(cp, 0, sizeof(*cp));
		cp->name = name;
		cp->p = p;
		cp->pos = fy_get(p, "x-fyai-positional", -1LL);
		cp->rest = fy_get(p, "x-fyai-rest", false);
		cp->repeat = fy_get(p, "x-fyai-repeat", false);
		cp->negate = fy_get(p, "x-fyai-negate", false);
		cp->hidden = fy_get(p, "x-fyai-hidden", false);
		v = fy_get(p, "type", fy_invalid);
		cp->boolean = fy_equal(v, "boolean");
		cp->array = fy_equal(v, "array");
		v = fy_get(p, "x-fyai-long", fy_invalid);
		if (fy_is_string(v))
			snprintf(cp->lname, sizeof(cp->lname), "%s",
				 fy_castp(&v, ""));
		else
			fyai_cmd_long_name(name, cp->lname, sizeof(cp->lname));
		v = fy_get(p, "x-fyai-short", fy_invalid);
		cp->sname = *fy_castp(&v, "");
		v = fy_get(p, "x-fyai-meta", fy_invalid);
		snprintf(cp->meta, sizeof(cp->meta), "%s",
			 fy_is_string(v) ? fy_castp(&v, "") : "VALUE");
	}
	return (int)n;
}

void fyai_cmd_long_name(const char *name, char *buf, size_t size)
{
	size_t i;

	for (i = 0; name[i] && i + 1 < size; i++)
		buf[i] = name[i] == '_' ? '-' : name[i];
	buf[i] = '\0';
}

struct fyai_cmd_prop *fyai_cmd_prop_positional(struct fyai_cmd_prop *props,
					       int n, long long pos)
{
	int i;

	for (i = 0; i < n; i++)
		if (props[i].pos == pos)
			return &props[i];
	/* A variadic last positional takes every later word. */
	for (i = 0; i < n; i++)
		if (props[i].pos >= 0 && props[i].pos < pos &&
		    (props[i].array || props[i].rest))
			return &props[i];
	return NULL;
}
