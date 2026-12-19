/*
 * fyai_cmd_config.c - handlers of the config command
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <sys/wait.h>

#include "fyai.h"
#include "fyai_ask.h"
#include "fyai_uimodel.h"
#include "fyai_cmd.h"
#include "fyai_cmd_int.h"
#include "fyai_config.h"
#include "fyai_grammar.h"
#include "fyai_sandbox_profile.h"
#include "fyai_skill.h"
#include "fyai_sink.h"
#include "fyai_settings.h"
#include "fyai_agents.h"
#include "fyai_event.h"
#include "fyai_transport_ctl.h"
#include "fyai_sandbox.h"
#include "fyai_tools.h"
#include "fyai_ui.h"
#include "fyai_transport_boot.h"
#include "fyai_view.h"
#include "utils.h"
#include "fyai_shell_capture.h"

#define FYAI_MODULE FYAIEM_CONFIG

static int config_need_arena(struct fyai_cmd_call *call)
{
	fyai_error_check(fyai_cmd_call_ctx(call), fy_is_valid(fyai_cmd_call_ctx(call)->bstate->config), err,
			 "no config in arena; run fyai init or fyai config "
			 "import");
	return 0;
err:
	return -1;
}

/*
 * A change reaches a live session on the next prompt, not after a restart,
 * except the isolation level: the transport starts and ends with the process,
 * so a change of it restarts the session. A restart that cannot run leaves
 * the stored value for the next one.
 */
static int config_changed(struct fyai_cmd_call *call)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	fy_generic none;
	const char *why = NULL;
	int rc;

	if (call->surface != FYAI_CMD_SESSION)
		return 0;
	if (fyai_config_rederive(ctx))
		return -1;
	rc = fyai_transport_config_changed(ctx->transport, &why);
	if (rc < 0) {
		fyai_warning(ctx, "agent/transport_isolation: %s", why);
		return 0;
	}
	if (rc > 0 && fyai_cmd_reload(call, &none))
		fyai_warning(ctx, "agent/transport_isolation is stored; it "
			     "applies after the next restart");
	return 0;
}

int fyai_cmd_config_show(struct fyai_cmd_call *call, fy_generic *result)
{
	if (config_need_arena(call))
		return -1;
	*result = fyai_cmd_call_ctx(call)->bstate->config;
	return 0;
}

int fyai_cmd_config_effective(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_cfg *cfg = fyai_cmd_call_ctx(call)->cfg;

	fyai_error_check(fyai_cmd_call_ctx(call), fy_is_valid(cfg->config_doc), err,
			 "no configuration; run fyai init or fyai config "
			 "import");
	*result = cfg->config_doc;
	return 0;
err:
	return -1;
}

int fyai_cmd_config_get(struct fyai_cmd_call *call, fy_generic *result)
{
	const char *key = fyai_cmd_arg_str(call, "key");
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	fy_generic v;

	/* Read display settings from the client session layer. */
	if (fyai_uimodel_mirrored(ctx) && !strncmp(key, "display/", 8)) {
		v = fy_get_at_pathstr(call->gb, ctx->cfg->config_session, key);
		if (fy_is_invalid(v))
			v = fy_get_at_pathstr(call->gb, ctx->cfg->config_doc, key);
		fyai_error_check(ctx, fy_is_valid(v), err, "key '%s' not set",
				 key);
		*result = v;
		return 0;
	}
	if (config_need_arena(call))
		return -1;
	v = fy_get_at_pathstr(call->gb, fyai_cmd_call_ctx(call)->bstate->config, key);
	fyai_error_check(fyai_cmd_call_ctx(call), fy_is_valid(v), err, "key '%s' not set",
			 key);
	*result = v;
	return 0;
err:
	return -1;
}

int fyai_cmd_config_set(struct fyai_cmd_call *call, fy_generic *result)
{
	const char *key = fyai_cmd_arg_str(call, "key");
	const char *value = fyai_cmd_arg_str(call, "value");
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	fy_generic v;

	/* Keep display settings local to the client invocation. */
	if (fyai_uimodel_mirrored(ctx) && !strncmp(key, "display/", 8)) {
		v = fy_parse(call->gb, value, FYAI_YAML_PARSE_FLAGS |
			     FYOPPF_INPUT_TYPE_STRING, NULL);
		fyai_error_check(ctx, fy_is_valid(v), err,
				 "%s: invalid value '%s'", key, value);
		if (fyai_config_invocation_set(ctx, key, v) ||
		    fyai_config_rederive(ctx))
			return -1;
		*result = fy_mapping(call->gb, "key", key, "value", value);
		return 0;
	}
	if (fyai_config_set(ctx, key, value) || config_changed(call))
		return -1;
	*result = fy_mapping(call->gb, "key", key, "value", value);
	return 0;
err:
	return -1;
}

int fyai_cmd_config_delete(struct fyai_cmd_call *call, fy_generic *result)
{
	const char *key = fyai_cmd_arg_str(call, "key");

	if (fyai_config_delete(fyai_cmd_call_ctx(call), key) || config_changed(call))
		return -1;
	*result = fy_mapping(call->gb, "key", key);
	return 0;
}

int fyai_cmd_config_import(struct fyai_cmd_call *call, fy_generic *result)
{
	const char *file = fyai_cmd_arg_str(call, "file");

	if (fyai_config_import(fyai_cmd_call_ctx(call), file) || config_changed(call))
		return -1;
	*result = fy_mapping(call->gb, "file", file);
	return 0;
}

int fyai_cmd_config_reset(struct fyai_cmd_call *call, fy_generic *result)
{
	if (fyai_config_reset(fyai_cmd_call_ctx(call)) || config_changed(call))
		return -1;
	*result = fy_mapping(call->gb, "reset", true);
	return 0;
}

int fyai_cmd_config_undo(struct fyai_cmd_call *call, fy_generic *result)
{
	long long n = fy_get(call->args, "count", 1LL), found;

	if (fyai_config_undo(fyai_cmd_call_ctx(call), n, &found) || config_changed(call))
		return -1;
	*result = fy_mapping(call->gb, "count", n);
	return 0;
}

/* The rows of a log of the settings tool, newest first. */
static int config_settings_rows(struct fyai_cmd_call *call, const char *member,
				fy_generic *result)
{
	fy_generic log, item, rows, p;
	struct fyai_buf keys = { 0 };
	size_t i, n;
	int rc;

	if (config_need_arena(call))
		return -1;
	log = fyai_settings_log(fyai_cmd_call_ctx(call), member);
	rows = fy_sequence(call->gb);
	n = fy_len(log);
	for (i = n; i > 0; i--) {
		item = fy_get_at(log, i - 1, fy_invalid);
		keys.len = 0;
		rc = 0;
		fy_foreach(p, fy_get(item, "paths", fy_invalid))
			rc |= fyai_buf_append(&keys, keys.len ?
						     ", " : "") |
			      fyai_buf_append(&keys, fy_castp(&p, ""));
		fyai_error_check(fyai_cmd_call_ctx(call), !rc, err,
				 "config: cannot list the keys of a change");
		rows = fy_append(call->gb, rows, fy_mapping(call->gb,
			"id", fy_get(item, "name", ""),
			"document", fy_get(item, "document", "config"),
			"status", fy_get(item, "status", ""),
			"access", fy_get(item, "access", ""),
			"keys", fy_value(call->gb, keys.data ? keys.data : ""),
			"origin", fy_get(item, "origin", ""),
			"time", fy_get(item, "time", 0LL)));
	}
	free(keys.data);
	*result = rows;
	return 0;
err:
	free(keys.data);
	return -1;
}

int fyai_cmd_config_changes(struct fyai_cmd_call *call, fy_generic *result)
{
	return config_settings_rows(call, "config_changes", result);
}

int fyai_cmd_config_proposals(struct fyai_cmd_call *call, fy_generic *result)
{
	return config_settings_rows(call, "config_proposals", result);
}

/*
 * The text the model wrote, as a block quote: a heading or a fence in it
 * stays inside the quote, so it cannot pass for the diff above it.
 */
static const char *config_quote(struct fy_generic_builder *gb,
				const char *text)
{
	struct fyai_buf out = { 0 };
	const char *line, *nl, *quoted;
	int rc = 0;

	for (line = text; *line && !rc; line = nl ? nl + 1 : line +
							   strlen(line)) {
		nl = strchr(line, '\n');
		rc = fyai_buf_append(&out, "> ") ||
		     fyai_buf_append_data(&out, line, nl ?
				(size_t)(nl - line) : strlen(line)) ||
		     fyai_buf_append(&out, "\n");
	}
	quoted = rc ? NULL : fy_gb_intern_string(gb, out.data ? out.data :
						 "> _no explanation_\n");
	free(out.data);
	return quoted;
}

int fyai_cmd_config_review(struct fyai_cmd_call *call, fy_generic *result)
{
	const char *id = fyai_cmd_arg_str(call, "id");
	const char *quoted;
	fy_generic shown;

	if (config_need_arena(call))
		return -1;
	shown = fyai_settings_proposal_show(fyai_cmd_call_ctx(call), call->gb, id);
	if (!fy_is_mapping(shown))
		return -1;
	quoted = config_quote(call->gb, fy_get(shown, "explanation", ""));
	fyai_error_check(fyai_cmd_call_ctx(call), quoted, err,
			 "config: cannot quote the explanation of '%s'", id);
	*result = fy_assoc(call->gb, shown, "explanation", quoted);
	return 0;
err:
	return -1;
}

