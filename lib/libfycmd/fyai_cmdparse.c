/*
 * fyai_cmdparse.c - the parser of a command line
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <ctype.h>
#include <errno.h>
#include <regex.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <libfyaml.h>
#include <libfyaml/libfyaml-util.h>

#include "libfydiag.h"
#include "fyai_buf.h"
#include "fyai_cmdline.h"
#include "fyai_utf8.h"

#define FYAI_MODULE FYAIEM_UNKNOWN

struct fyai_cmd_parse_state {
	struct fyai_diag *diag;
	struct fy_generic_builder *gb;
	enum fyai_cmd_surface surface;
	size_t nwords;
	const char *const *words;
	const char *line;	/* the session line, for a rest argument */
	const size_t *offs;
	struct fyai_cmd_parsed *out;
	fy_generic args;
};

static struct fyai_cmd_prop *prop_long(struct fyai_cmd_prop *props, int n,
				       const char *name, size_t len,
				       bool *negated)
{
	int i;

	*negated = false;
	for (i = 0; i < n; i++) {
		if (props[i].pos >= 0)
			continue;
		if (strlen(props[i].lname) == len &&
		    !strncmp(props[i].lname, name, len))
			return &props[i];
	}
	if (len > 3 && !strncmp(name, "no-", 3))
		for (i = 0; i < n; i++)
			if (props[i].pos < 0 && props[i].negate &&
			    strlen(props[i].lname) == len - 3 &&
			    !strncmp(props[i].lname, name + 3, len - 3)) {
				*negated = true;
				return &props[i];
			}
	return NULL;
}

static struct fyai_cmd_prop *prop_short(struct fyai_cmd_prop *props, int n,
					char c)
{
	int i;

	for (i = 0; i < n; i++)
		if (props[i].pos < 0 && props[i].sname == c)
			return &props[i];
	return NULL;
}

static const char *const bool_words[] = {
	"true", "false", "on", "off", "yes", "no", "1", "0", NULL,
};

static bool word_is_help(const char *w)
{
	return !strcmp(w, "--help") || !strcmp(w, "-h");
}

/* The index of @v in the list @words, which NULL ends, or -1. */
static int word_index(const char *v, const char *const *words)
{
	int i;

	for (i = 0; words[i]; i++)
		if (!strcmp(v, words[i]))
			return i;
	return -1;
}

/* The value of @text for the item type of @cp. */
static int prop_value(struct fy_generic_builder *gb, struct fyai_cmd_prop *cp,
		      const char *text, fy_generic *out)
{
	fy_generic type;
	long long ll;
	double d;
	char *end;

	type = cp->array ? fy_get(fy_get(cp->p, "items", fy_invalid), "type",
				  fy_invalid) :
			   fy_get(cp->p, "type", fy_invalid);
	if (fy_equal(type, "integer")) {
		errno = 0;
		ll = strtoll(text, &end, 0);
		if (errno || !*text || *end)
			return -1;
		*out = fy_value(gb, ll);
	} else if (fy_equal(type, "number")) {
		errno = 0;
		d = strtod(text, &end);
		if (errno || !*text || *end)
			return -1;
		*out = fy_value(gb, d);
	} else if (fy_equal(type, "boolean")) {
		ll = word_index(text, bool_words);
		if (ll < 0)
			return -1;
		*out = ll & 1 ? fy_false : fy_true;
	} else {
		*out = fy_value(gb, text);
	}
	return fy_is_valid(*out) ? 0 : -1;
}

/* ---- parser ---------------------------------------------------------------- */

/* Report @fmt for the command at @path, with its usage, in one diagnostic. */
static void parse_error(struct fyai_diag *diag, fy_generic def, const char *path,
			enum fyai_cmd_surface surface, const char *fmt, ...)
	__attribute__((format(printf, 5, 6)));

static void parse_error(struct fyai_diag *diag, fy_generic def, const char *path,
			enum fyai_cmd_surface surface, const char *fmt, ...)
{
	char msg[512];
	char *usage;
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(msg, sizeof(msg), fmt, ap);
	va_end(ap);
	usage = fy_is_valid(def) ? fyai_cmd_usage(def, path, surface) : NULL;
	if (usage)
		fyai_diag_type(diag, FYAIET_ERROR, "%s: %s; usage: %s",
			       path, msg, usage);
	else
		fyai_diag_type(diag, FYAIET_ERROR, "%s: %s", path, msg);
	free(usage);
}

