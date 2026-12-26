/*
 * fyai_cmdusage.c - the usage line of a command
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

/* ---- usage ---------------------------------------------------------------- */

static const char *gstr(fy_generic *v)
{
	return fy_is_string(*v) ? fy_castp(v, "") : "";
}

static void usage_prop(FILE *out, struct fyai_cmd_prop *cp, bool required)
{
	const char *open = required ? "" : "[", *close = required ? "" : "]";

	if (cp->pos >= 0) {
		fprintf(out, " %s%s%s%s", open, cp->meta,
		     cp->array || cp->rest ? "..." : "", close);
		return;
	}
	if (cp->sname)
		fprintf(out, " %s-%c", open, cp->sname);
	else
		fprintf(out, " %s--%s", open, cp->lname);
	if (!cp->boolean)
		fprintf(out, " %s", cp->meta);
	fputs(close, out);
}

static bool prop_required(fy_generic def, const char *name)
{
	return fyai_cmd_seq_has(fy_get(fy_get(def, "arguments", fy_invalid),
				       "required", fy_invalid), name);
}

char *fyai_cmd_usage(fy_generic def, const char *path,
		     enum fyai_cmd_surface surface)
{
	struct fyai_cmd_prop props[FYAI_CMD_MAX_PROPS];
	char *text = NULL;
	size_t len = 0;
	FILE *out;
	fy_generic subs, sub, name, *sdefs;
	bool fail = false, first;
	long long pos;
	size_t nsub, si;
	int n, i;

	out = open_memstream(&text, &len);
	if (!out)
		return NULL;
	fprintf(out, "%s%s", surface == FYAI_CMD_SESSION ? "/" : "fyai ",
		path);
	subs = fy_get(def, "commands", fy_invalid);
	if (fy_is_valid(subs)) {
		n = fyai_cmd_props(def, surface, props, ARRAY_SIZE(props));
		for (i = 0; i < n; i++)
			if (props[i].pos >= 0)
				usage_prop(out, &props[i],
					   prop_required(def, props[i].name));
		fputs(" {", out);
		first = true;
		sdefs = fyai_cmd_defs_sorted(subs, "command", &nsub);
		if (!sdefs)
			fail = true;
		for (si = 0; si < nsub; si++) {
			sub = sdefs[si];
			if (!fyai_cmd_def_on(sub, fy_invalid, surface) ||
			    fy_get(sub, "hidden", false))
				continue;
			name = fy_get(sub, "command", fy_invalid);
			fprintf(out, "%s%s", first ? "" : "|",
			     gstr(&name));
			first = false;
		}
		free(sdefs);
		fputs("} ...", out);
		goto out;
	}
	n = fyai_cmd_props(def, surface, props, ARRAY_SIZE(props));
	for (i = 0; i < n; i++)
		if (props[i].pos < 0 && !props[i].hidden)
			usage_prop(out, &props[i],
				   prop_required(def, props[i].name));
	for (pos = 0; ; pos++) {
		for (i = 0; i < n; i++)
			if (props[i].pos == pos)
				break;
		if (i == n)
			break;
		usage_prop(out, &props[i],
			   prop_required(def, props[i].name));
	}
out:
	fail = ferror(out) || fail;
	if (fclose(out) || fail) {
		free(text);
		return NULL;
	}
	return text;
}