/* The panel answered the review of the proposal of an approve. */
static void config_approve_answered(void *user,
				    const struct fyai_ask_reply *replies,
				    size_t n)
{
	struct fyai_cmd_call *call = user;
	fy_generic result = fy_invalid;
	static const struct fyai_ask_reply none = { 0 };
	int rc;

	/* No answer at all, as from Escape, leaves the proposal pending. */
	rc = fyai_settings_review_apply(call->priv, replies ? replies : &none,
					replies ? n : 1, true, &result);
	fyai_cmd_done(call, rc, result);
}

static void config_approve_cancel(struct fyai_cmd_call *call)
{
	fyai_ask_close(fyai_cmd_call_ctx(call), call);
	fyai_cmd_done(call, 0, fy_mapping(call->gb, "id",
		fyai_cmd_arg_str(call, "id"), "status", "pending"));
}

static void config_approve_cleanup(struct fyai_cmd_call *call)
{
	fyai_settings_review_free(call->priv);
	call->priv = NULL;
}

/*
 * A session puts the proposal to the user in the review panel and waits in
 * the loop of the session; a verb applies it, because the user named it.
 */
int fyai_cmd_config_approve(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_settings_review *r;
	int rc;

	if (config_need_arena(call))
		return -1;
	r = fyai_settings_review_open(fyai_cmd_call_ctx(call), call->gb,
				      fyai_cmd_arg_str(call, "id"));
	if (!r)
		return -1;
	if (call->surface != FYAI_CMD_SESSION ||
	    !fyai_ui_ask_available(fyai_cmd_call_ctx(call))) {
		rc = fyai_settings_review_apply(r, NULL, 0,
				call->surface == FYAI_CMD_SESSION, result);
		fyai_settings_review_free(r);
		return rc;
	}
	call->priv = r;
	call->cleanup = config_approve_cleanup;
	call->cancel = config_approve_cancel;
	rc = fyai_ask_open(fyai_cmd_call_ctx(call), fyai_settings_review_questions(r), NULL,
			 config_approve_answered, call);
	fyai_error_check(fyai_cmd_call_ctx(call), !rc, err,
			 "config approve: cannot show the review panel");
	return FYAI_CMD_PENDING;
err:
	return -1;
}

int fyai_cmd_config_reject(struct fyai_cmd_call *call, fy_generic *result)
{
	if (config_need_arena(call))
		return -1;
	return fyai_settings_proposal_decide(fyai_cmd_call_ctx(call), call->gb,
					     fyai_cmd_arg_str(call, "id"),
					     false,
					     call->surface == FYAI_CMD_SESSION,
					     result);
}

int fyai_cmd_config_revert(struct fyai_cmd_call *call, fy_generic *result)
{
	if (config_need_arena(call))
		return -1;
	return fyai_settings_revert(fyai_cmd_call_ctx(call), call->gb,
				    fyai_cmd_arg_str(call, "id"),
				    fyai_cmd_arg_bool(call, "force"), result);
}

int fyai_cmd_config_keep(struct fyai_cmd_call *call, fy_generic *result)
{
	if (config_need_arena(call))
		return -1;
	return fyai_settings_keep(fyai_cmd_call_ctx(call), call->gb,
				  fyai_cmd_arg_str(call, "id"), result);
}

int fyai_cmd_config_export(struct fyai_cmd_call *call, fy_generic *result)
{
	const char *file = fyai_cmd_arg_str(call, "file");

	if (!file)
		return fyai_cmd_config_show(call, result);
	/* Written to a file: nothing to present. */
	return fyai_config_export(fyai_cmd_call_ctx(call), file);
}

int fyai_cmd_config_validate(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);

	if (fyai_config_validate_schema(ctx->cfg, ctx->bstate->config, "config"))
		return -1;
	*result = fy_mapping(call->gb, "valid", true);
	return 0;
}

int fyai_cmd_config_schema(struct fyai_cmd_call *call, fy_generic *result)
{
	*result = fyai_config_schema(call->gb);
	fyai_error_check(fyai_cmd_call_ctx(call), fy_is_valid(*result), err,
			 "the configuration schema does not load");
	return 0;
err:
	return -1;
}

/*
 * The CLI waits for the editor. A session runs it in a tile of the work pane;
 * the interactive loop collects the edit and applies it between turns.
 */
int fyai_cmd_config_edit(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);

	(void)result;
	if (call->surface == FYAI_CMD_CLI)
		return fyai_config_edit(ctx);
	fyai_error_check(ctx, !ctx->screen->config_edit, err,
			 "configuration editor is already active");
	ctx->screen->config_edit = fyai_config_edit_submit(ctx);
	return ctx->screen->config_edit ? 0 : -1;
err:
	return -1;
}

/*
 * A schema `default` (system_prompt's, notably) can be arbitrarily long in
 * a live config; cap every cell so one oversized value can't blow up the
 * table.
 */
#define DESCRIBE_CELL_MAX 160

/* @node's `default`, stringified into @buf; empty when absent. */
static void schema_default_str(fy_generic node, char *buf, size_t bufsz)
{
	fy_generic v;

	v = fy_get(node, "default");
	if (fy_is_invalid(v)) {
		buf[0] = '\0';
		return;
	}
	/* fy_str()'s result has stack lifetime bound to this frame - copy it
	 * out with snprintf before returning, never cache the pointer. */
	snprintf(buf, bufsz, "%s", fy_str(v) ?: "");
}

/* Copy the memstream text @src of @len bytes to @buf, truncated to fit. */
static void memstream_copy(char *buf, size_t bufsz, const char *src,
			   size_t len)
{
	if (!bufsz)
		return;
	if (len >= bufsz)
		len = bufsz - 1;
	memcpy(buf, src, len);
	buf[len] = '\0';
}

/* Close @mf and copy its text to @buf; @buf gets @dflt when it is empty. */
static void memstream_finish(FILE *mf, char **text, size_t *len, char *buf,
			     size_t bufsz, const char *dflt)
{
	if (fclose(mf) || !*text || !*len)
		snprintf(buf, bufsz, "%s", dflt);
	else
		memstream_copy(buf, bufsz, *text, *len);
	free(*text);
	*text = NULL;
}

static void schema_type_str(fy_generic node, char *buf, size_t bufsz)
{
	fy_generic type, v, branches;
	char sub[64], *text = NULL;
	size_t len = 0;
	FILE *mf;

	type = fy_get(node, "type");
	if (fy_is_string(type)) {
		snprintf(buf, bufsz, "%s", fy_castp(&type, ""));
		return;
	}
	branches = fy_get(node, "oneOf");
	if (fy_is_invalid(branches))
		branches = fy_get(node, "anyOf");
	mf = open_memstream(&text, &len);
	if (!mf) {
		snprintf(buf, bufsz, "any");
		return;
	}
	if (fy_is_sequence(type)) {
		fy_foreach(v, type)
			fprintf(mf, "%s%s", ftell(mf) > 0 ? "|" : "",
				fy_castp(&v, ""));
		fflush(mf);
		if (len) {
			memstream_finish(mf, &text, &len, buf, bufsz, "any");
			return;
		}
	}
	if (fy_is_sequence(branches)) {
		rewind(mf);
		fy_foreach(v, branches) {
			schema_type_str(v, sub, sizeof(sub));
			fprintf(mf, "%s%s", ftell(mf) > 0 ? " or " : "", sub);
		}
	}
	memstream_finish(mf, &text, &len, buf, bufsz, "any");
}

static double schema_num(fy_generic v)
{
	if (fy_generic_is_int(v))
		return (double)fy_cast(v, 0LL);
	if (fy_generic_is_float(v))
		return fy_cast(v, 0.0);
	return 0.0;
}

static void schema_constraint_str(fy_generic node, bool required, char *buf,
				  size_t bufsz)
{
	fy_generic v, sub;
	char itype[64], *text = NULL, *items = NULL;
	size_t len = 0, ilen = 0;
	bool first, ifirst;
	FILE *mf, *imf;

	mf = open_memstream(&text, &len);
	if (!mf) {
		snprintf(buf, bufsz, "-");
		return;
	}
	first = true;

#define ADD(...) do { \
	fputs(first ? "" : "; ", mf); \
	fprintf(mf, __VA_ARGS__); \
	first = false; \
} while (0)

	if (required)
		ADD("required");

	v = fy_get(node, "const");
	if (fy_is_valid(v))
		ADD("const: %s", fy_castp(&v, ""));

	v = fy_get(node, "enum");
	if (fy_is_sequence(v)) {
		imf = open_memstream(&items, &ilen);
		ifirst = true;
		fy_foreach(sub, v) {
			if (imf)
				fprintf(imf, "%s%s", ifirst ? "" : ", ",
					fy_castp(&sub, ""));
			ifirst = false;
		}
		if (imf && fclose(imf))
			ilen = 0;
		ADD("one of: %.*s", (int)ilen, items ?: "");
		free(items);
		items = NULL;
	}

	v = fy_get(node, "minimum");
	if (fy_is_valid(v))
		ADD(">= %g", schema_num(v));
	v = fy_get(node, "maximum");
	if (fy_is_valid(v))
		ADD("<= %g", schema_num(v));
	v = fy_get(node, "exclusiveMinimum");
	if (fy_is_valid(v))
		ADD("> %g", schema_num(v));
	v = fy_get(node, "exclusiveMaximum");
	if (fy_is_valid(v))
		ADD("< %g", schema_num(v));

	v = fy_get(node, "minLength");
	if (fy_is_valid(v))
		ADD("minLength %g", schema_num(v));
	v = fy_get(node, "maxLength");
	if (fy_is_valid(v))
		ADD("maxLength %g", schema_num(v));

	v = fy_get(node, "pattern");
	if (fy_is_string(v))
		ADD("pattern: `%s`", fy_castp(&v, ""));

	v = fy_get(node, "minItems");
	if (fy_is_valid(v))
		ADD("minItems %g", schema_num(v));
	v = fy_get(node, "maxItems");
	if (fy_is_valid(v))
		ADD("maxItems %g", schema_num(v));

	v = fy_get(node, "items");
	if (fy_is_mapping(v)) {
		schema_type_str(v, itype, sizeof(itype));
		ADD("items: %s", itype);
	}