/*
 * Add a problem to @msg. The problems of one command line are joined as the
 * schema validator joins them.
 */
static void arg_problem(char *msg, size_t size, const char *fmt, ...)
	__attribute__((format(printf, 3, 4)));

static void arg_problem(char *msg, size_t size, const char *fmt, ...)
{
	size_t len = strlen(msg);
	va_list ap;

	if (len >= size - 1)
		return;
	if (len) {
		snprintf(msg + len, size - len, "; ");
		len = strlen(msg);
	}
	va_start(ap, fmt);
	vsnprintf(msg + len, size - len, fmt, ap);
	va_end(ap);
}

/*
 * Check one value of the property @p. The scanner converted the type already.
 * This covers the keywords that the definitions can use: enum, minLength,
 * pattern, minimum and maximum. The schema of data/command.schema.yaml allows
 * no other.
 */
static void arg_check_value(fy_generic p, fy_generic v, const char *name,
			    char *msg, size_t size)
{
	fy_generic e, item, limit;
	const char *s, *pattern;
	long long min;
	regex_t re;
	bool found = false;
	double d;
	int rc;

	e = fy_get(p, "enum", fy_invalid);
	if (fy_is_sequence(e)) {
		fy_foreach(item, e)
			found = found || fy_equal(item, v);
		if (!found)
			arg_problem(msg, size, "%s: not in enum", name);
	}
	if (fy_is_string(v)) {
		s = fy_castp(&v, "");
		limit = fy_get(p, "minLength", fy_invalid);
		min = fy_number(limit, 0LL);
		if (fy_is_valid(limit) && (long long)fyai_utf8_length(s) < min)
			arg_problem(msg, size,
				    "%s: string length %zu < minLength %lld",
				    name, fyai_utf8_length(s), min);
		limit = fy_get(p, "pattern", fy_invalid);
		if (fy_is_string(limit)) {
			pattern = fy_castp(&limit, "");
			rc = regcomp(&re, pattern, REG_EXTENDED | REG_NOSUB);
			if (rc) {
				arg_problem(msg, size, "%s: invalid pattern '%s'",
					    name, pattern);
			} else {
				rc = regexec(&re, s, 0, NULL, 0);
				regfree(&re);
				if (rc == REG_NOMATCH)
					arg_problem(msg, size,
						    "%s: does not match pattern '%s'",
						    name, pattern);
			}
		}
	} else if (fy_is_int(v) || fy_is_float(v)) {
		limit = fy_get(p, "minimum", fy_invalid);
		d = fy_number(v, 0.0);
		if (fy_is_valid(limit) && d < fy_number(limit, 0.0))
			arg_problem(msg, size, "%s: %g < minimum %g", name, d,
				    fy_number(limit, 0.0));
		limit = fy_get(p, "maximum", fy_invalid);
		if (fy_is_valid(limit) && d > fy_number(limit, 0.0))
			arg_problem(msg, size, "%s: %g > maximum %g", name, d,
				    fy_number(limit, 0.0));
	}
}

/*
 * Check the arguments that the scanner built against the keywords of the
 * properties. The scanner has rejected an unknown option, a wrong type and a
 * missing argument, so no full schema validation follows. The message is empty
 * when the arguments are right.
 */
static void args_check(const struct fyai_cmd_prop *props, int n, fy_generic args,
		       char *msg, size_t size)
{
	fy_generic v, item, limit;
	long long min;
	int k;

	msg[0] = '\0';
	for (k = 0; k < n; k++) {
		v = fy_get(args, props[k].name, fy_invalid);
		if (!fy_is_valid(v))
			continue;
		if (!props[k].array) {
			arg_check_value(props[k].p, v, props[k].name, msg, size);
			continue;
		}
		limit = fy_get(props[k].p, "minItems", fy_invalid);
		min = fy_number(limit, 0LL);
		if (fy_is_valid(limit) && (long long)fy_len(v) < min)
			arg_problem(msg, size,
				    "%s: array length %zu < minItems %lld",
				    props[k].name, (size_t)fy_len(v), min);
		fy_foreach(item, v)
			arg_check_value(fy_get(props[k].p, "items", fy_invalid),
					item, props[k].name, msg, size);
	}
}

