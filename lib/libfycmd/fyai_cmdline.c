/*
 * fyai_cmdline.c - a slash line: its words and what its command does
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <alloca.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include <libfyaml.h>
#include <libfyaml/libfyaml-util.h>

#include "fyai_buf.h"
#include "fyai_cmdline.h"

/* ---- word splitting ------------------------------------------------------- */

int fyai_cmd_split(const char *line, bool partial, char ***wordsp,
		   size_t **offsp)
{
	struct fyai_buf word = { 0 };
	char **words = NULL, **nw;
	size_t *offs = NULL, *no;
	const char *p;
	char quote;
	bool in_word;
	int n = 0;

	*wordsp = NULL;
	*offsp = NULL;
	p = line;
	for (;;) {
		while (*p && isspace((unsigned char)*p))
			p++;
		if (!*p)
			break;
		nw = realloc(words, (n + 2) * sizeof(*words));
		if (!nw)
			goto err;
		words = nw;
		no = realloc(offs, (n + 2) * sizeof(*offs));
		if (!no)
			goto err;
		offs = no;
		offs[n] = (size_t)(p - line);
		word.len = 0;
		if (fyai_buf_append(&word, ""))
			goto err;
		quote = 0;
		in_word = true;
		while (*p && in_word) {
			if (quote == '\'') {
				if (*p == '\'')
					quote = 0;
				else if (fyai_buf_append_data(&word, p, 1))
					goto err;
				p++;
			} else if (quote == '"') {
				if (*p == '"') {
					quote = 0;
					p++;
					continue;
				}
				if (*p == '\\' && (p[1] == '"' || p[1] == '\\'))
					p++;
				if (fyai_buf_append_data(&word, p, 1))
					goto err;
				p++;
			} else if (*p == '\'' || *p == '"') {
				quote = *p++;
			} else if (isspace((unsigned char)*p)) {
				in_word = false;
			} else {
				if (*p == '\\' && p[1])
					p++;
				if (fyai_buf_append_data(&word, p, 1))
					goto err;
				p++;
			}
		}
		words[n] = strndup(word.data ? word.data : "", word.len);
		if (!words[n])
			goto err;
		n++;
		/* An open quote at the end is the word being completed. */
		if (quote && partial) {
			free(word.data);
			*wordsp = words;
			*offsp = offs;
			return n;
		}
	}
	if (partial && (!n || isspace((unsigned char)p[-1]))) {
		nw = realloc(words, (n + 1) * sizeof(*words));
		if (!nw)
			goto err;
		words = nw;
		no = realloc(offs, (n + 1) * sizeof(*offs));
		if (!no)
			goto err;
		offs = no;
		offs[n] = (size_t)(p - line);
		words[n] = strdup("");
		if (!words[n])
			goto err;
		n++;
	}
	free(word.data);
	*wordsp = words;
	*offsp = offs;
	return n;

err:
	free(word.data);
	fyai_cmd_split_free(words, n, offs);
	return -1;
}

void fyai_cmd_split_free(char **words, int n, size_t *offs)
{
	int i;

	for (i = 0; words && i < n; i++)
		free(words[i]);
	free(words);
	free(offs);
}

fy_generic fyai_cmd_line_lookup(fy_generic reg, const char *line)
{
	size_t len;

	if (!line || !fy_is_valid(reg))
		return fy_invalid;
	len = strcspn(line, " \t");
	return fyai_cmd_def_find(fy_get(reg, "commands", fy_invalid),
				 fy_invalid, line, len, FYAI_CMD_SESSION,
				 NULL);
}

bool fyai_cmd_line_exact(fy_generic reg, const char *name, size_t len)
{
	fy_generic def;
	char *word;

	word = alloca(len + 1);
	memcpy(word, name, len);
	word[len] = '\0';
	fy_foreach(def, fy_get(reg, "commands", fy_invalid))
		if (fyai_cmd_def_on(def, fy_invalid, FYAI_CMD_SESSION) &&
		    fyai_cmd_def_names(def, word))
			return true;
	return false;
}

size_t fyai_cmd_line_prefix(fy_generic reg, const char *name, size_t len)
{
	size_t hits;

	(void)fyai_cmd_def_find(fy_get(reg, "commands",
				       fy_invalid),
				fy_invalid, name, len, FYAI_CMD_SESSION,
				&hits);
	return hits;
}

bool fyai_cmd_line_ends(fy_generic reg, const char *line)
{
	struct fyai_cmd_walk w;
	char **words;
	size_t *offs;
	bool ends;
	int n;

	n = fyai_cmd_split(line, false, &words, &offs);
	ends = n > 0 && !fyai_cmd_walk(reg, FYAI_CMD_SESSION, (size_t)n,
				       (const char *const *)words, (size_t)n,
				       &w) &&
	       fy_get(w.def, "ends_session", false);
	fyai_cmd_split_free(words, n, offs);
	return ends;
}

bool fyai_cmd_line_is_status(fy_generic reg, const char *line)
{
	struct fyai_cmd_walk w;
	char **words;
	size_t *offs;
	bool status;
	int n;

	n = fyai_cmd_split(line, false, &words, &offs);
	status = n > 0 && !fyai_cmd_walk(reg, FYAI_CMD_SESSION, (size_t)n,
					 (const char *const *)words, (size_t)n,
					 &w) &&
		 fy_get(w.def, "status", false);
	fyai_cmd_split_free(words, n, offs);
	return status;
}

/*
 * A read runs beside a turn; a mutation waits behind it. `bare` is a command
 * that reads with no argument and changes state with one.
 */
bool fyai_cmd_line_immediate(fy_generic reg, const char *line)
{
	struct fyai_cmd_walk w;
	fy_generic busy;
	char **words;
	size_t *offs;
	bool run;
	int n;

	n = fyai_cmd_split(line, false, &words, &offs);
	if (n <= 0 || fyai_cmd_walk(reg, FYAI_CMD_SESSION, (size_t)n,
				    (const char *const *)words, (size_t)n,
				    &w)) {
		fyai_cmd_split_free(words, n, offs);
		return false;
	}
	busy = fy_get(w.def, "while_busy", fy_invalid);
	run = fy_equal(busy, "run") ||
	      (fy_equal(busy, "bare") && w.consumed == (size_t)n);
	fyai_cmd_split_free(words, n, offs);
	return run;
}

size_t fyai_cmd_session_word(const char *buf)
{
	char **words;
	size_t *offs, off;
	int n;

	if (!buf || buf[0] != '/')
		return 0;
	n = fyai_cmd_split(buf + 1, true, &words, &offs);
	off = n > 0 ? 1 + offs[n - 1] : 0;
	fyai_cmd_split_free(words, n, offs);
	return off;
}