#undef ADD
	memstream_finish(mf, &text, &len, buf, bufsz, "-");
}

/* Descend into `properties`, transparently trying oneOf/anyOf branches. */
static fy_generic schema_child(fy_generic node, const char *key)
{
	fy_generic props, v, branches, b;

	props = fy_get(node, "properties");
	if (fy_is_mapping(props)) {
		v = fy_get(props, key);
		if (fy_is_valid(v))
			return v;
	}
	branches = fy_get(node, "oneOf");
	if (fy_is_invalid(branches))
		branches = fy_get(node, "anyOf");
	fy_foreach(b, branches) {
		v = schema_child(b, key);
		if (fy_is_valid(v))
			return v;
	}
	return fy_invalid;
}

/*
 * @node itself if it has `properties` directly; otherwise the first
 * oneOf/anyOf branch that does (recursively) - so describing a node like
 * `sandbox` (oneOf [boolean, object-with-properties]) still lists the
 * object branch's properties instead of falling back to a single leaf row.
 */
static fy_generic schema_object_node(fy_generic node)
{
	fy_generic props, branches, b, sub;

	props = fy_get(node, "properties");
	if (fy_is_mapping(props))
		return node;
	branches = fy_get(node, "oneOf");
	if (fy_is_invalid(branches))
		branches = fy_get(node, "anyOf");
	fy_foreach(b, branches) {
		sub = schema_object_node(b);
		if (fy_is_valid(sub))
			return sub;
	}
	return fy_invalid;
}

static bool schema_key_required(fy_generic node, const char *key)
{
	fy_generic req, v;

	req = fy_get(node, "required");
	if (!fy_is_sequence(req))
		return false;
	fy_foreach(v, req)
		if (!strcmp(fy_castp(&v, ""), key))
			return true;
	return false;
}

/* One row of the describe table. */
static fy_generic describe_row(struct fy_generic_builder *gb, const char *name,
			       const char *path, fy_generic node, bool required,
			       fy_generic desc)
{
	char type_buf[128], cons_buf[384];
	char def_buf[DESCRIBE_CELL_MAX + 8];

	schema_type_str(node, type_buf, sizeof(type_buf));
	schema_constraint_str(node, required, cons_buf, sizeof(cons_buf));
	schema_default_str(node, def_buf, sizeof(def_buf));
	return fy_mapping(gb,
		"name", name,
		"type", type_buf,
		"constraint", *cons_buf ? cons_buf : "-",
		"default", *def_buf ? def_buf : "-",
		"model", fyai_model_access_name(fyai_config_model_access(path)),
		"description", fy_is_string(desc) ?
			fy_castp(&desc, "") : "");
}

/*
 * `config describe [path]`: the rows (name, type, constraint, default,
 * description) of a config.schema.yaml node, resolved by a slash path into
 * `properties`, oneOf and anyOf branches included ("mcp/enabled"). An
 * object node gives one row for each property; a leaf gives one row for
 * itself. No path describes the whole document.
 */
int fyai_cmd_config_describe(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	struct fy_generic_builder *gb = call->gb;
	fy_generic schema, node, object_node, props, desc, key, sub;
	const char *path = fyai_cmd_arg_str(call, "path");
	const char *p, *slash, *last;
	char seg[256];
	size_t seglen;
	fy_generic rows;

	schema = fyai_config_schema(gb);
	node = schema;
	last = "config";

	if (path && *path) {
		p = path;
		while (*p) {
			slash = strchr(p, '/');
			seglen = slash ? (size_t)(slash - p) : strlen(p);
			if (fyai_path_segment_decode(p, seglen, seg,
						     sizeof(seg)) < 0)
				seg[0] = '\0';
			node = schema_child(node, seg);
			fyai_error_check(ctx, fy_is_valid(node), err,
					 "config describe: unknown property "
					 "'%s'", path);
			last = seg;
			p = slash ? slash + 1 : p + seglen;
		}
	}

	desc = fy_get(node, "description");
	rows = fy_seq_empty;

	/* An object branch of oneOf/anyOf (the object form of sandbox) lists
	 * its properties rather than describing the node as a leaf. */
	object_node = schema_object_node(node);
	props = fy_is_valid(object_node) ?
		fy_get(object_node, "properties") : fy_invalid;
	if (!fy_is_mapping(props)) {
		rows = fy_append(gb, rows,
				 describe_row(gb, last, path ? path : "", node,
					      false, desc));
	} else {
		fy_foreach_key_value(key, sub, props) {
			rows = fy_append(gb, rows,
				describe_row(gb, fy_castp(&key, ""),
					     fy_sprintfa("%s%s%s",
						(path && *path) ? path : "",
						(path && *path) ? "/" : "",
						fy_castp(&key, "")), sub,
					     schema_key_required(object_node,
						fy_castp(&key, "")),
					     fy_get(sub, "description")));
		}
	}
	fyai_error_check(ctx, fy_is_valid(rows), err,
			 "config describe: cannot build the rows");
	/* The heading names the node, so the table options are the call's. */
	call->renderopts = fy_mapping(gb,
		"preamble", fy_sprintfa("## %s%s%s",
			(path && *path) ? path : "config",
			fy_is_string(desc) ? "\n\n" : "",
			fy_is_string(desc) ? fy_castp(&desc, "") : ""),
		"keys", fy_sequence(gb, "name", "type", "constraint",
				    "default", "model", "description"));
	*result = rows;
	return 0;
err:
	return -1;
}

/*
 * Without an arena no configuration was applied: an empty document gives the
 * built-in defaults of every sandbox key, and the profiles are built in.
 */
static int sandbox_config_ready(struct fyai_ctx *ctx)
{
	if (ctx->cfg->sandbox_scope)
		return 0;
	ctx->cfg->config_doc = fy_map_empty;
	return fyai_config_apply(ctx->cfg, ctx->cfg->config_doc);
}

/*
 * `none` is the name that confines nothing, so it has no policy to show or to
 * enter.
 */
static int sandbox_named_check(struct fyai_ctx *ctx, const char *name)
{
	if (strcmp(name, FYAI_SANDBOX_PROFILE_NONE))
		return 0;
	fyai_error(ctx, "sandbox profile 'none' confines nothing: it has no policy");
	return -1;
}

/*
 * The policy that a profile resolves to: `extends` applied, placeholders
 * expanded, and the built-in profiles included. Without a name, the profile of
 * the configuration.
 */
/* The most items that one cell of the stack table names. */
#define STACK_CELL_ITEMS	4

static int stack_paths_cell(struct fyai_buf *b, const char *verb, fy_generic seq,
			    const char *mode)
{
	fy_generic e, pv;
	size_t n = 0;
	int rc = 0;

	fy_foreach(e, seq) {
		pv = fy_is_mapping(e) ? fy_get(e, "path", fy_invalid) : e;
		if (mode && strcmp(fy_is_mapping(e) ? fy_get(e, "mode", "rw") : "rw", mode))
			continue;
		if (++n > STACK_CELL_ITEMS)
			continue;
		if (n == 1)
			rc |= fyai_buf_appendf(b, "%s%s", b->len ? "; " : "", verb);
		rc |= fyai_buf_appendf(b, " `%s`", fy_castp(&pv, ""));
	}
	if (n > STACK_CELL_ITEMS)
		rc |= fyai_buf_appendf(b, " +%zu more", n - STACK_CELL_ITEMS);
	return rc;
}

static int stack_ports_cell(struct fyai_buf *b, const char *what, const char *how,
			    fy_generic seq, bool exact)
{
	fy_generic e;
	int rc;

	if (!fy_is_sequence(seq) || (!exact && fy_empty(seq)))
		return 0;
	rc = fyai_buf_appendf(b, "%s%s", b->len ? "; " : "", what);
	if (exact && fy_empty(seq))
		return rc | fyai_buf_append(b, " none");
	if (exact)
		rc |= fyai_buf_append(b, " only");
	fy_foreach(e, seq)
		rc |= fyai_buf_appendf(b, " %s%lld", how, fy_cast(e, 0LL));
	return rc;
}