static int parse_set(struct fyai_cmd_parse_state *st, struct fyai_cmd_prop *cp,
		     fy_generic value)
{
	fy_generic cur;

	cur = fy_get(st->args, cp->name, fy_invalid);
	if (cp->array) {
		if (!fy_is_valid(cur))
			cur = fy_seq_empty;
		value = fy_append(st->gb, cur, value);
	} else if (fy_is_valid(cur)) {
		return -1;
	}
	st->args = fy_assoc(st->gb, st->args, cp->name, value);
	return fy_is_valid(st->args) ? 0 : -1;
}

static int parse_format(const char *s, enum fyai_cmd_format *fmtp)
{
	if (!strcmp(s, "markdown"))
		*fmtp = FYAI_CMD_OUT_MARKDOWN;
	else if (!strcmp(s, "json"))
		*fmtp = FYAI_CMD_OUT_JSON;
	else if (!strcmp(s, "yaml"))
		*fmtp = FYAI_CMD_OUT_YAML;
	else
		return -1;
	return 0;
}

/* The text of the rest of a line that starts at word @i. */
static const char *parse_rest(struct fyai_cmd_parse_state *st, size_t i)
{
	struct fyai_buf buf = { 0 };
	const char *text;
	size_t len;

	if (st->line) {
		text = st->line + st->offs[i];
		len = strlen(text);
		while (len && isspace((unsigned char)text[len - 1]))
			len--;
		return fy_gb_intern_string(st->gb,
					   fy_sprintfa("%.*s", (int)len, text));
	}
	for (; i < st->nwords; i++) {
		if (buf.len && fyai_buf_append(&buf, " "))
			break;
		if (fyai_buf_append(&buf, st->words[i]))
			break;
	}
	text = fy_gb_intern_string(st->gb, buf.data ? buf.data : "");
	free(buf.data);
	return text;
}