/* What one step of the stack does, as the text of a table cell. */
static int stack_step_cell(struct fyai_buf *b, fy_generic step)
{
	static const char *const modes[] = { "ro", "rw", "edit", "append" };
	static const char *const protos[] = { "tcp", "udp" };
	fy_generic spec = fy_get(step, "spec", fy_invalid), e, v, p;
	bool layer = fy_equal(fy_get(step, "kind", fy_invalid), "layer");
	char what[32];
	size_t i;
	int rc = 0;

	rc |= stack_paths_cell(b, "deny", fy_get(spec, "deny", fy_invalid), NULL);
	if (!layer && fy_is_sequence(fy_get(spec, "deny", fy_invalid)) &&
	    fy_empty(fy_get(spec, "deny", fy_invalid)))
		rc |= fyai_buf_appendf(b, "%sdeny nothing", b->len ? "; " : "");
	for (i = 0; i < 4; i++)
		rc |= stack_paths_cell(b, modes[i], fy_get(spec, "allow", fy_invalid),
				       modes[i]);
	for (i = 0; i < 2; i++) {
		p = fy_get(fy_get(spec, "network", fy_invalid), protos[i], fy_invalid);
		if (!fy_is_mapping(p))
			continue;
		if (!layer) {
			/* The port lists of a profile replace what is below. */
			rc |= stack_ports_cell(b, protos[i], "", fy_get(p, "ports", fy_invalid), true);
			snprintf(what, sizeof(what), "%s bind", protos[i]);
			rc |= stack_ports_cell(b, what, "", fy_get(p, "bind_ports", fy_invalid), true);
			continue;
		}
		rc |= stack_ports_cell(b, protos[i], "", fy_get(p, "only", fy_invalid), true);
		rc |= stack_ports_cell(b, protos[i], "+", fy_get(p, "ports", fy_invalid), false);
		rc |= stack_ports_cell(b, protos[i], "-", fy_get(p, "drop", fy_invalid), false);
		snprintf(what, sizeof(what), "%s bind", protos[i]);
		rc |= stack_ports_cell(b, what, "", fy_get(p, "bind_only", fy_invalid), true);
		rc |= stack_ports_cell(b, what, "+", fy_get(p, "bind_ports", fy_invalid), false);
		rc |= stack_ports_cell(b, what, "-", fy_get(p, "bind_drop", fy_invalid), false);
	}
	v = fy_get(spec, "mounts", fy_invalid);
	if (!layer && fy_is_sequence(v) && fy_empty(v))
		rc |= fyai_buf_appendf(b, "%sno mounts", b->len ? "; " : "");
	i = 0;
	fy_foreach(e, v) {
		if (fy_equal(fy_get(e, "kind", fy_invalid), "tmpfs")) {
			rc |= fyai_buf_appendf(b, "%s `%s`", i ? "" :
					      b->len ? "; private" : "private",
					      fy_get(e, "target", "?"));
			i++;
		}
	}
	i = 0;
	fy_foreach(e, v) {
		if (!fy_equal(fy_get(e, "kind", fy_invalid), "tmpfs")) {
			rc |= fyai_buf_appendf(b, "%s `%s`", i ? "" :
					      b->len ? "; mount" : "mount",
					      fy_get(e, "target", fy_get(e, "source", "?")));
			i++;
		}
	}
	rc |= stack_paths_cell(b, "reveal", fy_get(spec, "reveal", fy_invalid), NULL);
	rc |= stack_paths_cell(b, "env", fy_get(spec, "env", fy_invalid), NULL);
	v = fy_get(spec, "transport", fy_invalid);
	if (fy_is_string(v))
		rc |= fyai_buf_appendf(b, "%scredential transport %s", b->len ? "; " : "",
				       fy_castp(&v, ""));
	fy_foreach(e, fy_get(spec, "expose", fy_invalid))
		rc |= fyai_buf_appendf(b, "%sexpose %s", b->len ? "; " : "", fy_castp(&e, ""));
	v = fy_get(spec, "home", fy_invalid);
	if (fy_is_mapping(v) && fy_get(v, "private", false))
		rc |= fyai_buf_appendf(b, "%sprivate home", b->len ? "; " : "");
	v = fy_get(spec, "view", fy_invalid);
	if (fy_is_bool(v))
		rc |= fyai_buf_appendf(b, "%ssession %s a view", b->len ? "; " : "",
				      fy_cast(v, (_Bool)false) ? "in" : "not in");
	v = fy_get(spec, "list_root", fy_invalid);
	if (fy_is_bool(v))
		rc |= fyai_buf_appendf(b, "%s%s list `/`", b->len ? "; " : "",
				      fy_cast(v, (_Bool)false) ? "may" : "may not");
	if (!b->len)
		rc |= fyai_buf_append(b, "-");
	return rc;
}

static int stack_effective_paths(struct fyai_buf *b, const char *label, fy_generic seq,
				 const char *mode)
{
	fy_generic e, pv;
	size_t n = 0;
	int rc = 0;

	fy_foreach(e, seq) {
		pv = fy_is_mapping(e) ? fy_get(e, "path", fy_invalid) : e;
		if (mode && strcmp(fy_is_mapping(e) ? fy_get(e, "mode", "rw") : "rw", mode))
			continue;
		if (!n++)
			rc |= fyai_buf_appendf(b, "- **%s:**", label);
		rc |= fyai_buf_appendf(b, " `%s`", fy_castp(&pv, ""));
	}
	if (n)
		rc |= fyai_buf_append(b, "\n");
	return rc;
}

static int stack_effective_ports(struct fyai_buf *b, const char *label, fy_generic seq,
				 bool enforced)
{
	fy_generic e;
	int rc;

	rc = fyai_buf_appendf(b, "- **%s:**", label);
	if (!fy_is_sequence(seq))
		return rc | fyai_buf_append(b, " open\n");
	if (fy_empty(seq))
		rc |= fyai_buf_append(b, " none");
	fy_foreach(e, seq)
		rc |= fyai_buf_appendf(b, " %lld", fy_cast(e, 0LL));
	return rc | fyai_buf_appendf(b, "%s\n", enforced ? "" :
				    " (not enforced by this kernel: it is open)");
}

/*
 * The sandbox of profile @name under the configuration @root, for a person: the
 * stack in the order in which it applies, then the policy that results.
 * @result gets `report`, the Markdown, and the same as data.
 */
static int sandbox_stack_report(struct fyai_cmd_call *call, fy_generic root,
				const char *name, fy_generic *result)
{
	static const struct { const char *mode, *label; } modes[] = {
		{ "rw", "read-write" }, { "ro", "read-only" },
		{ "edit", "edit only" }, { "append", "append only" },
	};
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	struct fyai_cfg *cfg = ctx->cfg;
	struct fyai_buf b = {0}, cell = {0};
	const char *transport;
	fy_generic policy, steps = fy_seq_empty, step, net, tcp, udp, e;
	bool none = !strcmp(name, FYAI_SANDBOX_PROFILE_NONE), first = true;
	size_t i, n = 0;
	int rc;

	if (none) {
		rc = fyai_buf_append(&b, "**Sandbox: none.** Nothing confines the tools.\n");
		transport = fyai_sandbox_profile_transport(cfg, root, NULL);
		if (transport)
			rc |= fyai_buf_appendf(&b, "\nThe layers of the session turn on the "
					       "credential transport (%s).\n", transport);
		fyai_error_check(ctx, !rc, err_out, "sandbox: out of memory");
		policy = fy_mapping(call->gb, "enabled", false);
		goto done;
	}
	policy = fyai_sandbox_profile_policy(cfg, root, name);
	if (fy_is_invalid(policy))
		goto err_out;
	steps = fyai_sandbox_profile_stack(cfg, root, name);
	rc = fyai_buf_appendf(&b, "**Sandbox: %s", name);
	fy_foreach(e, fy_get(root, "sandbox_layer", fy_invalid))
		rc |= fyai_buf_appendf(&b, " + %s", fy_castp(&e, ""));
	rc |= fyai_buf_append(&b, "**\n\nThe rows apply from the top down; a later "
			      "row wins for the same path or port.\n\n"
			      "| # | Layer | From | Does |\n|--:|:--|:--|:--|\n");
	fy_foreach(step, steps) {
		cell.len = 0;
		rc |= stack_step_cell(&cell, step);
		fyai_error_check(ctx, !rc && cell.data, err_out, "sandbox: out of memory");
		n++;
		rc |= fyai_buf_appendf(&b, "| %zu | %s | %s | %s |\n", n,
				      fy_equal(fy_get(step, "kind", fy_invalid), "layer") ?
				      fy_get(step, "name", "") : "*(own keys)*",
				      fy_get(step, "from", ""), cell.data);
	}
	rc |= fyai_buf_append(&b, "\n**Result**\n\n"
			      "- **project:** read-write, without `.fyai`\n");
	rc |= stack_effective_paths(&b, "denied", fy_get(policy, "deny", fy_invalid), NULL);
	for (i = 0; i < 4; i++)
		rc |= stack_effective_paths(&b, modes[i].label,
					    fy_get(policy, "allow", fy_invalid), modes[i].mode);
	fy_foreach(e, fy_get(policy, "mounts", fy_invalid)) {
		if (!fy_equal(fy_get(e, "kind", fy_invalid), "tmpfs"))
			continue;
		rc |= fyai_buf_appendf(&b, "%s `%s`", first ? "- **private:**" : "",
				      fy_get(e, "target", "?"));
		first = false;
	}
	if (!first)
		rc |= fyai_buf_append(&b, "\n");
	rc |= stack_effective_paths(&b, "revealed", fy_get(policy, "reveal", fy_invalid), NULL);
	rc |= stack_effective_paths(&b, "environment", fy_get(policy, "env", fy_invalid), NULL);
	net = fy_get(policy, "network", fy_invalid);
	tcp = fy_get(net, "tcp", fy_invalid);
	udp = fy_get(net, "udp", fy_invalid);
	rc |= stack_effective_ports(&b, "TCP connect", fy_get(tcp, "ports", fy_invalid),
				    fyai_sandbox_net_restrictable(-1));
	if (fy_is_valid(fy_get(tcp, "bind_ports", fy_invalid)))
		rc |= stack_effective_ports(&b, "TCP listen", fy_get(tcp, "bind_ports", fy_invalid),
					    fyai_sandbox_net_restrictable(-1));
	rc |= stack_effective_ports(&b, "UDP send", fy_get(udp, "ports", fy_invalid),
				    !fyai_sandbox_udp_open(udp));
	transport = fyai_sandbox_profile_transport(cfg, root, name);
	if (transport)
		rc |= fyai_buf_appendf(&b, "- **credential transport:** %s\n", transport);
	if (fy_get(policy, "view", false))
		rc |= fyai_buf_append(&b, "- **view:** the session runs in a view of the project\n");
	fyai_error_check(ctx, !rc, err_out, "sandbox: out of memory");
done:
	*result = fy_mapping(call->gb, "profile", name, "stack", steps,
			     "policy", policy, "report", b.data);
	fyai_buf_free(&cell);
	fyai_buf_free(&b);
	return 0;
err_out:
	fyai_buf_free(&cell);
	fyai_buf_free(&b);
	return -1;
}

int fyai_cmd_session_sandbox_show(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_cfg *cfg = fyai_cmd_call_ctx(call)->cfg;

	return sandbox_stack_report(call, cfg->config_doc,
				    cfg->enable_sandbox && cfg->sandbox_profile ?
				    cfg->sandbox_profile : FYAI_SANDBOX_PROFILE_NONE, result);
}

int fyai_cmd_sandbox_show(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	const char *name = fyai_cmd_arg_str(call, "profile");

	if (sandbox_config_ready(ctx))
		return -1;
	if (!name)
		name = ctx->cfg->sandbox_profile ? ctx->cfg->sandbox_profile :
						   FYAI_SANDBOX_PROFILE_NONE;
	return sandbox_stack_report(call, ctx->cfg->config_doc, name, result);
}

int fyai_cmd_sandbox_policy(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	const char *name = fyai_cmd_arg_str(call, "profile");
	fy_generic v, net;

	if (sandbox_config_ready(ctx))
		return -1;
	if (!name || !*name)
		name = ctx->cfg->sandbox_profile;
	fyai_error_check(ctx, name, err,
			 "sandbox_profile is none: nothing confines the tools; "
			 "`sandbox profiles` lists the profiles");
	if (sandbox_named_check(ctx, name))
		return -1;
	v = fyai_sandbox_profile_policy(ctx->cfg, ctx->cfg->config_doc, name);
	if (fy_is_invalid(v))
		return -1;
	net = fy_get(v, "network", fy_invalid);
	if (fyai_sandbox_udp_open(fy_get(net, "udp", fy_invalid)))
		fyai_warning(ctx, "sandbox '%s': UDP egress remains open; %s%s",
			     name, fyai_sandbox_udp_limit(),
			     fyai_sandbox_udp_deniable() ?
			     " and a seccomp filter cannot permit only the listed ports" :
			     "");
	*result = v;
	return 0;
err:
	return -1;
}

/*
 * The profile that `sandbox enter` uses when none is named: that of the
 * configuration, else the built-in default.
 */
static const char *sandbox_effective_profile(struct fyai_cfg *cfg)
{
	return cfg->sandbox_profile ? cfg->sandbox_profile : FYAI_SANDBOX_PROFILE_DEFAULT;
}

/*
 * Start the command in a child that this process confines as it confines a
 * tool, and wait for it. The child keeps the terminal and the process group,
 * so a key of the user reaches it. Status 126 and 127 are those of a shell:
 * the sandbox was not applied, and the program did not start.
 */
static int sandbox_enter_run(struct fyai_ctx *ctx, char *const *argv)
{
	struct sigaction ignore = { .sa_handler = SIG_IGN }, saved_int, saved_quit;
	sigset_t none;
	pid_t pid;
	int status = 0, rc;

	pid = fork();
	fyai_error_check(ctx, pid >= 0, err_out,
			 "sandbox enter: could not fork: %s", strerror(errno));
	if (!pid) {
		/* The parent blocks SIGPIPE and handles others; the program gets the defaults. */
		sigemptyset(&none);
		sigprocmask(SIG_SETMASK, &none, NULL);
		signal(SIGINT, SIG_DFL);
		signal(SIGQUIT, SIG_DFL);
		/* The event loop belongs to the parent; the program never gets it. */
		fyai_ctx_loop_abandon(ctx);
		if (fyai_env_sanitize_policy(ctx, NULL) || fyai_tools_confine(ctx))
			_exit(FYAI_SHELL_EXIT_SANDBOX);
		fyai_close_fds_from(3);
		execvp(argv[0], argv);
		_exit(FYAI_SHELL_EXIT_EXEC);
	}
	/* ^C goes to the program, which shares the terminal; it must not end this wait. */
	sigaction(SIGINT, &ignore, &saved_int);
	sigaction(SIGQUIT, &ignore, &saved_quit);
	do {
		rc = waitpid(pid, &status, 0);
	} while (rc < 0 && errno == EINTR);
	sigaction(SIGINT, &saved_int, NULL);
	sigaction(SIGQUIT, &saved_quit, NULL);
	fyai_error_check(ctx, rc == pid, err_out,
			 "sandbox enter: could not wait for the command: %s", strerror(errno));
	if (WIFEXITED(status))
		return WEXITSTATUS(status);
	return 128 + (WIFSIGNALED(status) ? WTERMSIG(status) : 0);
err_out:
	return -1;
}

struct sandbox_profiles {
	struct fy_generic_builder *gb;
	const char *current;
	fy_generic rows;
};

static void sandbox_profiles_add(void *arg, const char *name, const char *desc)
{
	struct sandbox_profiles *l = arg;

	l->rows = fy_append(l->gb, l->rows, fy_mapping(l->gb,
			    "current", (bool)!strcmp(name, l->current),
			    "profile", fy_value(l->gb, name),
			    "description", fy_value(l->gb, desc ? desc : "")));
}

int fyai_cmd_sandbox_profiles(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	struct sandbox_profiles list = { .gb = call->gb, .rows = fy_seq_empty };

	if (sandbox_config_ready(ctx))
		return -1;
	list.current = sandbox_effective_profile(ctx->cfg);
	fyai_sandbox_profile_names(ctx->cfg, ctx->cfg->config_doc,
				   sandbox_profiles_add, &list);
	*result = list.rows;
	return 0;
}

struct sandbox_layers {
	struct fy_generic_builder *gb;
	fy_generic profile;	/* the layers that the profile applies */
	fy_generic session;	/* those of `sandbox_layer` */
	fy_generic rows;
};

static bool sandbox_layer_in(fy_generic seq, const char *name)
{
	fy_generic e;

	fy_foreach(e, seq)
		if (fy_equal(e, name))
			return true;
	return false;
}

static void sandbox_layers_add(void *arg, const char *name, const char *desc)
{
	struct sandbox_layers *l = arg;
	const char *use = sandbox_layer_in(l->session, name) ? "session" :
			  sandbox_layer_in(l->profile, name) ? "profile" : "";

	l->rows = fy_append(l->gb, l->rows, fy_mapping(l->gb,
			    "current", (_Bool)!!*use,
			    "layer", fy_value(l->gb, name),
			    "use", fy_value(l->gb, use),
			    "description", fy_value(l->gb, desc ? desc : "")));
}

/*
 * The sandbox layers, each with where it applies now: through `sandbox_layer`,
 * through the profile of the configuration, or not at all. With no profile, the
 * profile is the one that `sandbox enter` uses, as `sandbox profiles` marks.
 */
int fyai_cmd_sandbox_layers(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	struct fyai_cfg *cfg = ctx->cfg;
	struct sandbox_layers list = { .gb = call->gb, .rows = fy_seq_empty };
	fy_generic policy;

	if (sandbox_config_ready(ctx))
		return -1;
	list.session = fy_get(cfg->config_doc, "sandbox_layer", fy_seq_empty);
	policy = cfg->sandbox;
	if (!fy_is_mapping(policy))
		policy = fyai_sandbox_profile_policy(cfg, cfg->config_doc,
						     sandbox_effective_profile(cfg));
	list.profile = fy_get(policy, "layers", fy_seq_empty);
	fyai_sandbox_layer_names(cfg, cfg->config_doc, sandbox_layers_add, &list);
	*result = list.rows;
	return 0;
}

int fyai_cmd_sandbox_enter(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	fy_generic arguments = fy_get(call->args, "command", fy_seq_empty);
	const char *profile = fyai_cmd_arg_str(call, "profile");
	const char *argument, *shell;
	fy_generic net, udp;
	char **argv = NULL;
	size_t argc = fy_len(arguments), index = 0;
	int rc;

	if (!fyai_sandbox_available()) {
		fyai_error(ctx, "sandbox enter: native filesystem confinement is unavailable");
		return -1;
	}
	if (sandbox_config_ready(ctx))
		return -1;
	/* A profile that is named wins; else the one of the configuration, else the default. */
	if (!profile || !*profile)
		profile = sandbox_effective_profile(ctx->cfg);
	if (sandbox_named_check(ctx, profile) ||
	    fyai_config_sandbox_select(ctx->cfg, profile))
		return -1;
	/*
	 * Say what stays open. UDP is denied by Landlock ABI 10, or by the seccomp
	 * filter when the policy permits no UDP port; a listed port needs ABI 10.
	 */
	net = fy_get(ctx->cfg->sandbox, "network", fy_invalid);
	if (fy_is_valid(fy_get(net, "tcp", fy_invalid)) && !fyai_sandbox_net_restrictable(-1))
		fyai_warning(ctx, "sandbox enter: this kernel cannot restrict network "
			     "egress: it stays open");
	udp = fy_get(net, "udp", fy_invalid);
	if (fyai_sandbox_udp_open(udp))
		fyai_warning(ctx, "sandbox enter: UDP egress remains open; %s",
			     fyai_sandbox_udp_limit());

	argv = calloc(argc + 2, sizeof(*argv));
	fyai_error_check(ctx, argv, err_out, "sandbox enter: could not allocate the arguments");
	if (argc) {
		fy_foreach(argument, arguments)
			argv[index++] = (char *)argument;
	} else {
		shell = getenv("SHELL");
		argv[0] = (char *)(shell && *shell ? shell : "/bin/sh");
	}
	rc = sandbox_enter_run(ctx, argv);
	free(argv);
	if (rc < 0)
		return -1;
	ctx->cfg->exit_status = rc;
	if (rc == FYAI_SHELL_EXIT_SANDBOX)
		fyai_error(ctx, "sandbox enter: the sandbox could not be applied");
	*result = fy_invalid;
	return rc == FYAI_SHELL_EXIT_SANDBOX ? -1 : 0;
err_out:
	return -1;
}