static int parse_args(struct fyai_cmd_parse_state *st, size_t i)
{
	struct fyai_cmd_prop props[FYAI_CMD_MAX_PROPS], *cp;
	fy_generic value, dflt, req;
	const char *w, *eq, *text;
	char problems[512];
	bool opts_done, negated;
	long long npos;
	size_t len, j;
	int n, k;

	n = fyai_cmd_props(st->out->def, st->surface, props,
			   ARRAY_SIZE(props));
	if (n < 0) {
		parse_error(st->diag, st->out->def, st->out->path, st->surface,
			    "too many arguments are defined");
		return -1;
	}
	opts_done = false;
	npos = 0;
	for (; i < st->nwords; i++) {
		w = st->words[i];
		cp = fyai_cmd_prop_positional(props, n, npos);
		/*
		 * An array that follows another positional forwards every word. One
		 * that stands first leaves a leading option to the parser; "--"
		 * starts the command.
		 */
		if (cp && cp->rest && cp->array &&
		    (npos || opts_done || w[0] != '-' || !strcmp(w, "--"))) {
			if (!strcmp(w, "--"))
				i++;
			for (j = i; j < st->nwords; j++) {
				if (prop_value(st->gb, cp, st->words[j], &value) ||
				    parse_set(st, cp, value))
					return -1;
			}
			break;
		}
		if (!opts_done && !strcmp(w, "--")) {
			opts_done = true;
			continue;
		}
		if (!opts_done && word_is_help(w)) {
			st->out->help = true;
			continue;
		}
		if (!opts_done && w[0] == '-' && w[1] == '-') {
			eq = strchr(w + 2, '=');
			len = eq ? (size_t)(eq - (w + 2)) : strlen(w + 2);
			if (st->surface == FYAI_CMD_CLI && len == 6 &&
			    !strncmp(w + 2, "output", 6)) {
				text = eq ? eq + 1 :
				       i + 1 < st->nwords ? st->words[++i] : NULL;
				if (!text || parse_format(text,
							  &st->out->format)) {
					parse_error(st->diag, st->out->def,
						    st->out->path, st->surface,
						    "--output takes markdown, "
						    "json, or yaml");
					return -1;
				}
				continue;
			}
			cp = prop_long(props, n, w + 2, len, &negated);
			if (!cp) {
				parse_error(st->diag, st->out->def,
					    st->out->path, st->surface,
					    "unknown option '%.*s'",
					    (int)(len + 2), w);
				return -1;
			}
			if (cp->boolean && !eq) {
				value = negated ? fy_false : fy_true;
			} else {
				text = eq ? eq + 1 :
				       i + 1 < st->nwords ? st->words[++i] : NULL;
				if (!text) {
					parse_error(st->diag, st->out->def,
						    st->out->path, st->surface,
						    "--%s needs a value",
						    cp->lname);
					return -1;
				}
				if (prop_value(st->gb, cp, text, &value)) {
					parse_error(st->diag, st->out->def,
						    st->out->path, st->surface,
						    "--%s: invalid value '%s'",
						    cp->lname, text);
					return -1;
				}
			}
			if (parse_set(st, cp, value)) {
				parse_error(st->diag, st->out->def,
					    st->out->path, st->surface,
					    "--%s is given more than once",
					    cp->lname);
				return -1;
			}
			continue;
		}
		if (!opts_done && w[0] == '-' && w[1]) {
			for (j = 1; w[j]; j++) {
				cp = prop_short(props, n, w[j]);
				if (!cp) {
					parse_error(st->diag, st->out->def,
						    st->out->path, st->surface,
						    "unknown option '-%c'",
						    w[j]);
					return -1;
				}
				if (cp->boolean) {
					value = fy_true;
				} else {
					text = w[j + 1] ? w + j + 1 :
					       i + 1 < st->nwords ?
					       st->words[++i] : NULL;
					if (!text || prop_value(st->gb, cp,
								text,
								&value)) {
						parse_error(st->diag,
							    st->out->def,
							    st->out->path,
							    st->surface,
							    "-%c needs a value",
							    cp->sname);
						return -1;
					}
				}
				if (parse_set(st, cp, value)) {
					parse_error(st->diag, st->out->def,
						    st->out->path, st->surface,
						    "-%c is given more than "
						    "once", cp->sname);
					return -1;
				}
				if (!cp->boolean)
					break;
			}
			continue;
		}
		cp = fyai_cmd_prop_positional(props, n, npos);
		if (!cp) {
			parse_error(st->diag, st->out->def, st->out->path,
				    st->surface, "unexpected argument '%s'", w);
			return -1;
		}
		if (cp->rest) {
			value = fy_value(st->gb, parse_rest(st, i));
			if (parse_set(st, cp, value))
				return -1;
			break;
		}
		if (prop_value(st->gb, cp, w, &value)) {
			parse_error(st->diag, st->out->def, st->out->path,
				    st->surface, "%s: invalid value '%s'",
				    cp->meta, w);
			return -1;
		}
		if (parse_set(st, cp, value))
			return -1;
		if (!cp->array)
			npos++;
	}
	if (st->out->help)
		return 0;

	for (k = 0; k < n; k++) {
		dflt = fy_get(props[k].p, "default", fy_invalid);
		if (fy_is_valid(dflt) &&
		    !fy_is_valid(fy_get(st->args, props[k].name, fy_invalid)))
			st->args = fy_assoc(st->gb, st->args, props[k].name,
					    dflt);
	}
	/* A missing argument is named as the command line spells it. */
	fy_foreach(req, fy_get(fy_get(st->out->def, "arguments", fy_invalid),
			       "required", fy_invalid)) {
		for (k = 0; k < n; k++)
			if (fy_equal(req, props[k].name))
				break;
		if (k == n || fy_is_valid(fy_get(st->args, props[k].name,
						 fy_invalid)))
			continue;
		if (props[k].pos >= 0)
			parse_error(st->diag, st->out->def, st->out->path,
				    st->surface, "%s is required",
				    props[k].meta);
		else
			parse_error(st->diag, st->out->def, st->out->path,
				    st->surface, "--%s is required",
				    props[k].lname);
		return -1;
	}
	args_check(props, n, st->args, problems, sizeof(problems));
	if (*problems) {
		parse_error(st->diag, st->out->def, st->out->path, st->surface,
			    "%s", problems);
		return -1;
	}
	st->out->args = st->args;
	return 0;
}

/*
 * Merge the arguments of the groups on the path into the arguments of the
 * command, each group checked against its own schema.
 */
static int parse_group_args(struct fyai_cmd_parse_state *st,
			    struct fyai_cmd_walk *w)
{
	struct fyai_cmd_prop props[FYAI_CMD_MAX_PROPS];
	fy_generic group, gargs, value, dflt, schema;
	char problems[512];
	size_t g, j;
	int n, k;

	for (g = 0; g < w->ngroups; g++) {
		group = w->groups[g];
		schema = fy_get(group, "arguments", fy_invalid);
		if (!fy_is_valid(schema))
			continue;
		n = fyai_cmd_props(group, st->surface, props,
				   ARRAY_SIZE(props));
		gargs = fy_map_empty;
		for (j = 0; j < w->ngargs; j++) {
			if (!fy_equal(w->gargs[j].group, group))
				continue;
			for (k = 0; k < n; k++)
				if (!strcmp(props[k].name, w->gargs[j].name))
					break;
			if (k == n || prop_value(st->gb, &props[k],
						 w->gargs[j].word, &value)) {
				parse_error(st->diag, st->out->def,
					    st->out->path, st->surface,
					    "invalid value '%s'",
					    w->gargs[j].word);
				return -1;
			}
			gargs = fy_assoc(st->gb, gargs, w->gargs[j].name,
					 value);
		}
		for (k = 0; k < n; k++) {
			dflt = fy_get(props[k].p, "default", fy_invalid);
			if (fy_is_valid(dflt) &&
			    !fy_is_valid(fy_get(gargs, props[k].name,
						fy_invalid)))
				gargs = fy_assoc(st->gb, gargs, props[k].name,
						 dflt);
		}
		args_check(props, n, gargs, problems, sizeof(problems));
		if (*problems) {
			parse_error(st->diag, st->out->def, st->out->path,
				    st->surface, "%s", problems);
			return -1;
		}
		st->out->args = fy_merge(st->gb, st->out->args, gargs);
		if (!fy_is_valid(st->out->args)) {
			parse_error(st->diag, st->out->def, st->out->path,
				    st->surface, "cannot store the arguments");
			return -1;
		}
	}
	return 0;
}

int fyai_cmd_parse(fy_generic reg, struct fyai_diag *diag,
		   struct fy_generic_builder *gb,
		   enum fyai_cmd_surface surface, size_t nwords,
		   const char *const *words, const char *line,
		   const size_t *offs, struct fyai_cmd_parsed *out)
{
	struct fyai_cmd_parse_state st;
	struct fyai_cmd_walk w;
	const char *top;
	size_t i;

	memset(out, 0, sizeof(*out));
	out->def = fy_invalid;
	out->args = fy_map_empty;
	top = nwords ? words[0] : "";
	if (fyai_cmd_walk(reg, surface, nwords, words, nwords, &w)) {
		fyai_diag_type(diag, FYAIET_ERROR, "unknown command '%s'",
			       top);
		return -1;
	}
	out->def = w.def;
	out->path = fy_gb_intern_string(gb, w.path);
	i = w.consumed;
	if (fy_is_valid(fy_get(w.def, "commands", fy_invalid))) {
		/* A group that no word or default resolved. */
		for (; i < nwords; i++)
			if (word_is_help(words[i])) {
				out->help = true;
				return 0;
			}
		if (w.consumed < nwords)
			parse_error(diag, w.def, out->path, surface,
				    "unknown subcommand '%s'",
				    words[w.consumed]);
		else
			parse_error(diag, w.def, out->path, surface,
				    "a subcommand is required");
		return -1;
	}
	memset(&st, 0, sizeof(st));
	st.diag = diag;
	st.gb = gb;
	st.surface = surface;
	st.nwords = nwords;
	st.words = words;
	/* The raw line holds a rest argument only with the word offsets. */
	st.line = offs ? line : NULL;
	st.offs = offs;
	st.out = out;
	st.args = fy_map_empty;
	if (parse_args(&st, i))
		return -1;
	return out->help ? 0 : parse_group_args(&st, &w);
}