/* The embedded data/apparmor.in profile, with @FYAI_BIN@ for the binary that runs. */
#include "embedded_apparmor.inc"

/*
 * Write the AppArmor profile of this binary. The profile names an absolute path,
 * so it is for the file that runs: /proc/self/exe on Linux, which a link or a
 * relative argv[0] does not change.
 */
int fyai_cmd_sandbox_apparmor(struct fyai_cmd_call *call, fy_generic *result)
{
	static const char marker[] = "@FYAI_BIN@", deleted[] = " (deleted)";
	const char *tpl = (const char *)FYAI_EMBEDDED_APPARMOR;
	size_t tpl_len = FYAI_EMBEDDED_APPARMOR_LEN, mark_len = sizeof(marker) - 1;
	size_t exe_len, count = 0, i, o;
	char exe[PATH_MAX], *out;
	ssize_t got;
	int rc;

	(void)result;
	got = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
	fyai_error_check(fyai_cmd_call_ctx(call), got > 0, err,
			 "sandbox apparmor: cannot find the binary that runs: %s",
			 strerror(errno));
	exe[got] = '\0';
	/* The kernel appends this to a path that was removed since the program started. */
	if ((size_t)got > sizeof(deleted) - 1 &&
	    !strcmp(exe + got - (sizeof(deleted) - 1), deleted))
		exe[got - (sizeof(deleted) - 1)] = '\0';
	fyai_error_check(fyai_cmd_call_ctx(call), !strchr(exe, ' ') && !strchr(exe, '"'), err,
			 "sandbox apparmor: the path '%s' has a blank or a quote, which the "
			 "profile cannot name here: write it by hand", exe);
	exe_len = strlen(exe);
	for (i = 0; i + mark_len <= tpl_len; i++)
		if (!memcmp(tpl + i, marker, mark_len))
			count++;
	out = malloc(tpl_len + count * exe_len + 1);
	fyai_error_check(fyai_cmd_call_ctx(call), out, err, "sandbox apparmor: out of memory");
	for (i = 0, o = 0; i < tpl_len;) {
		if (i + mark_len <= tpl_len && !memcmp(tpl + i, marker, mark_len)) {
			memcpy(out + o, exe, exe_len);
			o += exe_len;
			i += mark_len;
		} else {
			out[o++] = tpl[i++];
		}
	}
	/* A profile is written as it stands, for a pipe to tee. */
	rc = fyai_cmd_machine_write(call, out, o);
	free(out);
	return rc ? -1 : 0;
err:
	return -1;
}

static const char *const setting_on[] = { "on", "true", "yes", NULL };
static const char *const setting_off[] = { "off", "false", "no", NULL };

/* The value of a setting as the user typed it, typed by the schema. */
static int setting_value(struct fyai_cmd_call *call, const char *key,
			 const char *text, fy_generic *valuep)
{
	fy_generic node, type;

	node = fyai_config_schema_node(key);
	type = fy_get(node, "type", fy_invalid);
	if (str_in_set(text, setting_on) >= 0 &&
	    (fy_equal(type, "boolean") || !fy_is_valid(node))) {
		*valuep = fy_true;
		return 0;
	}
	if (str_in_set(text, setting_off) >= 0 &&
	    (fy_equal(type, "boolean") || !fy_is_valid(node))) {
		*valuep = fy_false;
		return 0;
	}
	fyai_error_check(fyai_cmd_call_ctx(call), !fy_equal(type, "boolean") &&
			 fy_is_valid(node), err, "%s: invalid value '%s' "
			 "(on|off)", call->path, text);
	/* A number is a YAML scalar; any other value is the text itself. */
	*valuep = fy_equal(type, "number") || fy_equal(type, "integer") ?
		  fy_parse(call->gb, text, FYAI_YAML_PARSE_FLAGS |
			   FYOPPF_INPUT_TYPE_STRING, NULL) :
		  fy_value(call->gb, text);
	fyai_error_check(fyai_cmd_call_ctx(call), fy_is_valid(*valuep), err,
			 "%s: invalid value '%s'", call->path, text);
	return 0;
err:
	return -1;
}

/* The value that the session uses now, as the setting shows it. */
static const char *setting_show(struct fyai_cmd_call *call, const char *key)
{
	fy_generic v;

	v = fy_get_at_pathstr(call->gb, fyai_cmd_call_ctx(call)->cfg->config_doc, key);
	/* A key that is not set has the default of the schema. */
	if (!fy_is_valid(v))
		v = fy_get(fyai_config_schema_node(key), "default", fy_invalid);
	if (fy_is_bool(v))
		return fy_equal(v, true) ? "on" : "off";
	if (!fy_is_valid(v) || fy_is_null(v) ||
	    (fy_is_string(v) && !*fy_castp(&v, "")))
		return "(unset)";
	return fy_gb_intern_string(call->gb, fy_is_string(v) ?
				   fy_castp(&v, "") : fy_str(v));
}

/*
 * A setting shows or changes one configuration key. The schema scopes the
 * change: a session-scoped key goes into the session layer, any other key is
 * stored.
 */
int fyai_cmd_setting(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	fy_generic keyv, name, value, text;
	const char *key, *typed;

	keyv = fy_get(fy_get(call->def, "setting", fy_invalid), "key",
		      fy_invalid);
	key = fy_gb_intern_string(call->gb, fy_castp(&keyv, ""));
	name = fy_get(call->def, "command", fy_invalid);
	typed = fyai_cmd_arg_str(call, "value");
	if (typed) {
		fyai_error_check(ctx, strncmp(key, "reasoning/", 10) ||
				 fyai_grammar(ctx->cfg)->reasoning, err,
				 "%s: reasoning options are not supported with "
				 "the %s yet", call->path,
				 fyai_grammar(ctx->cfg)->title);
		if (setting_value(call, key, typed, &value))
			return -1;
		/* A client of a remote session stores nothing: what it sets
		 * holds for its invocation. */
		if (fyai_uimodel_mirrored(ctx)) {
			if (fyai_config_invocation_set(ctx, key, value) ||
			    fyai_config_rederive(ctx))
				return -1;
		} else if (fyai_config_session_scoped(key)) {
			if (fyai_config_session_set(ctx, key, value))
				return -1;
		} else {
			text = fy_emit(call->gb, value,
				       FYOPEF_DISABLE_DIRECTORY |
				       FYOPEF_MODE_YAML_1_2 |
				       FYOPEF_STYLE_ONELINE | FYOPEF_WIDTH_INF |
				       FYOPEF_NO_ENDING_NEWLINE, NULL);
			fyai_error_check(ctx, fy_is_string(text), err,
					 "%s: cannot write the value",
					 call->path);
			if (fyai_config_set(ctx, key, fy_castp(&text, "")) ||
			    fyai_config_rederive(ctx))
				return -1;
		}
	}
	*result = fy_mapping(call->gb, "setting", name,
			     "value", setting_show(call, key));
	return 0;
err:
	return -1;
}

/*
 * The session commands store isolation keys. A session-scoped key goes into the
 * session layer, any other key is stored, as for a setting.
 */
static int preset_set(struct fyai_cmd_call *call, const char *key, const char *text)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	fy_generic value;

	if (!fyai_config_session_scoped(key))
		return fyai_config_set(ctx, key, text);
	value = fy_parse(call->gb, text, FYAI_YAML_PARSE_FLAGS |
			 FYOPPF_INPUT_TYPE_STRING, NULL);
	fyai_error_check(ctx, fy_is_valid(value), err, "%s: invalid value '%s'",
			 key, text);
	return fyai_config_session_set(ctx, key, value);
err:
	return -1;
}

/* Whether the configuration puts the session itself in a view. */
static bool preset_view_session(struct fyai_ctx *ctx)
{
	return fy_get(fy_get(ctx->cfg->config_doc, "view", fy_invalid),
		      "isolate_session", false);
}

/* Whether this session runs in a view now; a restart cannot leave it. */
static bool preset_in_view(struct fyai_ctx *ctx)
{
	return fyai_view_session_name(ctx) != NULL;
}

/*
 * A switch ends the processes that hold the old isolation, so nothing may run:
 * the check comes before any key changes, and a refused switch changes nothing.
 */
static int preset_idle(struct fyai_cmd_call *call)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);

	fyai_error_check(ctx, !fyai_tools_active(ctx), err,
			 "%s: close live shells and sub-agents first", call->path);
	fyai_error_check(ctx, !fyai_agents_attached(ctx), err,
			 "%s: close attached agents first", call->path);
	fyai_error_check(ctx, !fyai_ui_has_line(ctx), err,
			 "%s: process queued input first", call->path);
	return 0;
err:
	return -1;
}

/* Apply the change and restart when the credential transport must follow. */
static int preset_commit(struct fyai_cmd_call *call, bool in_view)
{
	if (in_view)
		return fyai_config_rederive(fyai_cmd_call_ctx(call));
	return config_changed(call);
}

/*
 * What a change of the profile or the layers to the configuration @root, with
 * the profile @profile, does to the credential transport. A restart of the
 * session applies the change, with two exceptions, which @note names: it does
 * not end a live transport, and a session that stays in a view (@stays) cannot
 * start one. Return -1 when the change needs a transport that cannot run here.
 * It changes nothing.
 */
static int preset_transport(struct fyai_cmd_call *call, fy_generic root,
			    const char *profile, bool stays, const char **note)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	struct fyai_cfg *cfg = ctx->cfg;
	const char *key = cfg->agent_transport_isolation;
	bool want, have = ctx->transport->client != NULL;
	int rc;

	*note = NULL;
	if (profile && !strcmp(profile, FYAI_SANDBOX_PROFILE_NONE))
		profile = NULL;
	want = (key && strcmp(key, "none")) ||
	       fyai_sandbox_profile_transport(cfg, root, profile) != NULL;
	if (want == have)
		return 0;
	if (!want) {
		*note = "restarting; the credential transport holds the key of this "
			"session, so it stays on until fyai starts again";
		return 0;
	}
	rc = fyai_transport_preflight(ctx->transport);
	if (rc)
		return -1;
	if (stays)
		*note = "restarting; this session runs in a view, so the credential "
			"transport starts when fyai starts again";
	return 0;
}

/* Where sub-agents run: in the view of the session, or as `agent/isolation` says. */
static const char *preset_agents(struct fyai_ctx *ctx, bool session_view)
{
	if (session_view)
		return "share the view of the session";
	return !strcmp(fy_get(fy_get(ctx->cfg->config_doc, "agent", fy_invalid),
			      "isolation", "none"), "view") ?
	       "in a view each" : "share the project";
}

/* Show the isolation of the session as it runs, and what is stored beyond that. */
int fyai_cmd_session_status(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	struct fyai_cfg *cfg = ctx->cfg;
	fy_generic net = fy_get(cfg->sandbox, "network", fy_invalid);
	const char *running = fyai_transport_effective_level(ctx->transport), *name = fyai_view_session_name(ctx);
	const char *stored = fyai_config_transport_isolation(cfg);
	const char *note = NULL;
	bool want_view = preset_view_session(ctx), stored_on, running_on, view_on, restricted;

	restricted = fy_is_valid(net) && fyai_sandbox_net_restrictable(-1);
	/* A key that is stored and not yet in force waits for the next start. */
	stored_on = strcmp(stored, "none") != 0;
	running_on = strcmp(running, "none") != 0;
	view_on = name != NULL;
	if (stored_on != running_on)
		note = "the credential transport changes when fyai starts again";
	else if (want_view != view_on)
		note = "the view of the session changes when fyai starts again";
	*result = fy_mapping(call->gb,
			     "transport", running_on ? running : "off",
			     "sandbox", !cfg->enable_sandbox ? "off" :
					fy_sprintfa("on, %s%s", cfg->sandbox_profile,
						    restricted ? ", network restricted" : ""),
			     "agents", preset_agents(ctx, view_on),
			     "view", name ? name : "none");
	if (note)
		*result = fy_assoc(call->gb, *result, "note", fy_value(call->gb, note));
	return 0;
}

/*
 * push and pull ask the supervisor of the session, which stays outside the view
 * and so reaches the project. The request goes on the descriptor that the
 * supervisor passed (FYAI_SESSION_FD), and the reply comes back on the event loop.
 */
struct session_request {
	struct fyai_cmd_call *call;
	struct fyai_event_source *source;
	bool ends_session;	/* a pull that went through: the supervisor starts a new session */
	char *revert_profile;	/* the stored values to put back when the supervisor refuses */
	char *revert_layer;	/* the stored `sandbox_layer`, as a flow sequence */
	int revert_view;	/* -1: none; else the value of view/isolate_session */
};

static void session_request_cleanup(struct fyai_cmd_call *call)
{
	struct session_request *r = call->priv;

	if (!r)
		return;
	if (r->source)
		fyai_event_source_remove(r->source);
	free(r->revert_profile);
	free(r->revert_layer);
	free(r);
	call->priv = NULL;
}

/* Put back the stored values that a refused request had changed. */
static void session_request_revert(struct fyai_cmd_call *call, struct session_request *r)
{
	if (r->revert_profile &&
	    preset_set(call, "sandbox_profile", fy_sprintfa("'%s'", r->revert_profile)))
		fyai_warning(fyai_cmd_call_ctx(call), "%s: could not put back the sandbox profile '%s'",
			     call->path, r->revert_profile);
	if (r->revert_layer && preset_set(call, "sandbox_layer", r->revert_layer))
		fyai_warning(fyai_cmd_call_ctx(call), "%s: could not put back sandbox_layer %s",
			     call->path, r->revert_layer);
	if (r->revert_view >= 0 &&
	    preset_set(call, "view/isolate_session", r->revert_view ? "true" : "false"))
		fyai_warning(fyai_cmd_call_ctx(call), "%s: could not put back view/isolate_session", call->path);
	(void)fyai_config_rederive(fyai_cmd_call_ctx(call));
}

static void session_quit(void *userdata)
{
	fyai_ui_quit_request(userdata);
}

static enum fyai_event_action session_reply(const struct fyai_event *ev)
{
	struct session_request *r = ev->userdata;
	struct fyai_cmd_call *call = r->call;
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	bool ends = r->ends_session;
	fy_generic m, op, why;
	int fd = ev->fd, rc;

	rc = fyai_ctl_recv(fd, call->gb, &m, NULL);
	if (rc == -EAGAIN)
		return FYAIEA_CONTINUE;
	if (rc) {
		fyai_error(ctx, "%s: the supervisor of the session did not answer", call->path);
		fyai_cmd_done(call, -1, fy_invalid);
		return FYAIEA_CONTINUE;
	}
	op = fy_get(m, "op", fy_invalid);
	if (!fy_equal(op, "ok")) {
		why = fy_get(m, "message", fy_invalid);
		fyai_error(ctx, "%s: %s", call->path, fy_is_string(why) ? fy_castp(&why, "") :
			   "the supervisor refused");
		session_request_revert(call, r);
		fyai_cmd_done(call, -1, fy_invalid);
		return FYAIEA_CONTINUE;
	}
	fyai_cmd_done(call, 0, fy_get(m, "result", fy_map_empty));
	/*
	 * The supervisor starts the session again on the fresh view once this one ends.
	 * The result is drawn first, so the quit waits for the next turn of the loop.
	 */
	if (ends)
		(void)fyai_event_defer(fyai_ctx_loop(ctx), session_quit, ctx);
	return FYAIEA_CONTINUE;
}

static int session_request(struct fyai_cmd_call *call, const char *op, fy_generic request,
			   bool ends_session)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	struct session_request *r;
	const char *env = getenv("FYAI_SESSION_FD");
	int fd = env ? atoi(env) : -1, rc;

	fyai_error_check(ctx, fyai_view_session_name(ctx) && fd > 2 && fcntl(fd, F_GETFD) >= 0, err,
			 "%s: this session does not run in a view; `/session sandbox profile lockdown` puts it in one",
			 call->path);
	fyai_error_check(ctx, !call->priv, err, "%s: a request is in flight", call->path);
	r = calloc(1, sizeof(*r));
	fyai_error_check(ctx, r, err, "%s: out of memory", call->path);
	r->call = call;
	r->ends_session = ends_session;
	r->revert_view = -1;
	call->priv = r;
	call->cleanup = session_request_cleanup;
	request = fy_assoc(call->gb, request, "op", fy_value(call->gb, op));
	request = fy_assoc(call->gb, request, "seq", 1LL);
	rc = fyai_ctl_send(fd, request, -1, 0);
	fyai_error_check(ctx, !rc, err_priv, "%s: cannot reach the supervisor of the session: %s",
			 call->path, strerror(-rc));
	rc = fyai_event_add_fd(fyai_ctx_loop(ctx), fd, FYAIEV_READ, session_reply, r, &r->source);
	fyai_error_check(ctx, !rc, err_priv, "%s: cannot wait for the supervisor of the session",
			 call->path);
	return FYAI_CMD_PENDING;
err_priv:
	session_request_cleanup(call);
err:
	return -1;
}

/* Apply the changes of the session to the project. */
int fyai_cmd_session_push(struct fyai_cmd_call *call, fy_generic *result)
{
	(void)result;
	return session_request(call, "push",
			       fy_mapping(call->gb, "dry_run", fyai_cmd_arg_bool(call, "dry_run"),
					  "paths", fy_get(call->args, "paths", fy_seq_empty)),
			       false);
}

/* Replace the view with the project as it is now, and start the session again on it. */
int fyai_cmd_session_pull(struct fyai_cmd_call *call, fy_generic *result)
{
	(void)result;
	return session_request(call, "pull",
			       fy_mapping(call->gb, "discard", fyai_cmd_arg_bool(call, "discard")),
			       true);
}

struct profile_list {
	struct fy_generic_builder *gb;
	const char *current;
	fy_generic names;
};

static void profile_list_add(void *arg, const char *name, const char *desc)
{
	struct profile_list *l = arg;

	(void)desc;
	l->names = fy_append(l->gb, l->names, fy_stringf(l->gb, "%s%s", name,
			     !strcmp(name, l->current) ? " (current)" : ""));
}

static fy_generic layer_flow(struct fy_generic_builder *gb, fy_generic layers)
{
	fy_generic text = fy_value(gb, "["), e;
	const char *t, *name;

	fy_foreach(e, layers) {
		t = fy_castp(&text, "");
		name = fy_castp(&e, "");
		text = fy_stringf(gb, "%s%s'%s'", t, t[1] ? ", " : "", name);
	}
	t = fy_castp(&text, "");
	return fy_stringf(gb, "%s]", t);
}

/*
 * Select the sandbox profile of the session by name, or list the profiles. The
 * profile is stored, with the view of the session that it asks for, and the
 * session starts again to apply it. Outside a view the session runs this program
 * again. In a view the supervisor does it: it applies the view to the project
 * first, refuses when a path conflicts, and starts the session again in a view
 * or outside one. The credential transport is not changed.
 */
int fyai_cmd_session_profile(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	struct fyai_cfg *cfg = ctx->cfg;
	const char *name = fyai_cmd_arg_str(call, "name");
	struct profile_list list = { .gb = call->gb,
		.current = cfg->sandbox_profile ? cfg->sandbox_profile : FYAI_SANDBOX_PROFILE_NONE };
	bool in_view = preset_in_view(ctx), was_view = preset_view_session(ctx);
	bool pview = false, want_view;
	const char *c, *note = NULL, *tnote, *old = list.current;
	fy_generic none, policy, root, layers, kept, dropped, e, flow;
	struct session_request *r;
	int rc;

	list.names = fy_sequence(call->gb);
	if (name) {
		/*
		 * The layers of the session were chosen for the profile it had, and
		 * one that opens access must not outlive it. The credential
		 * transport is not such access.
		 */
		layers = fy_get(cfg->config_doc, "sandbox_layer", fy_seq_empty);
		kept = fy_sequence(call->gb);
		dropped = fy_sequence(call->gb);
		fy_foreach(e, layers) {
			if (fyai_sandbox_layer_transport_only(cfg, cfg->config_doc,
							      fy_castp(&e, "")))
				kept = fy_append(call->gb, kept, e);
			else
				dropped = fy_append(call->gb, dropped, e);
		}
		root = fy_assoc(cfg->gb, cfg->config_doc, fy_value(cfg->gb, "sandbox_layer"),
				fy_value(cfg->gb, kept));
		for (c = name; *c; c++)
			fyai_error_check(ctx, isalnum((unsigned char)*c) || *c == '_' ||
					 *c == '-', err,
					 "profile: '%s' is not a profile name", name);
		if (strcmp(name, FYAI_SANDBOX_PROFILE_NONE)) {
			policy = fyai_sandbox_profile_policy(cfg, root, name);
			fyai_error_check(ctx, fy_is_valid(policy), err,
					 "profile: could not select '%s'", name);
			pview = fy_get(policy, "view", false);
		}
		/* A session in a view cannot make another: the supervisor decides. */
		want_view = pview && (in_view || fyai_view_session_available(ctx));
		if (pview && !want_view)
			fyai_warning(ctx, "profile '%s' asks for a view of the session, which "
				     "this host cannot make: the tools are confined, and the "
				     "session runs in the project", name);
		if (strcmp(name, old) || want_view != (in_view || was_view) ||
		    fy_len(dropped)) {
			/* A restart follows, and it ends the live work. */
			if (preset_idle(call) ||
			    preset_transport(call, root, name,
					     in_view && want_view, &tnote))
				return -1;
			rc = preset_set(call, "sandbox_profile", fy_sprintfa("'%s'", name));
			if (!rc && fy_len(dropped)) {
				flow = layer_flow(call->gb, kept);
				rc = preset_set(call, "sandbox_layer", fy_castp(&flow, ""));
			}
			if (!rc && want_view != was_view)
				rc = preset_set(call, "view/isolate_session",
						want_view ? "true" : "false");
			if (rc || preset_commit(call, in_view))
				return -1;
			if (in_view) {
				rc = session_request(call, "restart",
						     fy_mapping(call->gb, "view", want_view), true);
				if (rc == FYAI_CMD_PENDING && (r = call->priv)) {
					r->revert_profile = strdup(old);
					r->revert_view = was_view;
					if (fy_len(dropped)) {
						flow = layer_flow(call->gb, layers);
						r->revert_layer = strdup(fy_castp(&flow, ""));
					}
				}
				return rc;
			}
			if (!cfg->reload_branch && fyai_cmd_reload(call, &none))
				fyai_warning(ctx, "sandbox_profile is stored; it applies after the next restart");
			else
				note = tnote ? tnote : "restarting to apply the profile";
			if (note && fy_len(dropped)) {
				flow = fyai_skill_join(call->gb, dropped, ", ");
				note = fy_gb_intern_string(call->gb, fy_sprintfa("%s; removed the "
					"layers of the session: %s", note, fy_castp(&flow, "")));
			}
		}
		list.current = name;
	}
	fyai_sandbox_profile_names(cfg, cfg->config_doc, profile_list_add, &list);
	*result = fy_mapping(call->gb, "profile", list.current,
			     "available", fyai_skill_join(call->gb, list.names, ", "));
	if (note)
		*result = fy_assoc(call->gb, *result, "note", fy_value(call->gb, note));
	return 0;
err:
	return -1;
}

/* The sequence @layers as a YAML flow sequence of quoted names, in @gb. */

static bool layer_listed(fy_generic layers, const char *name)
{
	fy_generic e;

	fy_foreach(e, layers)
		if (fy_equal(e, name))
			return true;
	return false;
}

static void layer_list_add(void *arg, const char *name, const char *desc)
{
	struct profile_list *l = arg;

	(void)desc;
	l->names = fy_append(l->gb, l->names, fy_value(l->gb, name));
}

enum layer_op {
	LAYER_LIST,
	LAYER_ADD,
	LAYER_REMOVE,
	LAYER_CLEAR,
};

/*
 * List or change the layers of the session, `sandbox_layer`. A change stores
 * the list and starts the session again, as `/session sandbox profile` does.
 */
static int session_layer(struct fyai_cmd_call *call, enum layer_op op,
			 fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	struct fyai_cfg *cfg = ctx->cfg;
	const char *note = NULL, *name, *tnote;
	struct profile_list all = { .gb = call->gb, .current = "" };
	fy_generic old = fy_get(cfg->config_doc, "sandbox_layer", fy_seq_empty);
	fy_generic names = fy_get(call->args, "names", fy_seq_empty);
	fy_generic next = fy_sequence(call->gb), e, root, policy, none;
	fy_generic flow;
	bool in_view = preset_in_view(ctx), was_view = preset_view_session(ctx);
	bool pview, want_view;
	struct session_request *r;
	int rc;

	if (!fy_is_sequence(old))
		old = fy_sequence(call->gb);
	if (op == LAYER_REMOVE) {
		fy_foreach(name, names)
			fyai_error_check(ctx, layer_listed(old, name), err,
					 "layer: '%s' is not a layer of the session", name);
	}
	if (op != LAYER_CLEAR) {
		fy_foreach(e, old)
			if (op != LAYER_REMOVE || !layer_listed(names, fy_castp(&e, "")))
				next = fy_append(call->gb, next, e);
	}
	if (op == LAYER_ADD) {
		fy_foreach(name, names)
			if (!layer_listed(next, name))
				next = fy_append(call->gb, next, fy_value(call->gb, name));
	}

	if (op != LAYER_LIST && !fy_equal(next, old)) {
		/* Compose the new list with the profile before the store. */
		pview = false;
		root = fy_assoc(cfg->gb, cfg->config_doc, fy_value(cfg->gb, "sandbox_layer"),
				fy_value(cfg->gb, next));
		if (cfg->sandbox_profile) {
			policy = fyai_sandbox_profile_policy(cfg, root, cfg->sandbox_profile);
			fyai_error_check(ctx, fy_is_valid(policy), err,
					 "layer: could not apply the layers to the profile '%s'",
					 cfg->sandbox_profile);
			pview = fy_get(policy, "view", false);
		} else {
			fyai_warning(ctx, "layer: the session has no sandbox: of the layers, "
				     "only the credential transport applies until a profile "
				     "is selected");
		}
		want_view = pview && (in_view || fyai_view_session_available(ctx));
		if (preset_idle(call) ||
		    preset_transport(call, root, cfg->sandbox_profile,
				     in_view && want_view, &tnote))
			return -1;
		flow = layer_flow(call->gb, next);
		rc = preset_set(call, "sandbox_layer", fy_castp(&flow, ""));
		if (!rc && want_view != was_view)
			rc = preset_set(call, "view/isolate_session", want_view ? "true" : "false");
		if (rc || preset_commit(call, in_view))
			return -1;
		if (in_view) {
			rc = session_request(call, "restart",
					     fy_mapping(call->gb, "view", want_view), true);
			if (rc == FYAI_CMD_PENDING && (r = call->priv)) {
				flow = layer_flow(call->gb, old);
				r->revert_layer = strdup(fy_castp(&flow, ""));
				r->revert_view = was_view;
			}
			return rc;
		}
		if (!cfg->reload_branch && fyai_cmd_reload(call, &none))
			fyai_warning(ctx, "sandbox_layer is stored; it applies after the next restart");
		else
			note = tnote ? tnote : "restarting to apply the layers";
	}
	all.names = fy_sequence(call->gb);
	fyai_sandbox_layer_names(cfg, cfg->config_doc, layer_list_add, &all);
	*result = fy_mapping(call->gb,
			     "layers", op == LAYER_LIST && fy_len(old) ? fyai_skill_join(call->gb, old, ", ") :
				       op != LAYER_LIST && fy_len(next) ? fyai_skill_join(call->gb, next, ", ") :
				       fy_value(call->gb, "none"),
			     "profile", cfg->sandbox_profile ? cfg->sandbox_profile :
							      FYAI_SANDBOX_PROFILE_NONE,
			     "available", fyai_skill_join(call->gb, all.names, ", "));
	if (note)
		*result = fy_assoc(call->gb, *result, "note", fy_value(call->gb, note));
	return 0;
err:
	return -1;
}

int fyai_cmd_session_layer_list(struct fyai_cmd_call *call, fy_generic *result)
{
	return session_layer(call, LAYER_LIST, result);
}

int fyai_cmd_session_layer_add(struct fyai_cmd_call *call, fy_generic *result)
{
	return session_layer(call, LAYER_ADD, result);
}

int fyai_cmd_session_layer_remove(struct fyai_cmd_call *call, fy_generic *result)
{
	return session_layer(call, LAYER_REMOVE, result);
}

int fyai_cmd_session_layer_clear(struct fyai_cmd_call *call, fy_generic *result)
{
	return session_layer(call, LAYER_CLEAR, result);
}
