/*
 * fyai_display.c - conversation views and interactive presentation
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#define FYAI_MODULE FYAIEM_DISPLAY

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <limits.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "fyai_auth_util.h"
#include "fyai_patch.h"
#include "fyai_cost.h"
#include "fyai_branch.h"
#include "fyai_diff.h"
#include "fyai_render.h"
#include "fyai_session.h"
#include "fyai_config.h"
#include "fyai_display.h"
#include "fyai_screen.h"
#include "fyai_event_fmt.h"
#include "fyai_gfx.h"
#include "fyai_imgconv.h"
#include "fyai_tool_meter.h"
#include "fyai_tool_registry.h"
#include "fyai_markdown.h"
#include "fyai_media.h"
#include "fyai_output.h"
#include "fyai_mdimage.h"
#include "fyai_provider.h"
#include "fyai_sink.h"
#include "fyai_storage.h"
#include "fyai_terminal.h"
#include "fyai_tools.h"
#include "fyai_textual.h"
#include "fyai_ui.h"
#include "fyai_turn.h"

static void fyai_print_user_turn(struct fyai_ctx *ctx, const char *line,
				 bool live);

/* Prose must not contain a directive opener at column zero. */
/* Return the opener length and its escape run length. */
static size_t fyai_export_opener_len(const char *p, size_t *runp)
{
	const char *run;
	const char *tail;

	if (strncmp(p, FYAI_TEXTUAL_PREFIX, FYAI_TEXTUAL_PREFIX_LEN))
		return 0;
	run = p + FYAI_TEXTUAL_PREFIX_LEN;
	tail = run;
	while (*tail == 'x')
		tail++;
	/* Count the run before the separator is consumed. */
	*runp = (size_t)(tail - run);
	if (tail > run) {
		if (*tail != '-')
			return 0;
		tail++;
	}
	if (strncmp(tail, FYAI_TEXTUAL_TAIL, FYAI_TEXTUAL_TAIL_LEN))
		return 0;
	return (size_t)(tail - p) + FYAI_TEXTUAL_TAIL_LEN;
}

static void fyai_export_escaped_opener(FILE *fp, const char *opener,
				       size_t len, size_t run)
{
	fwrite(FYAI_TEXTUAL_PREFIX, 1, FYAI_TEXTUAL_PREFIX_LEN, fp);
	/* Extend the run by one x; a zero-length run also needs its separator. */
	fputc('x', fp);
	if (!run)
		fputc('-', fp);
	fwrite(opener + FYAI_TEXTUAL_PREFIX_LEN, 1,
	       len - FYAI_TEXTUAL_PREFIX_LEN, fp);
}

/* Insert one 'x' into an opener at column zero. */
static void fyai_export_body(FILE *fp, const char *text)
{
	const char *p, *start;
	size_t len;
	size_t run;
	bool at_column_zero;

	at_column_zero = true;
	for (p = text, start = text; *p; ) {
		len = 0;
		run = 0;
		if (!at_column_zero) {
			at_column_zero = *p == '\n';
			p++;
			continue;
		}
		len = fyai_export_opener_len(p, &run);
		if (!len) {
			at_column_zero = false;
			continue;
		}
		fwrite(start, 1, (size_t)(p - start), fp);
		fyai_export_escaped_opener(fp, p, len, run);
		p += len;
		start = p;
		at_column_zero = false;
	}
	fwrite(start, 1, (size_t)(p - start), fp);
}

/* Normalize the role without converting generic strings to temporary pointers. */
static fy_generic fyai_export_role(fy_generic message)
{
	fy_generic role;
	fy_generic type;

	role = fy_get(message, "role", fy_invalid);
	if (fy_is_string(role) && fy_len(role))
		return role;
	type = fy_get(message, "type", fy_invalid);
	if (fy_equal(type, "message"))
		return fy_value("assistant");
	if (fyai_item_type_is_call(type))
		return fy_value("tool_call");
	if (fyai_item_type_is_call_output(type))
		return fy_value("tool_result");
	return fy_value("item");
}

/*
 * A tool result is a separate canonical message, and a turn ends between a
 * call and its result whenever the model stops to run the tool. The export
 * joins the two into one directive, so nothing in the file has to name a call:
 * no ordinal to renumber and no position to preserve under a merge. This table
 * holds the results, collected before emission because the result of a call is
 * written after it in the message stream.
 */
struct fyai_export_call {
	char *id;
	fy_generic output;
};

struct fyai_export_calls {
	struct fyai_export_call *items;
	size_t count;
	size_t capacity;
};

struct fyai_export_entries {
	fy_generic *items;
	size_t count;
	size_t capacity;
};

static void fyai_export_calls_cleanup(struct fyai_export_calls *calls)
{
	size_t i;

	for (i = 0; i < calls->count; i++)
		free(calls->items[i].id);
	free(calls->items);
}

static int fyai_export_call_add(struct fyai_ctx *ctx,
				struct fyai_export_calls *calls,
				const char *id, fy_generic output)
{
	struct fyai_export_call *items;
	size_t capacity;
	char *copy;

	if (!id || !*id)
		return 0;
	if (calls->count == calls->capacity) {
		capacity = calls->capacity ? calls->capacity * 2 : 8;
		items = realloc(calls->items, capacity * sizeof(*items));
		fyai_error_check(ctx, items, err, "export: out of memory");
		calls->items = items;
		calls->capacity = capacity;
	}
	copy = strdup(id);
	fyai_error_check(ctx, copy, err, "export: out of memory");
	calls->items[calls->count].id = copy;
	calls->items[calls->count++].output = output;
	return 0;
err:
	return -1;
}

/* The result recorded for @id, or fy_invalid when the call has none. */
static fy_generic fyai_export_call_find(const struct fyai_export_calls *calls,
					const char *id)
{
	size_t i;

	if (!id || !*id)
		return fy_invalid;
	for (i = 0; i < calls->count; i++)
		if (!strcmp(calls->items[i].id, id))
			return calls->items[i].output;
	return fy_invalid;
}

/* The result carried by @message, whichever grammar produced it. */
static fy_generic fyai_export_result_of(fy_generic message)
{
	fy_generic result;

	result = fy_get(message, "output", fy_invalid);
	if (fy_is_valid(result))
		return result;
	return fy_get(message, "content", fy_invalid);
}

static fy_generic fyai_export_result_id(fy_generic message)
{
	fy_generic type;

	type = fy_get(message, "type", fy_invalid);
	if (fyai_item_type_is_call_output(type))
		return fy_get(message, "call_id");
	return fy_invalid;
}

/* Record every tool result in @messages against the call it answers. */
static int fyai_export_collect_results(struct fyai_ctx *ctx,
				       struct fyai_export_calls *calls,
				       fy_generic messages)
{
	fy_generic message;
	fy_generic gid;
	fy_generic result;
	int rc;

	fy_foreach(message, messages) {
		gid = fyai_export_result_id(message);
		if (fy_is_invalid(gid))
			continue;
		result = fyai_export_result_of(message);
		fyai_error_check(ctx, fy_is_valid(result) &&
				 !fy_is_null(result), err,
				 "export: a tool result has no output");
		rc = fyai_export_call_add(ctx, calls, fy_castp(&gid, ""), result);
		fyai_error_check(ctx, !rc, err, "export: cannot record a tool result");
	}
	return 0;
err:
	return -1;
}

static void fyai_export_entries_cleanup(struct fyai_export_entries *entries)
{
	free(entries->items);
}

static int fyai_export_entry_add(struct fyai_ctx *ctx,
				 struct fyai_export_entries *entries,
				 fy_generic entry)
{
	fy_generic *items;
	size_t capacity;

	if (entries->count == entries->capacity) {
		capacity = entries->capacity ? entries->capacity * 2 : 16;
		items = realloc(entries->items, capacity * sizeof(*items));
		fyai_error_check(ctx, items, err, "export: out of memory");
		entries->items = items;
		entries->capacity = capacity;
	}
	entries->items[entries->count++] = entry;
	return 0;
err:
	return -1;
}

/* Emit a YAML directive. */
static int fyai_export_directive_flags(struct fyai_ctx *ctx, FILE *fp,
				       fy_generic map,
				       enum fy_op_emit_flags flags)
{
	struct fy_generic_builder *gb = ctx->transient->gb;
	fy_generic_sized_string text;
	fy_generic emitted;

	emitted = fy_gb_emit(gb, map, flags, NULL);
	fyai_error_check(ctx, fy_is_valid(emitted), err,
			 "export: cannot format a directive");
	text = fy_castp(&emitted, fy_szstr_empty);
	fputs(FYAI_TEXTUAL_OPEN "\n", fp);
	fwrite(text.data, 1, text.size, fp);
	if (text.size && text.data[text.size - 1] != '\n')
		fputc('\n', fp);
	fputs(FYAI_TEXTUAL_CLOSE "\n", fp);
	return 0;
err:
	return -1;
}

static int fyai_export_directive(struct fyai_ctx *ctx, FILE *fp,
				 fy_generic map)
{
	return fyai_export_directive_flags(ctx, fp, map, FYAI_YAML_EMIT_FLAGS);
}

/* Flatten a configuration into slash paths. */
static fy_generic fyai_export_config_flatten(struct fy_generic_builder *gb,
					     const char *prefix, fy_generic value,
					     fy_generic out)
{
	char path[512];
	fy_generic key;
	fy_generic val;

	fy_foreach_key_value(key, val, value) {
		if (!fy_is_string(key))
			continue;
		snprintf(path, sizeof(path), "%s%s%s", prefix, *prefix ? "/" : "",
			 fy_castp(&key, ""));
		if (fy_is_mapping(val) && !fy_empty(val))
			out = fyai_export_config_flatten(gb, path, val, out);
		else
			out = fy_assoc(gb, out, path, val);
	}
	return out;
}

/*
 * The highest path of @path that @store no longer holds. A member removed
 * whole is one removal: its leaves removed one at a time leave an empty
 * mapping behind, which is not the absent member.
 */
static fy_generic fyai_export_removed_root(struct fy_generic_builder *gb,
					   fy_generic store, const char *path)
{
	char prefix[512];
	const char *slash;
	size_t len;

	for (slash = strchr(path, '/'); slash; slash = strchr(slash + 1, '/')) {
		len = (size_t)(slash - path);
		if (len >= sizeof(prefix))
			break;
		memcpy(prefix, path, len);
		prefix[len] = '\0';
		if (fy_is_invalid(fy_get_at_pathstr(store, prefix)))
			return fy_value(gb, prefix);
	}
	return fy_value(gb, path);
}

/* Return the slash-path changes from @previous to @store. */
static fy_generic fyai_export_store_delta(struct fy_generic_builder *gb,
					  fy_generic store, fy_generic previous)
{
	fy_generic old_flat;
	fy_generic new_flat;
	fy_generic delta;
	fy_generic key;
	fy_generic val;

	old_flat = fyai_export_config_flatten(gb, "", previous, fy_map_empty);
	new_flat = fyai_export_config_flatten(gb, "", store, fy_map_empty);
	delta = fy_map_empty;
	fy_foreach_key_value(key, val, new_flat) {
		if (!fy_equal(fy_get(old_flat, key, fy_invalid), val))
			delta = fy_assoc(gb, delta, key, val);
	}
	fy_foreach(key, old_flat) {
		if (fy_is_invalid(fy_get(new_flat, key, fy_invalid)))
			delta = fy_assoc(gb, delta,
					 fyai_export_removed_root(gb, store,
						fy_castp(&key, "")),
					 fy_null);
	}
	return delta;
}

/*
 * The store members that a conversation carries to another arena. The
 * directory, creation time, provenance and conversation ID belong to this
 * arena. Import does not copy them.
 */
static fy_generic fyai_export_store_portable(struct fy_generic_builder *gb,
					     fy_generic store)
{
	static const char *const local[] = {
		"cwd", "created", "agent", "import", "conversation_id",
	};
	size_t i;

	if (!fy_is_mapping(store))
		return fy_map_empty;
	for (i = 0; i < sizeof(local) / sizeof(local[0]); i++) {
		if (fy_is_valid(fy_get(store, local[i], fy_invalid)))
			store = fy_disassoc(gb, store, local[i]);
	}
	return store;
}

static int fyai_export_store(struct fyai_ctx *ctx, FILE *fp,
			     fy_generic store, fy_generic previous)
{
	struct fy_generic_builder *gb = ctx->transient->gb;
	fy_generic delta;
	int rc;

	/* Emit the complete first store and later changes. */
	if (fy_is_invalid(previous)) {
		rc = fyai_export_directive(ctx, fp,
			fy_mapping(gb, "kind", "store", "store", store));
		fyai_error_check(ctx, !rc, err,
				 "export: cannot write the branch store");
		fputs("## Store\n\n", fp);
		return 0;
	}
	if (store.v == previous.v || fy_equal(store, previous))
		return 0;
	delta = fyai_export_store_delta(gb, store, previous);
	if (!fy_generic_mapping_get_pair_count(delta))
		return 0;
	rc = fyai_export_directive(ctx, fp,
		fy_mapping(gb, "kind", "store-update", "store-update", delta));
	fyai_error_check(ctx, !rc, err,
			 "export: cannot write a branch store update");
	fputs("## Store update\n\n", fp);
	return 0;
err:
	return -1;
}

/* Emit a tool call with its result. */
static int fyai_export_tool_call(struct fyai_ctx *ctx, FILE *fp,
				 const struct fyai_export_calls *calls,
				 const char *id, const char *name,
				 fy_generic args)
{
	struct fy_generic_builder *gb = ctx->transient->gb;
	fy_generic description;
	fy_generic result;
	fy_generic map;
	const char *desc;
	int rc;

	map = fy_mapping(gb, "kind", "tool_call", "tool", name,
			 "arguments", args);
	/* An interrupted turn can hold a call that never got an answer. */
	result = fyai_export_call_find(calls, id);
	if (fy_is_valid(result))
		map = fy_assoc(gb, map, "result", result);
	rc = fyai_export_directive(ctx, fp, map);
	fyai_error_check(ctx, !rc, err, "export: cannot write a tool call");
	description = fy_get(args, "description");
	desc = fy_castp(&description, "");
	fprintf(fp, "### %s%s%s\n\n", name, *desc ? " — " : "", desc);
	return 0;
err:
	return -1;
}

/* Emit a publish or turn boundary. */
static int fyai_export_marker(struct fyai_ctx *ctx, FILE *fp,
			      const char *kind)
{
	return fyai_export_directive(ctx, fp,
		fy_mapping(ctx->transient->gb, "kind", kind));
}

/* Emit a compaction operation without its provider output. */
static int fyai_export_compact(struct fyai_ctx *ctx, FILE *fp,
			       fy_generic instructions)
{
	struct fy_generic_builder *gb = ctx->transient->gb;
	fy_generic map;
	int rc;

	map = fy_mapping(gb, "kind", "compact");
	if (fy_is_string(instructions))
		map = fy_assoc(gb, map, "instructions", instructions);
	rc = fyai_export_directive(ctx, fp, map);
	fyai_error_check(ctx, !rc, err, "export: cannot write a compaction");
	fputs("## Compaction\n\n", fp);
	return 0;
err:
	return -1;
}

static const char *fyai_export_turn_heading(const char *role)
{
	if (!strcmp(role, "assistant"))
		return "Assistant";
	if (!strcmp(role, "user"))
		return "User";
	if (!strcmp(role, "system"))
		return "System";
	return role;
}

static int fyai_export_message(struct fyai_ctx *ctx, FILE *fp,
			       const char *role, const char *text,
			       fy_generic content)
{
	struct fy_generic_builder *gb = ctx->transient->gb;
	enum fy_op_emit_flags flags;
	fy_generic directive, part;
	int rc;

	directive = fy_mapping(gb, "kind", "message", "role", role);
	flags = FYAI_YAML_EMIT_FLAGS;
	/*
	 * The directive carries the whole content of a message with an image,
	 * bytes included, so an import needs nothing but the document. The
	 * bytes are !!binary lines that fit the width; the prose names them.
	 */
	if (fyai_media_content_has_attachments(content)) {
		fy_foreach(part, content) {
			fyai_error_check(ctx, !fyai_media_part_is_image(part) ||
					 fyai_media_part_has_bytes(part), err,
					 "export: an image part carries no bytes");
		}
		directive = fy_assoc(gb, directive, "content", content);
		flags = (flags & ~FYOPEF_WIDTH(FYOPEF_WIDTH_MASK)) |
			FYOPEF_WIDTH_80;
	}
	rc = fyai_export_directive_flags(ctx, fp, directive, flags);
	fyai_error_check(ctx, !rc, err, "export: cannot write a message");
	fprintf(fp, "## %s\n\n", fyai_export_turn_heading(role));
	fyai_export_body(fp, text);
	if (*text && text[strlen(text) - 1] != '\n')
		fputc('\n', fp);
	fputc('\n', fp);
	return 0;
err:
	return -1;
}

static int fyai_export_turn_messages(struct fyai_ctx *ctx, FILE *fp,
				     const struct fyai_export_calls *calls,
				     fy_generic messages)
{
	struct fy_generic_builder *gb = ctx->transient->gb;
	fy_generic message, content;
	fy_generic args, gid, gname, role;
	const char *role_text, *text, *args_text;
	bool assistant_open = false;
	int rc;

	fy_foreach(message, messages) {
		if (fy_equal(fy_get(message, "type"), "function_call")) {
			if (!assistant_open) {
				rc = fyai_export_message(ctx, fp, "assistant", "",
							 fy_invalid);
				fyai_error_check(ctx, !rc, err,
						 "export: cannot write a message");
				assistant_open = true;
			}
			gid = fy_get(message, "call_id");
			gname = fy_get(message, "name");
			args_text = fy_get(message, "arguments", "{}");
			args = fyut_parse_json_string(gb, args_text);
			rc = fyai_export_tool_call(ctx, fp, calls,
				fy_castp(&gid, ""), fy_castp(&gname, "tool"), args);
			fyai_error_check(ctx, !rc, err,
					 "export: cannot write a tool call");
			continue;
		}
		if (fy_equal(fy_get(message, "type"), "shell_call")) {
			if (!assistant_open) {
				rc = fyai_export_message(ctx, fp, "assistant", "",
							 fy_invalid);
				fyai_error_check(ctx, !rc, err,
						 "export: cannot write a message");
				assistant_open = true;
			}
			gid = fy_get(message, "call_id");
			args = fy_mapping(gb, "command",
				fy_get_at_path(gb, message, "action", "commands", 0));
			rc = fyai_export_tool_call(ctx, fp, calls,
				fy_castp(&gid, ""), "shell", args);
			fyai_error_check(ctx, !rc, err,
					 "export: cannot write a tool call");
			continue;
		}
		if (fy_is_valid(fyai_export_result_id(message)))
			continue;

		role = fyai_export_role(message);
		role_text = fy_castp(&role, "item");
		if (fy_equal(role, "assistant")) {
			content = fy_get(message, "content", fy_invalid);
			if (fy_is_string(content) && *fy_castp(&content, "")) {
				rc = fyai_export_message(ctx, fp, role_text,
						      fy_castp(&content, ""),
						      fy_invalid);
				fyai_error_check(ctx, !rc, err,
						 "export: cannot write a message");
				assistant_open = true;
			}
		}
		if (fy_equal(role, "tool_result"))
			continue;
		content = fy_get(message, "content", fy_invalid);
		if (fy_is_string(content))
			text = fy_castp(&content, "");
		else if (fy_equal(fy_get(message, "type"), "message") ||
			 fyai_media_content_has_attachments(content)) {
			/*
			 * The words of the message, then one reference line per
			 * attachment; the bytes are in the directive.
			 */
			content = fyai_media_text_references(gb, content);
			text = fy_castp(&content, "");
		} else
			text = "";
		if (fy_not_equal(role, "tool_call") && fy_not_equal(role, "item") &&
		    !(assistant_open && fy_equal(role, "assistant") &&
		      fy_is_invalid(fy_get(message, "type")))) {
			rc = fyai_export_message(ctx, fp, role_text, text,
						 fy_get(message, "content"));
			fyai_error_check(ctx, !rc, err,
					 "export: cannot write a message");
			if (fy_equal(role, "assistant"))
				assistant_open = true;
		}
	}
	return 0;
err:
	return -1;
}

/*
 * Write the branch ending at @start, a ref-log entry, to @fp. @what names the
 * destination in a diagnostic.
 */
static int fyai_export_write(struct fyai_ctx *ctx, FILE *fp, const char *what,
			     fy_generic start)
{
	struct fyai_turn_stack stack;
	struct fy_generic_builder *gb;
	struct fyai_export_calls calls;
	struct fyai_export_entries entries;
	struct fyai_branch branch;
	fy_generic messages;
	size_t i, entry_index;
	int rc;
	fy_generic entry;
	fy_generic previous_store;
	fy_generic store;
	fy_generic previous_head;
	fy_generic meta;
	bool decoded;
	bool done = false;

	memset(&stack, 0, sizeof(stack));
	memset(&calls, 0, sizeof(calls));
	memset(&entries, 0, sizeof(entries));
	gb = ctx->transient->gb;
	assert(gb);
	rc = fyai_export_directive(ctx, fp,
		fy_mapping(gb, "format", 2LL, "kind", "conversation"));
	fyai_error_check(ctx, !rc, out, "export: cannot write the document header");
	fputc('\n', fp);
	for (entry = start; fy_is_valid(entry); entry = branch.prev) {
		decoded = fyai_branch_decode(entry, &branch);
		fyai_error_check(ctx, decoded, out,
				 "export: cannot read branch history");
		rc = fyai_export_entry_add(ctx, &entries, entry);
		fyai_error_check(ctx, !rc, out, "export: out of memory");
	}
	/* Collect results before their earlier calls are emitted. */
	previous_head = fy_invalid;
	for (entry_index = entries.count; entry_index-- > 0; ) {
		decoded = fyai_branch_decode(entries.items[entry_index], &branch);
		fyai_error_check(ctx, decoded, out,
			"export: cannot read branch history");
		rc = fyai_turn_stack_init(&stack, branch.head, previous_head);
		fyai_error_check(ctx, !rc, out, "export: cannot read conversation");
		for (i = 0; i < stack.count; i++) {
			messages = fy_get(stack.items[i], "messages", fy_seq_empty);
			rc = fyai_export_collect_results(ctx, &calls, messages);
			fyai_error_check(ctx, !rc, out, "export: out of memory");
		}
		fyai_turn_stack_cleanup(&stack);
		previous_head = branch.head;
	}
	previous_store = fy_invalid;
	previous_head = fy_invalid;
	for (entry_index = entries.count; entry_index-- > 0; ) {
		decoded = fyai_branch_decode(entries.items[entry_index], &branch);
		fyai_error_check(ctx, decoded, out,
			"export: cannot read branch history");
		rc = fyai_export_marker(ctx, fp, "publish");
		fyai_error_check(ctx, !rc, out, "export: cannot write a boundary");
		fputs("## Publish\n\n", fp);
		store = fyai_export_store_portable(ctx->transient->gb,
						   branch.store);
		fyai_error_check(ctx, fy_is_valid(store), out,
				 "export: cannot read the branch store");
		rc = fyai_export_store(ctx, fp, store, previous_store);
		fyai_error_check(ctx, !rc, out,
				 "export: cannot format the branch store");
		rc = fyai_turn_stack_init(&stack, branch.head, previous_head);
		fyai_error_check(ctx, !rc, out, "export: cannot read conversation");
		for (i = 0; i < stack.count; i++) {
			messages = fy_get(stack.items[i], "messages", fy_seq_empty);
			meta = fyai_turn_meta(stack.items[i]);
			/* Replace provider compaction output with its operation. */
			if (fy_is_valid(fy_get(meta, "compacted_from",
						       fy_invalid))) {
				rc = fyai_export_compact(ctx, fp,
					fy_get(meta, "compact_instructions",
					       fy_invalid));
				fyai_error_check(ctx, !rc, out,
					"export: cannot write a compaction");
				continue;
			}
			rc = fyai_export_marker(ctx, fp, "turn");
			fyai_error_check(ctx, !rc, out, "export: cannot write a turn");
			fputs("## Turn\n\n", fp);
			rc = fyai_export_turn_messages(ctx, fp, &calls, messages);
			fyai_error_check(ctx, !rc, out, "export: cannot write a turn");
		}
		fyai_turn_stack_cleanup(&stack);
		previous_store = store;
		previous_head = branch.head;
	}
	rc = ferror(fp) ? -1 : 0;
	fyai_error_check(ctx, !rc, out, "export: cannot write %s", what);
	done = true;
out:
	fyai_export_calls_cleanup(&calls);
	fyai_export_entries_cleanup(&entries);
	fyai_turn_stack_cleanup(&stack);
	return done ? 0 : -1;
}

int fyai_export_view(struct fyai_ctx *ctx, const char *path,
		     const char *ref)
{
	const char *what;
	fy_generic start;
	FILE *fp;
	int rc;

	/* A reference names the ref-log entry that the export ends at. */
	start = ctx->bstate->prev;
	if (ref && fyai_resolve_ref_entry(ctx, ref, &start))
		return -1;
	/* No path is stdout, so an export composes with a pipe by default. */
	what = path ? path : "standard output";
	if (path) {
		fp = fopen(path, "wb");
		fyai_error_check(ctx, fp, err, "export: cannot write %s", path);
	} else {
		fp = stdout;
	}
	rc = fyai_export_write(ctx, fp, what, start);
	if (fp == stdout) {
		if (fflush(fp))
			rc = -1;
	} else if (fclose(fp)) {
		rc = -1;
	}
	fyai_error_check(ctx, !rc, err, "export: cannot write %s", what);
	return 0;
err:
	return -1;
}

/* Write the export of @ref to a heap string; NULL with a diagnostic. */
static char *fyai_export_text(struct fyai_ctx *ctx, const char *ref,
			      size_t *lenp)
{
	fy_generic start;
	char *buf = NULL;
	size_t size = 0;
	FILE *fp;
	int rc;

	if (fyai_resolve_ref_entry(ctx, ref, &start))
		return NULL;
	fp = open_memstream(&buf, &size);
	fyai_error_check(ctx, fp, err, "diff: could not allocate the export "
			 "of %s", ref);
	rc = fyai_export_write(ctx, fp, ref, start);
	if (fclose(fp))
		rc = -1;
	fyai_error_check(ctx, !rc && buf, err, "diff: could not export %s",
			 ref);
	*lenp = size;
	return buf;
err:
	free(buf);
	return NULL;
}

/*
 * Write @diff with each row in the colour of its kind. The colour is the
 * foreground of the diff roles of the palette: a row keeps the background of
 * the terminal, where a wash of the theme ground would not match it.
 */
static int fyai_diff_present(struct fyai_ctx *ctx, const char *diff)
{
	const struct fyai_cfg *cfg = ctx->cfg;
	struct fyai_buf out = {0};
	const char *line, *nl, *role, *fallback;
	size_t len;
	int rc;

	rc = 0;
	for (line = diff; !rc && *line; line = nl ? nl + 1 : line + len) {
		nl = strchr(line, '\n');
		len = nl ? (size_t)(nl - line) : strlen(line);
		if (!strncmp(line, "--- ", 4) || !strncmp(line, "+++ ", 4)) {
			role = "diff.file";
			fallback = FYAI_ANSI_CYAN;
		} else if (*line == '@' || *line == '\\') {
			role = "diff.hunk";
			fallback = FYAI_ANSI_DIM;
		} else if (*line == '+') {
			role = "diff.lineno.add";
			fallback = FYAI_ANSI_GREEN;
		} else if (*line == '-') {
			role = "diff.lineno.del";
			fallback = FYAI_ANSI_RED;
		} else {
			role = NULL;
			fallback = NULL;
		}
		if (role)
			rc = fyai_buf_append(&out,
					markdown_role_on(cfg, role, fallback));
		if (!rc)
			rc = fyai_buf_append_data(&out, line, len);
		if (!rc && role)
			rc = fyai_buf_append(&out,
					markdown_role_off(cfg, role,
							  FYAI_ANSI_RESET));
		if (!rc)
			rc = fyai_buf_append(&out, "\n");
	}
	fyai_error_check(ctx, !rc, out, "diff: out of memory colouring the "
			 "diff");
	rc = fyai_sink_write(ctx->out->sink, FYAI_SINK_NOTICE, out.data ? out.data : "",
			     out.len);
out:
	free(out.data);
	return rc;
}

/* The diff view of libfymd4c, the whole diff at the width of the output. */
static int fyai_diff_view(struct fyai_ctx *ctx, const char *diff)
{
	char *out = NULL;
	size_t len;
	int rc;

	rc = markdown_diff_render(ctx->cfg, diff, strlen(diff), &out, &len);
	if (rc)
		return -1;	/* markdown_diff_render() says why */
	rc = fyai_sink_write(ctx->out->sink, FYAI_SINK_NOTICE, out, len);
	fymd_free(out);
	return rc;
}

#define FYAI_DIFF_TAB 8

/*
 * Return @diff with each tab of a hunk row replaced by blanks up to the next
 * tab stop of the file text, which starts after the one-column row marker.
 * The diff view measures a tab as one column, and a terminal places it at a
 * stop that depends on the column where the row starts: either way the row is
 * not the width the view lays out for it. The caller frees the result.
 */
static char *fyai_diff_expand_tabs(struct fyai_ctx *ctx, const char *diff)
{
	struct fyai_buf out = {0};
	const char *line, *nl, *p, *end;
	size_t len, col, pad;
	bool hunk;
	int rc;

	hunk = false;
	rc = 0;
	for (line = diff; !rc && *line; line = nl ? nl + 1 : end) {
		nl = strchr(line, '\n');
		len = nl ? (size_t)(nl - line) : strlen(line);
		end = line + len;
		if (!strncmp(line, "diff ", 5))
			hunk = false;
		else if (!strncmp(line, "@@", 2))
			hunk = true;
		if (!hunk || !(*line == ' ' || *line == '+' || *line == '-') ||
		    !memchr(line, '\t', len)) {
			rc = fyai_buf_append_data(&out, line, len);
		} else {
			rc = fyai_buf_append_data(&out, line, 1);
			col = 0;
			for (p = line + 1; !rc && p < end; p++) {
				if (*p != '\t') {
					/* Count code points, not UTF-8 continuation bytes. */
					if (((unsigned char)*p & 0xc0) != 0x80)
						col++;
					rc = fyai_buf_append_data(&out, p, 1);
					continue;
				}
				pad = FYAI_DIFF_TAB - col % FYAI_DIFF_TAB;
				col += pad;
				while (!rc && pad--)
					rc = fyai_buf_append_data(&out, " ", 1);
			}
		}
		if (!rc && nl)
			rc = fyai_buf_append_data(&out, "\n", 1);
	}
	fyai_error_check(ctx, !rc, err, "diff: out of memory expanding tabs");
	return out.data ? out.data : strdup("");
err:
	free(out.data);
	return NULL;
}

int fyai_present_diff(struct fyai_ctx *ctx, const char *diff, bool unified)
{
	char *text;
	int rc;

	if (!ctx->tty->stdout_tty || !markdown_color_enabled(ctx->cfg->color))
		return fyai_sink_write(ctx->out->sink, FYAI_SINK_NOTICE, diff,
				     strlen(diff));
	/* The unified rows are for tools: they keep the bytes of the patch. */
	if (unified || !ctx->cfg->markdown)
		return fyai_diff_present(ctx, diff);
	text = fyai_diff_expand_tabs(ctx, diff);
	if (!text)
		return -1;
	rc = fyai_diff_view(ctx, text);
	free(text);
	return rc;
}

int fyai_export_diff(struct fyai_ctx *ctx, const char *from, const char *to,
		     bool unified)
{
	char *a = NULL, *b = NULL, *diff = NULL;
	size_t alen, blen;
	int rc;

	rc = -1;
	a = fyai_export_text(ctx, from, &alen);
	if (!a)
		goto out;
	b = fyai_export_text(ctx, to, &blen);
	if (!b)
		goto out;
	rc = fyai_diff_unified(a, alen, b, blen, from, to, 3, &diff);
	fyai_error_check(ctx, !rc, out, "diff: out of memory comparing %s "
			 "and %s", from, to);
	rc = -1;
	if (!*diff) {
		fyai_result(ctx, "diff: %s and %s are the same\n", from, to);
		rc = 0;
		goto out;
	}
	rc = fyai_present_diff(ctx, diff, unified);
out:
	free(diff);
	free(b);
	free(a);
	return rc;
}

/*
 * The turns come newest first. A call on another model than the call after it
 * (@call) found no cache for the conversation: what it read at full price,
 * the cache of its model would have charged at the cache price. Add that to
 * @cost, and return true, when @older ran on another model than @call.
 */
static bool stats_model_change(struct fyai_ctx *ctx, fy_generic older,
			       fy_generic call, double *cost)
{
	struct fyai_pricing price;
	fy_generic om, cm;
	char model[128];
	long long lost;

	om = fy_get(older, "model", fy_invalid);
	cm = fy_get(call, "model", fy_invalid);
	if (!fy_is_string(om) || !fy_is_string(cm) || fy_equal(om, cm))
		return false;
	snprintf(model, sizeof(model), "%s", fy_castp(&cm, ""));
	lost = fy_get(older, "input", 0LL);
	if (lost > fy_get(call, "input", 0LL))
		lost = fy_get(call, "input", 0LL);
	lost -= fy_get(call, "cached", 0LL);
	if (lost > 0 && fyai_pricing_lookup(ctx->cfg, ctx->cfg->provider,
					    model, &price))
		*cost += (double)lost * (price.input - price.cache_read) / 1e6;
	return true;
}

fy_generic fyai_stats_data(struct fyai_ctx *ctx, struct fy_generic_builder *gb)
{
	struct fy_allocator_usage arena;
	fy_generic out;
	fy_generic cur;
	fy_generic u;
	uint64_t generation;
	unsigned int chunks;
	long long cache_write;
	long long cached;
	long long input;
	long long output;
	long long reasoning;
	long long total;
	double cost;
	double cost_est;
	double ratio;
	double arena_ratio;
	double switch_cost;
	struct fyai_usage_sum agents;
	int nagents;
	fy_generic newer;
	bool have_arena;
	int calls;
	int switches;

	memset(&arena, 0, sizeof(arena));
	have_arena = ctx->arena->durable_allocator &&
		!fy_allocator_get_usage(ctx->arena->durable_allocator, FY_ALLOC_TAG_DEFAULT,
					&arena);
	generation = ctx->arena->durable_allocator ?
		fy_allocator_generation(ctx->arena->durable_allocator) : 0;
	chunks = ctx->arena->durable_allocator ? fy_allocator_chunk_count(ctx->arena->durable_allocator) : 0;
	input = 0;
	cached = 0;
	cache_write = 0;
	output = 0;
	reasoning = 0;
	total = 0;
	cost = 0.0;
	cost_est = 0.0;
	ratio = 0.0;
	arena_ratio = 0.0;
	switch_cost = 0.0;
	calls = 0;
	switches = 0;
	newer = fy_invalid;

	fyai_turn_foreach(cur, ctx->turn->last_message) {
		u = fy_get(fyai_turn_meta(cur), "usage");
		if (fy_is_invalid(u))
			continue;
		if (stats_model_change(ctx, u, newer, &switch_cost))
			switches++;
		newer = u;
		input += fy_get(u, "input", 0);
		cached += fy_get(u, "cached", 0);
		cache_write += fy_get(u, "cache_write", 0);
		output += fy_get(u, "output", 0);
		reasoning += fy_get(u, "reasoning", 0);
		total += fy_get(u, "total", 0);
		cost += fy_get(u, "cost", 0.0);
		if (fy_get(u, "est", (_Bool)false))
			cost_est += fy_get(u, "cost", 0.0);
		calls++;
	}
	if (input)
		ratio = (double)cached * 100.0 / (double)input;
	if (have_arena && arena.total)
		arena_ratio = (double)arena.used * 100.0 / (double)arena.total;

	out = fy_null_filtered_mapping(gb,
			 "calls", calls,
			 "input", input,
			 "cached", cached,
			 "cached_percent", ratio,
			 "cache_write", cache_write,
			 "output", output,
			 "reasoning", reasoning,
			 "total", total,
			 "cost", cost,
			 "arena", have_arena ?
				fy_mapping(
					"used", arena.used,
					"free", arena.free,
					"total", arena.total,
					"used_percent", arena_ratio,
					"chunks", chunks,
					"generation", generation) :
				fy_null);
	/* Only a conversation that has them carries these. */
	fyai_usage_agents(ctx, &agents, &nagents);
	if (nagents > 0) {
		out = fy_assoc(gb, out, "agents", fy_gb_mapping(gb,
				"count", (long long)nagents,
				"calls", (long long)agents.calls,
				"total", agents.total,
				"cost", agents.cost,
				"cost_est", agents.cost_est));
		out = fy_assoc(gb, out, "cost_all", cost + agents.cost);
	}
	if (cost_est > 0.0)
		out = fy_assoc(gb, out, "cost_est", cost_est);
	if (switches > 0) {
		out = fy_assoc(gb, out, "switches", (long long)switches);
		out = fy_assoc(gb, out, "switch_cost", switch_cost);
	}

	return out;
}

/*
 * Stats keeps its own table builder rather than fyai_generic_to_markdown():
 * its cells carry currency and percent formatting, and its columns are right
 * aligned, neither of which the renderopts vocabulary expresses.
 */
static int fyai_emit_stats_markdown(struct fyai_ctx *ctx, fy_generic stats)
{
	struct fyai_cfg *cfg = ctx->cfg;
	struct fyai_stats_args *args = &cfg->cmd.args.stats;
	fy_generic arena, agents;
	char *md;
	size_t mdlen;
	FILE *mf;

	md = NULL;
	mdlen = 0;
	mf = open_memstream(&md, &mdlen);
	if (!mf)
		return -1;

	fprintf(mf, "| Metric | Value |\n");
	fprintf(mf, "|---|---:|\n");
	fprintf(mf, "| Calls | %lld |\n", fy_get(stats, "calls", 0LL));
	fprintf(mf, "| Input tokens | %lld |\n", fy_get(stats, "input", 0LL));
	fprintf(mf, "| Cached tokens | %lld (%.1f%%) |\n",
		fy_get(stats, "cached", 0LL),
		fy_get(stats, "cached_percent", 0.0));
	fprintf(mf, "| Cache write tokens | %lld |\n",
		fy_get(stats, "cache_write", 0LL));
	fprintf(mf, "| Output tokens | %lld |\n", fy_get(stats, "output", 0LL));
	fprintf(mf, "| Reasoning tokens | %lld |\n",
		fy_get(stats, "reasoning", 0LL));
	fprintf(mf, "| Total tokens | %lld |\n", fy_get(stats, "total", 0LL));
	fprintf(mf, "| Cost | $%.6f |\n", fy_get(stats, "cost", 0.0));
	if (fy_get(stats, "cost_est", 0.0) > 0.0)
		fprintf(mf, "| Cost estimated from prices | $%.6f |\n",
			fy_get(stats, "cost_est", 0.0));
	agents = fy_get(stats, "agents");
	if (!fy_is_invalid(agents)) {
		fprintf(mf, "| Sub-agents | %lld (%lld calls, %lld tokens) |\n",
			fy_get(agents, "count", 0LL), fy_get(agents, "calls", 0LL),
			fy_get(agents, "total", 0LL));
		fprintf(mf, "| Sub-agent cost | $%.6f |\n",
			fy_get(agents, "cost", 0.0));
		fprintf(mf, "| Cost with sub-agents | $%.6f |\n",
			fy_get(stats, "cost_all", 0.0));
	}
	if (fy_get(stats, "switches", 0LL) > 0)
		fprintf(mf, "| Model changes | %lld (cache miss ~$%.6f) |\n",
			fy_get(stats, "switches", 0LL),
			fy_get(stats, "switch_cost", 0.0));

	arena = fy_get(stats, "arena");
	if (!fy_is_invalid(arena)) {
		fprintf(mf, "\n| Arena | Value |\n");
		fprintf(mf, "|---|---:|\n");
		fprintf(mf, "| Used | %lld |\n", fy_get(arena, "used", 0LL));
		fprintf(mf, "| Free | %lld |\n", fy_get(arena, "free", 0LL));
		fprintf(mf, "| Total | %lld |\n", fy_get(arena, "total", 0LL));
		fprintf(mf, "| Used %% | %.1f%% |\n",
			fy_get(arena, "used_percent", 0.0));
		fprintf(mf, "| Chunks | %lld |\n", fy_get(arena, "chunks", 0LL));
		fprintf(mf, "| Generation | %lld |\n",
			fy_get(arena, "generation", 0LL));
	}
	fclose(mf);

	if (args->format == FYAIOF_RAW)
		(void)fyai_sink_write(ctx->out->sink, FYAI_SINK_NOTICE, md, mdlen);
	else
		(void)fyai_sink_markdown(ctx->out->sink, FYAI_SINK_NOTICE, md);
	free(md);
	return 0;
}

static int fyai_emit_stats_generic(struct fyai_ctx *ctx, fy_generic stats,
				   bool json)
{
	enum fy_op_emit_flags flags;
	fy_generic emitted;
	const char *text;

	flags = FYOPEF_DISABLE_DIRECTORY | FYOPEF_WIDTH_INF;
	if (json)
		flags |= FYOPEF_MODE_JSON | FYOPEF_STYLE_COMPACT;
	else
		flags |= FYOPEF_MODE_YAML_1_2 | FYOPEF_STYLE_PRETTY;

	emitted = fy_emit(fyai_ctx_transient_gb(ctx), stats, flags, NULL);
	if (fy_is_invalid(emitted))
		return -1;
	/* Machine output: written as emitted, never rendered. */
	text = fy_castp(&emitted, "");
	(void)fyai_sink_write(ctx->out->sink, FYAI_SINK_MACHINE, text, strlen(text));
	(void)fyai_sink_write(ctx->out->sink, FYAI_SINK_MACHINE, "\n", 1);
	return 0;
}

/*
 * Sum the per-turn `usage` metadata along the conversation chain and report
 * the cumulative token/cost totals. Read-only; no model call.
 */
int fyai_show_stats(struct fyai_ctx *ctx)
{
	struct fyai_cfg *cfg = ctx->cfg;
	struct fyai_stats_args *args = &cfg->cmd.args.stats;
	struct fy_generic_builder_cfg gcfg;
	struct fy_generic_builder *gb;
	fy_generic stats;
	int rc;

	memset(&gcfg, 0, sizeof(gcfg));
	gcfg.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED;
	gb = fy_generic_builder_create(&gcfg);
	if (!gb)
		return -1;

	stats = fyai_stats_data(ctx, gb);
	if (fy_is_invalid(stats)) {
		fy_generic_builder_destroy(gb);
		return -1;
	}

	switch (args->format) {
	case FYAIOF_JSON:
		rc = fyai_emit_stats_generic(ctx, stats, true);
		break;
	case FYAIOF_YAML:
		rc = fyai_emit_stats_generic(ctx, stats, false);
		break;
	case FYAIOF_RAW:
	case FYAIOF_MARKDOWN:
	default:
		rc = fyai_emit_stats_markdown(ctx, stats);
		break;
	}
	fy_generic_builder_destroy(gb);
	return rc;
}

/* Attach a top comment to @v, returning the (transient) decorated value. */
static fy_generic fyai_decorate(struct fy_generic_builder *gb, fy_generic v,
				const char *text)
{
	return fy_generic_indirect_set_comment(gb, v, fycp_top, fy_value(text));
}

static void fyai_dump_window(const struct fyai_turn_selector_args *ts,
			     size_t count, size_t *lo, size_t *hi)
{
	size_t l, h;

	switch (ts->type) {
	case FYAITST_FIRST:
		*lo = 0;
		*hi = ts->first < count ? ts->first : count;
		break;
	case FYAITST_LAST:
		*lo = ts->last < count ? count - ts->last : 0;
		*hi = count;
		break;
	case FYAITST_RANGE:
		l = (ssize_t)ts->range_lo < 0 ? 0 : ts->range_lo;
		h = ts->range_hi;	/* inclusive */

		*lo = l < count ? l : count;
		*hi = (ssize_t)h < 0 ? *lo : (h + 1 < count ? h + 1 : count);
		if (*hi < *lo)
			*hi = *lo;
		break;
	default:
		*lo = 0;
		*hi = count;
		break;
	}
}

static void fyai_exchange_window(const struct fyai_turn_selector_args *ts,
				 struct fyai_turn_stack *stack,
				 size_t *lo, size_t *hi)
{
	size_t *starts;
	size_t exchanges;
	size_t count;
	size_t l;
	size_t h;
	size_t i;

	count = stack->count;
	if (!count) {
		*lo = 0;
		*hi = 0;
		return;
	}

	starts = calloc(count + 1, sizeof(*starts));
	if (!starts) {
		fyai_dump_window(ts, count, lo, hi);
		return;
	}

	exchanges = 0;
	for (i = 0; i < count; i++)
		if (fyai_turn_has_user_message(stack->items[i]))
			starts[exchanges++] = i;

	if (!exchanges) {
		starts[exchanges++] = 0;
	} else if (starts[0] > 0) {
		starts[0] = 0;
	}
	starts[exchanges] = count;

	switch (ts->type) {
	case FYAITST_FIRST:
		*lo = starts[0];
		*hi = starts[ts->first < exchanges ? ts->first : exchanges];
		break;
	case FYAITST_LAST:
		l = ts->last < exchanges ? exchanges - ts->last : 0;
		*lo = starts[l];
		*hi = count;
		break;
	case FYAITST_RANGE:
		l = ts->range_lo < exchanges ? ts->range_lo : exchanges;
		h = ts->range_hi + 1 < exchanges ? ts->range_hi + 1 : exchanges;
		if (h < l)
			h = l;
		*lo = starts[l];
		*hi = starts[h];
		break;
	default:
		*lo = 0;
		*hi = count;
		break;
	}
	free(starts);
}

/*
 * Emit the canonical conversation or the provider streams, honoring the
 * --first/--last/--range turn window and --decorate. All view generics are
 * built in a transient builder so the durable arena is never written.
 */
/*
 * Emit @text into @mf as a markdown blockquote (each line prefixed with
 * "> "), so markdown renders it with distinct quote styling - used to make
 * user turns stand out from assistant prose.
 */
static void fyai_emit_blockquote(FILE *mf, const char *text)
{
	const char *nl;
	const char *p;

	p = text;

	do {
		nl = strchr(p, '\n');
		if (nl) {
			fprintf(mf, "> %.*s\n", (int)(nl - p), p);
			p = nl + 1;
		} else {
			if (*p)
				fprintf(mf, "> %s\n", p);
		}
	} while (nl);
	fprintf(mf, "\n");
}

/*
 * Emit @text into @mf with each non-empty line italicized (`*line*`).
 * Emphasis cannot span blank lines, so it is applied per line - used to
 * give the system prompt a quiet, distinct look.
 */
static void fyai_emit_italic(FILE *mf, const char *text);

/* Reasoning: a heading and italic rows, or a quote under the reasoning
 * gutter of a palette theme. */
static void fyai_emit_reasoning(const struct fyai_cfg *cfg, FILE *mf,
				const char *text)
{
	if (markdown_reasoning_quoted(cfg)) {
		fyai_emit_blockquote(mf, text);
		fprintf(mf, "\n");
		return;
	}
	fprintf(mf, "**💭 reasoning**\n\n");
	fyai_emit_italic(mf, text);
}

static void fyai_emit_italic(FILE *mf, const char *text)
{
	const char *nl;
	const char *p;
	int len;

	p = text;

	do {
		nl = strchr(p, '\n');
		len = nl ? (int)(nl - p) : (int)strlen(p);

		if (len)
			fprintf(mf, "*%.*s*\n", len, p);
		else
			fprintf(mf, "\n");
		p = nl ? nl + 1 : NULL;
	} while (p && *p);
	fprintf(mf, "\n");
}

/*
 * Render a single canonical tool call into @mf for the display view. The
 * arguments are a JSON string; each known tool gets a renderer that surfaces
 * its salient argument (shell -> the command, read/write -> the path) instead
 * of dumping raw JSON. @tgb is the transient builder used to parse the args.
 */
static void fyai_emit_tool_result_blocks(FILE *mf, const char *text,
					 int preview_lines, const char *lang,
					 struct fyai_md_blocks *blocks);

/* Emit a tool body that no caller needs the block range of. */
static void fyai_emit_tool_result(FILE *mf, const char *text, int preview_lines,
				  const char *lang)
{
	fyai_emit_tool_result_blocks(mf, text, preview_lines, lang, NULL);
}

/*
 * Store a fenced-block range and its opening info string.
 */
static int md_blocks_push(struct fyai_md_blocks *blocks, size_t start,
			  size_t end, const char *lang)
{
	struct fyai_md_block *item;
	size_t newcap;

	if (!blocks)
		return 0;
	if (blocks->count == blocks->cap) {
		newcap = blocks->cap ? blocks->cap * 2 : 4;
		item = realloc(blocks->item, newcap * sizeof(*item));
		if (!item)
			return -1;
		blocks->item = item;
		blocks->cap = newcap;
	}
	item = &blocks->item[blocks->count];
	item->start = start;
	item->end = end;
	item->lang = lang && *lang ? strdup(lang) : NULL;
	if (lang && *lang && !item->lang)
		return -1;
	blocks->count++;
	return 0;
}

void fyai_md_blocks_free(struct fyai_md_blocks *blocks)
{
	size_t i;

	for (i = 0; i < blocks->count; i++)
		free(blocks->item[i].lang);
	free(blocks->item);
	memset(blocks, 0, sizeof(*blocks));
}

static bool fyai_tool_result_is_error(const char *text)
{
	while (*text == ' ' || *text == '\t' || *text == '\n' || *text == '\r')
		text++;
	return !strncmp(text, "tool error:", 11);
}

static void fyai_emit_patch(struct fyai_ctx *ctx, FILE *mf, const char *patch,
			    struct fyai_md_blocks *blocks, bool titles_only);

/*
 * @path as a tool call shows it: relative to the project, or under ~. Only the
 * display uses it; the call keeps the path it was given. The caller frees it.
 */
static char *tool_path_display(const char *path)
{
	const char *pwd;
	char *root, *out = NULL;

	if (!path)
		return strdup("");
	if (*path == '/') {
		root = fyai_discover_project_root();
		out = fyai_path_display(path, root, NULL);
		free(root);
		/* The shell can name the project through a symbolic link. */
		pwd = getenv("PWD");
		if (!out && pwd && *pwd == '/') {
			root = fyai_discover_project_root_from(pwd);
			out = fyai_path_display(path, root, NULL);
			free(root);
		}
		if (!out)
			out = fyai_path_display(path, NULL, getenv("HOME"));
	}
	return out ? out : strdup(path);
}

/* The title row of a patch operation on @path, and on @to for a rename. */
static char *patch_op_title(const char *verb, const char *path, const char *to)
{
	char *a, *b = NULL, *title = NULL;
	int rc;

	a = tool_path_display(path);
	if (to)
		b = tool_path_display(to);
	if (a && (!to || b)) {
		rc = to ? asprintf(&title, "**%s** `%s` → `%s`", verb, a, b) :
			  asprintf(&title, "**%s** `%s`", verb, a);
		if (rc < 0)
			title = NULL;
	}
	free(a);
	free(b);
	return title;
}

/* One rendered file operation. */
struct patch_op_view {
	char *title;			/* "**update** `path`" */
	char *lang;			/* "diff:c", the file language, or NULL */
	struct fyai_buf body;	/* raw block text, un-rendered */
};

static void patch_op_view_clear(struct patch_op_view *op)
{
	free(op->title);
	free(op->body.data);
	free(op->lang);
	memset(op, 0, sizeof(*op));
}

/* Parse a unified-diff path for display. */
static char *patch_unified_path(const char *spec, bool *absent)
{
	char *path;
	char *tab;

	*absent = false;
	path = strdup(spec);
	if (!path)
		return NULL;
	tab = strchr(path, '\t');
	if (tab)
		*tab = '\0';
	while (*path && (path[strlen(path) - 1] == ' ' ||
			 path[strlen(path) - 1] == '\r'))
		path[strlen(path) - 1] = '\0';
	if (!strcmp(path, "/dev/null")) {
		free(path);
		*absent = true;
		return NULL;
	}
	if ((path[0] == 'a' || path[0] == 'b') && path[1] == '/')
		memmove(path, path + 2, strlen(path) - 1);
	return path;
}

/*
 * Read one file section for each "--- "/"+++ " header pair. Keep hunk headers
 * for gutter line numbers. Omit file headers because the title has the path.
 */
static int patch_walk_unified(struct fyai_ctx *ctx, const char *patch, void *user,
			      int (*fn)(void *user, struct patch_op_view *op))
{
	struct patch_op_view op = {0};
	const char *p;
	const char *nl;
	char *old_path;
	char *new_path;
	char *lang;
	bool old_absent;
	bool new_absent;
	bool in_body;
	size_t len;
	int rc;

	old_path = NULL;
	old_absent = false;
	in_body = false;
	rc = 0;

	for (p = patch; p && *p && !rc; p = nl ? nl + 1 : NULL) {
		nl = strchr(p, '\n');
		len = nl ? (size_t)(nl - p) : strlen(p);

		if (len >= 4 && !strncmp(p, "--- ", 4)) {
			if (op.title) {
				rc = fn(user, &op);
				patch_op_view_clear(&op);
				fyai_error_check(ctx, !rc, out,
						 "could not emit a patch operation");
			}
			in_body = false;
			free(old_path);
			old_path = strndup(p + 4, len - 4);
			fyai_error_check(ctx, old_path, out,
					 "could not copy a patch path");
			if (old_path) {
				new_path = patch_unified_path(old_path,
							      &old_absent);
				free(old_path);
				old_path = new_path;
			}
			continue;
		}
		if (len >= 4 && !strncmp(p, "+++ ", 4)) {
			new_path = strndup(p + 4, len - 4);
			fyai_error_check(ctx, new_path, out,
					 "could not copy a patch path");
			if (new_path) {
				lang = patch_unified_path(new_path, &new_absent);
				free(new_path);
				new_path = lang;
			}
			if (old_absent)
				op.title = patch_op_title("add", new_path, NULL);
			else if (new_absent)
				op.title = patch_op_title("delete", old_path, NULL);
			else if (old_path && new_path && strcmp(old_path, new_path))
				op.title = patch_op_title("update", old_path, new_path);
			else
				op.title = patch_op_title("update",
							  new_path ? new_path : old_path,
							  NULL);
			rc = !op.title;
			if (rc)
				free(new_path);
			fyai_error_check(ctx, !rc, out,
					 "could not format a patch title");
			lang = markdown_lang_for_path(new_path ? new_path :
						      old_path);
			if (asprintf(&op.lang, "diff%s%s", lang ? ":" : "",
				     lang ? lang : "") < 0)
				op.lang = NULL;
			free(lang);
			free(new_path);
			continue;
		}
		if (!op.title)
			continue;	/* preamble before the first file */
		if (len >= 2 && !strncmp(p, "@@", 2))
			in_body = true;
		if (!in_body)
			continue;	/* git extended headers */
		rc = fyai_buf_append_line(&op.body, p, len);
		fyai_error_check(ctx, !rc, out,
				 "could not append a patch row");
	}

	if (!rc && op.title)
		rc = fn(user, &op);
	fyai_error_check(ctx, !rc, out, "could not emit a patch operation");
	patch_op_view_clear(&op);
	free(old_path);
	return 0;
out:
	patch_op_view_clear(&op);
	free(old_path);
	return -1;
}

/*
 * Walk a patch and hand each file operation to @fn, in either accepted input
 * format. One walker serves the live view and the stored document, so both
 * describe the same operations.
 */
static int patch_walk(struct fyai_ctx *ctx, const char *patch, void *user,
		      int (*fn)(void *user, struct patch_op_view *op))
{
	struct patch_op_view op = {0};
	const char *p;
	const char *nl;
	char *path;
	char *lang;
	bool in_add;
	bool in_upd;
	int len;
	int rc;

	in_add = false;
	in_upd = false;
	rc = 0;

	if (patch && fyai_patch_is_unified(patch))
		return patch_walk_unified(ctx, patch, user, fn);

	for (p = patch; p && *p && !rc; p = nl ? nl + 1 : NULL) {
		nl = strchr(p, '\n');
		len = nl ? (int)(nl - p) : (int)strlen(p);

		if (!strncmp(p, "*** ", 4)) {
			if (op.title) {
				rc = fn(user, &op);
				patch_op_view_clear(&op);
				fyai_error_check(ctx, !rc, out,
						 "could not emit a patch operation");
			}
			in_add = false;
			in_upd = false;
			path = NULL;
			if (!strncmp(p, "*** Add File: ", 14)) {
				path = fy_sprintfa("%.*s", len - 14, p + 14);
				lang = markdown_lang_for_path(path);
				op.title = patch_op_title("add", path, NULL);
				op.lang = lang;
				in_add = true;
			} else if (!strncmp(p, "*** Delete File: ", 17)) {
				op.title = patch_op_title("delete",
					fy_sprintfa("%.*s", len - 17, p + 17),
					NULL);
			} else if (!strncmp(p, "*** Update File: ", 17)) {
				path = fy_sprintfa("%.*s", len - 17, p + 17);
				op.title = patch_op_title("update", path, NULL);
				/* Add the file language to the diff info string. */
				lang = markdown_lang_for_path(path);
				if (asprintf(&op.lang, "diff%s%s",
					     lang ? ":" : "", lang ? lang : "") < 0)
					op.lang = NULL;
				free(lang);
				in_upd = true;
			}
			/* *** Begin/End Patch and any other marker: skip. */
			continue;
		}

		if (in_add) {
			/* Added lines carry a leading '+'; strip it. */
			if (len > 0 && p[0] == '+')
				rc = fyai_buf_append_line(&op.body, p + 1,
							      (size_t)len - 1);
			else
				rc = fyai_buf_append_line(&op.body, p,
							      (size_t)len);
		} else if (in_upd) {
			rc = fyai_buf_append_line(&op.body, p, (size_t)len);
		}
		fyai_error_check(ctx, !rc, out, "could not append a patch row");
	}

	if (!rc && op.title)
		rc = fn(user, &op);
	fyai_error_check(ctx, !rc, out, "could not emit a patch operation");
	patch_op_view_clear(&op);
	return 0;
out:
	patch_op_view_clear(&op);
	return -1;
}

/* Append tool-call prose to @out. */
static int view_append_markdown(struct fyai_ctx *ctx,
				struct fyai_buf *out,
				const char *md, size_t len)
{
	struct fyai_buf rendered = {0};
	size_t start;
	size_t end;
	int rc;

	while (len && (*md == '\n' || *md == '\r')) {
		md++;
		len--;
	}
	while (len && (md[len - 1] == '\n' || md[len - 1] == '\r'))
		len--;
	if (!len)
		return 0;
	rc = markdown_render(ctx->cfg, md, len, &rendered,
			     markdown_color_enabled(ctx->cfg->color),
			     ctx->cfg->theme_variant);
	fyai_error_check(ctx, !rc, out, "could not render tool-call text");
	start = 0;
	end = rendered.len;
	while (start < end && (rendered.data[start] == '\n' ||
			       rendered.data[start] == '\r'))
		start++;
	while (end > start && (rendered.data[end - 1] == '\n' ||
			       rendered.data[end - 1] == '\r'))
		end--;
	rc = fyai_buf_reserve(out, out->len + end - start + 2);
	if (!rc) {
		memcpy(out->data + out->len, rendered.data + start, end - start);
		out->len += end - start;
		out->data[out->len++] = '\n';
		out->data[out->len] = '\0';
	}
	fyai_error_check(ctx, !rc, out, "could not append tool-call text");
	free(rendered.data);
	return 0;
out:
	free(rendered.data);
	return -1;
}

/* Append a marked, frameless tool body to @out. */
static int view_append_block(struct fyai_ctx *ctx, struct fyai_buf *out,
			     const char *md, size_t len, const char *lang,
			     size_t max_lines, bool head)
{
	const char *nl;
	const char *end;

	nl = memchr(md, '\n', len);
	if (!nl)
		return 0;
	end = md + len;
	len -= (size_t)(nl + 1 - md);
	md = nl + 1;
	/* Drop the closing fence row, and the newline that ends the row above. */
	while (len && (end[-1] == '\n' || end[-1] == '\r')) {
		end--;
		len--;
	}
	while (len && end[-1] != '\n') {
		end--;
		len--;
	}
	if (len)
		len--;
	if (!len)
		return 0;
	if (head)
		return fyai_render_fenced_marked_head(ctx, md, len, lang,
				max_lines, markdown_gutter_blank(ctx->cfg), out);
	return fyai_render_fenced_marked(ctx, md, len, lang, max_lines,
					 markdown_gutter_blank(ctx->cfg), out);
}

/* Split tool-call Markdown into its title and body. */
static int view_split(struct fyai_ctx *ctx, const char *md, size_t len,
		      const struct fyai_md_blocks *blocks, size_t max_lines,
		      char **title, struct fyai_buf *body)
{
	size_t head;
	size_t pos;
	size_t i;
	int rc;

	head = blocks->count ? blocks->item[0].start : len;
	while (head && (md[head - 1] == '\n' || md[head - 1] == '\r'))
		head--;
	*title = strndup(md, head);
	fyai_error_check(ctx, *title, out, "could not copy the tool title");

	pos = blocks->count ? blocks->item[0].start : len;
	for (i = 0; i < blocks->count; i++) {
		rc = view_append_markdown(ctx, body, md + pos,
					  blocks->item[i].start - pos);
		if (!rc)
			rc = view_append_block(ctx, body,
					       md + blocks->item[i].start,
					       blocks->item[i].end -
						blocks->item[i].start,
					       blocks->item[i].lang, max_lines,
					       false);
		fyai_error_check(ctx, !rc, out, "could not build the tool body");
		pos = blocks->item[i].end;
	}
	rc = view_append_markdown(ctx, body, md + pos, len - pos);
	fyai_error_check(ctx, !rc, out, "could not build the tool body");
	return 0;
out:
	return -1;
}

int fyai_tool_view_render(struct fyai_ctx *ctx, const char *md, size_t len,
			  const struct fyai_md_blocks *blocks, size_t max_lines,
			  char **title, struct fyai_buf *body)
{
	return view_split(ctx, md, len, blocks, max_lines, title, body);
}

int fyai_tool_call_view_source(struct fyai_ctx *ctx, const char *name,
			       fy_generic args, int preview_lines, char **title,
			       struct fyai_buf *body,
			       struct fy_generic_builder *gb,
			       fy_generic *sourcep)
{
	struct fyai_md_blocks blocks = {0};
	fy_generic items = fy_seq_empty;
	char *md = NULL;
	size_t mdlen = 0, i;
	FILE *mf;
	int rc;

	*title = NULL;
	if (sourcep)
		*sourcep = fy_invalid;
	mf = open_memstream(&md, &mdlen);
	fyai_error_check(ctx, mf, out, "could not create the tool view");
	fyai_emit_tool_call(ctx, mf, ctx->transient->gb, name, args, preview_lines,
			    &blocks);
	rc = fclose(mf);
	mf = NULL;
	fyai_error_check(ctx, !rc, out, "could not finish the tool view");
	rc = view_split(ctx, md, mdlen, &blocks,
			preview_lines > 0 ? (size_t)preview_lines : 0,
			title, body);
	/* The input of the render: a client renders the same view again. */
	for (i = 0; !rc && sourcep && gb && i < blocks.count; i++)
		items = fy_append(gb, items, fy_mapping(gb,
			"start", (long long)blocks.item[i].start,
			"end", (long long)blocks.item[i].end,
			"lang", blocks.item[i].lang ?
				fy_value(gb, blocks.item[i].lang) : fy_null));
	if (!rc && sourcep && gb)
		*sourcep = fy_mapping(gb,
			"text", fy_gb_string_size_create(gb, md, mdlen),
			"blocks", items,
			"preview", (long long)(preview_lines > 0 ?
					       preview_lines : 0));
	fyai_md_blocks_free(&blocks);
	free(md);
	return 0;
out:
	if (mf)
		fclose(mf);
	fyai_md_blocks_free(&blocks);
	free(md);
	return -1;
}

int fyai_tool_call_view(struct fyai_ctx *ctx, const char *name, fy_generic args,
			int preview_lines, char **title,
			struct fyai_buf *body)
{
	return fyai_tool_call_view_source(ctx, name, args, preview_lines, title,
					  body, NULL, NULL);
}

struct patch_emit_ctx {
	FILE *mf;
	struct fyai_md_blocks *blocks;
	bool titles_only;
	size_t ops;
};

/* Emit one file operation into the tool-call Markdown. */
static int patch_emit_op(void *user, struct patch_op_view *op)
{
	struct patch_emit_ctx *ctx = user;
	FILE *mf = ctx->mf;
	size_t block_start;

	ctx->ops++;
	fprintf(mf, "%s\n\n", op->title ? op->title : "**patch**");
	if (!op->body.len || ctx->titles_only)
		return 0;
	block_start = (size_t)ftell(mf);
	fprintf(mf, "```%s\n", op->lang ? op->lang : "");
	fwrite(op->body.data, 1, op->body.len, mf);
	fprintf(mf, "```\n");
	(void)md_blocks_push(ctx->blocks, block_start, (size_t)ftell(mf),
			     op->lang);
	fprintf(mf, "\n");
	return 0;
}

/*
 * Render an apply_patch call as structured Markdown for the stored document.
 * Each file operation becomes a title row; an added file's body is fenced in
 * the file's own language and a hunk is fenced as `diff`, with the patched
 * file's language named in the info string, so replay colours it as the live
 * view does.
 */
static void fyai_emit_patch(struct fyai_ctx *ctx, FILE *mf, const char *patch,
			    struct fyai_md_blocks *blocks, bool titles_only)
{
	struct patch_emit_ctx emit_ctx = { .mf = mf, .blocks = blocks, .titles_only = titles_only };

	(void)patch_walk(ctx, patch, &emit_ctx, patch_emit_op);
	/* A patch that does not parse still has a title row. */
	if (!emit_ctx.ops)
		fprintf(mf, "**patch**\n\n");
}

/*
 * Present a login URL. An authorization URL runs to several hundred characters -
 * wider than any terminal - and the interactive transcript commits one row per
 * line with auto-wrap off, so a raw URL is truncated at the last column and the
 * rest is unrecoverable. Render a Markdown link instead: libfymd4c turns it into
 * an OSC 8 hyperlink, so the URL travels in the escape (no cells) and the
 * visible row stays short and clickable. It needs colour to do that: libfymd4c
 * drops the escape under MD_ANSI_FLAG_NO_COLOR and prints the URL as text, which
 * is the wide row again. Under the UI that is settled already - fyai_ui_open()
 * resolves an "auto" colour setting to "on", since the spool that stdout points
 * at is not a terminal even though the UI owns one.
 *
 * The rendered bytes go to stdout like any other output: under the UI that is
 * the spool, drained and committed continuously - including while this caller
 * waits for the browser redirect. Without Markdown, or off a terminal (a pipe, a
 * redirect, batch use), print the plain URL, which wraps normally there.
 */
void fyai_print_login_url(struct fyai_ctx *ctx, const char *lead,
			  const char *label, const char *url)
{
	struct fyai_buf out = { 0 };
	char *plain;
	char *md;

	if (!url || !*url)
		return;
	if (!lead)
		lead = "Open this link:";
	if (!label || !*label)
		label = "open the sign-in page";
	md = fy_sprintfa("**%s** [%s](%s)\n", lead, label, url);
	if (md && ctx && ctx->cfg->markdown && markdown_available(ctx->cfg) &&
	    (fyai_ui_active(ctx) || ctx->tty->stdout_tty) &&
	    !markdown_render(ctx->cfg, md, strlen(md), &out,
			     markdown_color_enabled(ctx->cfg->color),
			     ctx->cfg->theme_variant) &&
	    out.data && out.len) {
		(void)fyai_sink_write(ctx->out->sink, FYAI_SINK_TRANSCRIPT, out.data,
				      out.len);
		free(out.data);
		return;
	}
	free(out.data);
	/* fy_sprintfa() returns frame storage; it is not freed. */
	plain = fy_sprintfa("%s\n%s\n", lead, url);
	if (plain)
		(void)fyai_sink_write(ctx->out->sink, FYAI_SINK_TRANSCRIPT, plain,
				      strlen(plain));
}

void fyai_tool_head_shell(struct fyai_ctx *ctx, FILE *mf,
			  struct fy_generic_builder *gb, fy_generic args,
			  int preview_lines, struct fyai_md_blocks *blocks)
{
	size_t block_start;
	const char *cmd, *c;
	fy_generic gc;

	(void)ctx;
	(void)gb;
	(void)preview_lines;
	cmd = fy_get(args, "command", "");
	/*
	 * The model describes the purpose of the command. Show this
	 * description in brackets before the command. A delegation
	 * shows its sub-agent name in the same position.
	 */
	gc = fy_get(args, "description");
	c = fy_castp(&gc, "");
	fprintf(mf, "**shell**");
	if (*c)
		fprintf(mf, " [%s]", c);
	fprintf(mf, "\n\n");
	block_start = (size_t)ftell(mf);
	fprintf(mf, "```sh\n%s\n```\n", cmd);
	(void)md_blocks_push(blocks, block_start, (size_t)ftell(mf), "sh");
	fprintf(mf, "\n");
}

void fyai_tool_head_read_file(struct fyai_ctx *ctx, FILE *mf,
			      struct fy_generic_builder *gb, fy_generic args,
			      int preview_lines, struct fyai_md_blocks *blocks)
{
	fy_generic gpath = fy_get(args, "path");
	char *shown = tool_path_display(fy_castp(&gpath, ""));

	(void)ctx;
	(void)gb;
	(void)preview_lines;
	(void)blocks;
	fprintf(mf, "**read** `%s`\n\n", shown ? shown : "");
	free(shown);
}

void fyai_tool_head_write_file(struct fyai_ctx *ctx, FILE *mf,
			       struct fy_generic_builder *gb, fy_generic args,
			       int preview_lines, struct fyai_md_blocks *blocks)
{
	const char *path, *c;
	fy_generic gpath, gc;
	char *lang, *shown;

	(void)ctx;
	(void)gb;
	/*
	 * Hold the path/content generics in locals and read them with
	 * fy_castp: a short (inline) string lives in the fy_generic word,
	 * so a pointer from fy_cast on the fy_get temporary would dangle
	 * once that temporary dies - and these are used past that point.
	 */
	gpath = fy_get(args, "path");
	gc = fy_get(args, "content");
	path = fy_castp(&gpath, "");
	c = fy_castp(&gc, "");
	shown = tool_path_display(path);
	/* A streaming write_file call has no content argument yet. */
	if (fy_is_string(gc))
		fprintf(mf, "**write** `%s` (%zu byte%s)\n\n",
			shown ? shown : "", strlen(c), strlen(c) == 1 ? "" : "s");
	else
		fprintf(mf, "**write** `%s`\n\n", shown ? shown : "");
	free(shown);
	if (*c) {
		lang = markdown_lang_for_path(path);
		fyai_emit_tool_result_blocks(mf, c, preview_lines, lang,
					     blocks);
		free(lang);
	}
}

void fyai_tool_head_apply_patch(struct fyai_ctx *ctx, FILE *mf,
				struct fy_generic_builder *gb, fy_generic args,
				int preview_lines, struct fyai_md_blocks *blocks)
{
	const char *c;
	fy_generic gc;

	(void)gb;
	gc = fy_get(args, "patch");
	c = fy_castp(&gc, "");
	/* The diff of the group of calls shows the change: name the files only. */
	if (*c && preview_lines && ctx && ctx->bstate->tool_diff_tracking)
		fyai_emit_patch(ctx, mf, c, blocks, true);
	else if (*c && preview_lines < 0)
		fyai_emit_patch(ctx, mf, c, blocks, false);
	else if (*c && preview_lines > 0)
		fyai_emit_tool_result_blocks(mf, c, preview_lines,
					     "diff", blocks);
	else
		fprintf(mf, "**patch**\n\n");
}

static void tool_head_web_search(struct fyai_ctx *ctx, FILE *mf,
				 struct fy_generic_builder *gb, fy_generic args,
				 int preview_lines, struct fyai_md_blocks *blocks)
{
	fy_generic gc = fy_get(args, "query");
	const char *c = fy_castp(&gc, "");
	const char *action = fy_get(args, "action", "");
	const char *detail = "";
	const char *verb = "";

	(void)ctx;
	(void)gb;
	(void)preview_lines;
	(void)blocks;
	if (!strcmp(action, "open_page")) {
		verb = "open page";
		detail = fy_get(args, "url", "");
		if (!*detail)
			detail = fy_get(args, "ref_id", "");
	} else if (!strcmp(action, "find_in_page")) {
		verb = "find in page";
		detail = fy_get(args, "pattern", "");
	} else if (*action && strcmp(action, "search")) {
		verb = action;
	}
	if (*verb && *detail)
		fprintf(mf, "**web search** %s `%s`\n\n", verb, detail);
	else if (*verb)
		fprintf(mf, "**web search** %s\n\n", verb);
	else if (*c)
		fprintf(mf, "**web search** `%s`\n\n", c);
	else if (*action)
		fprintf(mf, "**web search** %s\n\n", action);
	else
		fprintf(mf, "**web search**\n\n");
}

/* The provider runs a hosted tool: the program only presents its call. */
const struct fyai_tool_def fyai_display_defs[] = {
	{ .name = "web_search", .head = tool_head_web_search,
	  .flags = FYAI_TOOL_HOSTED },
};
const size_t fyai_display_defs_count = ARRAY_SIZE(fyai_display_defs);

/* Return the column width available for rendered cards and views. */
static int fyai_card_width(const struct fyai_ctx *ctx)
{
	return ctx && ctx->cfg && ctx->cfg->render_width > 0 ?
	       ctx->cfg->render_width : 80;
}

void fyai_emit_tool_call(struct fyai_ctx *ctx, FILE *mf,
			 struct fy_generic_builder *gb,
			 const char *name, fy_generic args,
			 int preview_lines, struct fyai_md_blocks *blocks)
{
	const struct fyai_tool_def *def = fyai_tool_find(name);
	char *s;

	if (def && def->head) {
		def->head(ctx, mf, gb, args, preview_lines, blocks);
		return;
	}
	/*
	 * Render MCP tool arguments as multi-line YAML so long payloads fold
	 * cleanly by row instead of truncating as single-line JSON.
	 */
	if (fyai_mcp_tool_name(name) && fy_is_mapping(args) && !fy_empty(args)) {
		s = fyai_yaml_view(gb, args, fyai_card_width(ctx));
		if (s) {
			fprintf(mf, "**%s**\n\n", name);
			fyai_emit_tool_result_blocks(mf, s, preview_lines, "yaml",
						     blocks);
			free(s);
			return;
		}
	}
	/* Unknown tool: fall back to name + JSON arguments. */
	s = NULL;
	(void)fy_emit(gb, args,
		FYOPEF_OUTPUT_TYPE_STRING | FYOPEF_MODE_JSON |
		FYOPEF_WIDTH_INF, &s);
	fprintf(mf, "**%s** `%s`\n\n", name, s ? s : "");
	free(s);
}

/*
 * Classification of a single canonical message, shared by the offline
 * `history` view and the live turn rendering so both agree on roles, tool
 * relatedness and inter-turn separation.
 */
struct fyai_msg_class {
	fy_generic msg;
	fy_generic role;
	fy_generic type;	/* the item type, "" for a role message */
	fy_generic content;
	bool is_str;
	bool has_text;
	bool is_tool_msg;
	bool has_tc;
	bool tool_related;
	bool is_assistant;
	bool is_native;
	bool skip;		/* nothing to render (e.g. reasoning items) */
};

/*
 * The message's string content as a C string. fy_castp takes the *address* of
 * the stored generic, so for short strings (kept inline in the fy_generic word)
 * it returns a pointer into that stable storage - unlike fy_cast, which would
 * return a pointer into a by-value temporary that dangles once the holding
 * struct goes out of scope. Callers must keep @c alive while using the result.
 */
static const char *fyai_msg_text(const struct fyai_msg_class *c)
{
	return c->is_str ? fy_castp(&c->content, "") : "";
}

static struct fyai_msg_class fyai_classify_message(fy_generic m)
{
	struct fyai_msg_class c;
	const char *type;
	bool is_call;
	bool is_msg;
	bool is_out;

	memset(&c, 0, sizeof(c));
	c.msg = m;
	c.type = fy_get(m, "type");
	type = fy_castp(&c.type, "");

	/*
	 * Items (function_call, function_call_output, reasoning, message,
	 * shell_call and shell_call_output) carry a `type` rather than a
	 * `role`.
	 */
	if (*type) {
		is_call = fyai_item_type_is_call(c.type);
		is_out = fyai_item_type_is_call_output(c.type);
		is_msg = fy_equal(c.type, "message");

		c.is_native = true;
		c.has_tc = is_call;
		c.is_tool_msg = is_out;
		c.tool_related = is_call || is_out;
		c.is_assistant = is_msg;
		/*
		 * Reasoning items are skipped here: they are non-canonical and
		 * rendered uniformly from the turn's provider_stream instead
		 * (see fyai_emit_turn_reasoning), so a final-answer turn shows
		 * reasoning the same as a tool turn.
		 */
		c.skip = !(is_call || is_out || is_msg);
		return c;
	}

	c.role = fy_get(m, "role");
	c.content = fy_get(m, "content");
	c.is_str = fy_is_string(c.content);
	c.has_text = c.is_str && *fyai_msg_text(&c);
	c.is_assistant = fy_equal(c.role, "assistant");
	return c;
}

/*
 * Render a single classified message into @mf as markdown. Tool results are
 * collapsed to a short preview (@preview_lines lines, <=0 means none) with a
 * "... +N more" trailer and a failure marker; user turns become blockquotes,
 * the system prompt italic, assistant prose verbatim, and tool calls the
 * invoked command. Shared by the `history` verb and the live loop so both
 * render identically. The inter-turn rule is the caller's concern.
 */
/*
 * Render command output as a short preview - up to @preview_lines lines, with a
 * "... +N lines" trailer when there is more - and flag failures (our tool
 * errors carry a "tool error:" marker). Shared by chat tool messages and the
 * Responses function_call_output item.
 */
static void fyai_emit_tool_result_blocks(FILE *mf, const char *text,
					 int preview_lines, const char *lang,
					 struct fyai_md_blocks *blocks)
{
	const char *nl;
	const char *p;
	size_t block_start;
	size_t limit;
	size_t shown;
	size_t total;
	int len;

	/*
	 * Zero suppresses the body, a negative value emits it in full, and a
	 * positive value limits the source preview. Rendered-row bounding is
	 * applied separately by the terminal renderer.
	 */
	if (!preview_lines)
		return;
	/* Markdown that the tool wrote for the user is the body as it is. */
	if (lang && !strcmp(lang, FYAI_RESULT_MARKDOWN)) {
		fprintf(mf, "%s\n\n", text);
		return;
	}
	limit = preview_lines > 0 ? (size_t)preview_lines : SIZE_MAX;
	total = 0;
	shown = 0;

	for (p = text; *p; p++)
		if (*p == '\n')
			total++;
	if (*text && text[strlen(text) - 1] != '\n')
		total++;

	if (total) {
		if (fyai_tool_result_is_error(text))
			lang = NULL;
		block_start = (size_t)ftell(mf);
		fprintf(mf, "```%s\n", lang ? lang : "");
		p = text;
		while (*p && shown < limit) {
			nl = strchr(p, '\n');
			len = nl ? (int)(nl - p) : (int)strlen(p);
			fprintf(mf, "%.*s\n", len, p);
			shown++;
			if (!nl)
				break;
			p = nl + 1;
		}
		fprintf(mf, "```\n");
		(void)md_blocks_push(blocks, block_start, (size_t)ftell(mf),
				     lang);
		fprintf(mf, "\n");
		if (total > shown)
			fprintf(mf, "_⋯ %zu more line%s_\n\n",
				total - shown,
				total - shown == 1 ? "" : "s");
	}
}

/*
 * Presentation policy belongs to the tool, not to the result's data shape.
 * The canonical messages and fragment source remain complete.
 */
int fyai_tool_preview_lines(const struct fyai_cfg *cfg, const char *name)
{
	if (!strcmp(cfg->tool_detail, "none"))
		return 0;
	if (!strcmp(cfg->tool_detail, "full"))
		return -1;
	if (!strcmp(cfg->tool_detail, "brief"))
		return cfg->tool_preview_lines;
	if (!name)
		return cfg->tool_preview_lines;
	if (!strcmp(name, "read_file") || !strcmp(name, "write_file"))
		return 0;
	if (!strcmp(name, "agent"))
		return 0;
	/* A diff is read as a whole, as a patch is. */
	if (!strcmp(name, "apply_patch") || !strcmp(name, "diff") ||
	    fyai_tool_has(name, FYAI_TOOL_WHOLE_RESULT))
		return -1;
	return cfg->tool_preview_lines;
}

/*
 * Render a structured shell result - the builtin shell_call output, which is a
 * sequence of { stdout, stderr, outcome } mappings (one per command) rather
 * than a flat string. Each entry gets a failure marker for a non-zero exit or
 * signal, a stdout preview, and a stderr preview when present, all through the
 * shared fyai_emit_tool_result() previewer. @out may be the sequence or a
 * single such mapping.
 */
static void fyai_emit_shell_output(FILE *mf, fy_generic out, int preview_lines)
{
	fy_generic outcome;
	fy_generic item;
	const char *se;
	const char *so;

	if (fy_is_sequence(out)) {
		fy_foreach(item, out)
			fyai_emit_shell_output(mf, item, preview_lines);
		return;
	}

	outcome = fy_get(out, "outcome");
	if (fy_equal(fy_get(outcome, "type", "exit"), "signal"))
		fprintf(mf, "**✗ signal %lld**\n\n",
			fy_get(outcome, "signal", 0LL));
	else if (fy_get(outcome, "exit_code", 0LL) != 0)
		fprintf(mf, "**✗ exit %lld**\n\n",
			fy_get(outcome, "exit_code", 0LL));

	so = fy_get(out, "stdout", "");
	se = fy_get(out, "stderr", "");
	if (*so)
		fyai_emit_tool_result(mf, so, preview_lines, NULL);
	if (*se) {
		fprintf(mf, "_stderr_\n\n");
		fyai_emit_tool_result(mf, se, preview_lines, NULL);
	}
}

/*
 * Live counterpart to fyai_emit_shell_output(): render a structured builtin
 * shell result straight to stdout, each stdout/stderr stream as its own
 * decoration-free fenced block bounded to @preview_lines rendered rows. Failure
 * markers stay Markdown (rendered small and unbounded). @out is the sequence or
 * a single { stdout, stderr, outcome } mapping.
 */
static void fyai_print_shell_output(struct fyai_sink *sink,
				    struct fyai_cfg *cfg, fy_generic out,
				    int preview_lines)
{
	char marker[64];
	fy_generic outcome;
	fy_generic item;
	const char *se;
	const char *so;

	if (fy_is_sequence(out)) {
		fy_foreach(item, out)
			fyai_print_shell_output(sink, cfg, item,
						preview_lines);
		return;
	}

	outcome = fy_get(out, "outcome");
	if (fy_equal(fy_get(outcome, "type", "exit"), "signal")) {
		snprintf(marker, sizeof(marker), "**✗ signal %lld**",
			 fy_get(outcome, "signal", 0LL));
		(void)fyai_sink_markdown(sink, FYAI_SINK_TRANSCRIPT, marker);
	} else if (fy_get(outcome, "exit_code", 0LL) != 0) {
		snprintf(marker, sizeof(marker), "**✗ exit %lld**",
			 fy_get(outcome, "exit_code", 0LL));
		(void)fyai_sink_markdown(sink, FYAI_SINK_TRANSCRIPT, marker);
	}

	so = fy_get(out, "stdout", "");
	se = fy_get(out, "stderr", "");
	if (*so)
		fyai_print_fenced(sink, cfg, so, strlen(so), NULL, fy_invalid,
				  preview_lines);
	if (*se) {
		(void)fyai_sink_markdown(sink, FYAI_SINK_TRANSCRIPT, "_stderr_");
		fyai_print_fenced(sink, cfg, se, strlen(se), NULL, fy_invalid,
				  preview_lines);
	}
}

/*
 * Join the human-readable text of a Responses `reasoning` item: the
 * summary[].text parts (type summary_text), with content[].text (reasoning_text)
 * as a fallback. The item's `encrypted_content` is an opaque provider blob, not
 * text, and is deliberately never read here. Returns "" when only an encrypted
 * blob is present.
 */
static fy_generic fyai_reasoning_text(struct fy_generic_builder *tgb,
				      fy_generic m)
{
	const char *key;
	fy_generic chunks;
	fy_generic parts;
	fy_generic part;
	fy_generic t;

	chunks = fy_seq_empty;

	parts = fy_get(m, "summary");
	key = "summary_text";
	if (!fy_is_sequence(parts) || !fy_len(parts)) {
		parts = fy_get(m, "content");
		key = "reasoning_text";
	}

	fy_foreach(part, parts) {
		t = fy_get(part, "type");
		if (fy_not_equal(t, key) && fy_not_equal(t, "text"))
			continue;
		chunks = fy_append(tgb, chunks, fy_get(part, "text", ""));
	}

	return fyai_join_strings(tgb, chunks);
}

/*
 * Render a Responses native output item (function_call, shell_call,
 * function_call_output, shell_call_output, message, reasoning). Counterpart to
 * the chat-shape branches in fyai_emit_message_md().
 */
static void fyai_emit_native_item(struct fyai_ctx *ctx, FILE *mf,
				  struct fy_generic_builder *tgb,
				  const struct fyai_msg_class *c,
				  int preview_lines, const char *result_lang,
				  bool thinking)
{
	const char *cmd;
	const char *r;
	const char *args_str;
	fy_generic rv;
	fy_generic args;
	fy_generic out;
	fy_generic m;
	fy_generic text;

	m = c->msg;

	if (fy_equal(c->type, "reasoning")) {
		if (!thinking)
			return;
		rv = fyai_reasoning_text(tgb, m);
		r = fy_castp(&rv, "");
		if (*r) {
			fyai_emit_reasoning(ctx->cfg, mf, r);
		} else if (fy_is_valid(fy_get(m, "encrypted_content"))) {
			fprintf(mf, "_💭 reasoning (encrypted)_\n\n");
		}
		return;
	}

	if (fy_equal(c->type, "function_call")) {
		args_str = fy_get(m, "arguments", "");
		args = fyut_parse_json_string(tgb, args_str);
		fyai_emit_tool_call(ctx, mf, tgb,
			fyai_tool_name_canonical(fy_get(m, "name", "?")), args,
			preview_lines, NULL);
		return;
	}
	if (fy_equal(c->type, "shell_call")) {
		cmd = fy_cast(fy_get_at_path(tgb, m, "action", "commands", 0), "");
		fyai_emit_tool_call(ctx, mf, tgb, "shell", fy_mapping("command", cmd),
				    preview_lines, NULL);
		return;
	}
	if (fyai_item_type_is_call_output(c->type)) {
		out = fy_get(m, "output");
		if (fy_is_string(out))
			fyai_emit_tool_result(mf, fy_castp(&out, ""),
					      preview_lines, result_lang);
		else if (fy_is_valid(out) &&
			 !fy_is_null(out))
			fyai_emit_shell_output(mf, out, preview_lines);
		return;
	}
	if (fy_equal(c->type, "message")) {
		text = fyai_media_text_references(tgb, fy_get(m, "content"));
		fprintf(mf, "%s\n\n", fy_castp(&text, ""));
		return;
	}
}

static void fyai_emit_message_md(struct fyai_ctx *ctx, FILE *mf,
				 struct fy_generic_builder *tgb,
				 const struct fyai_msg_class *c,
				 int preview_lines, const char *result_lang,
				 bool thinking)
{
	fy_generic origin, rowtext;
	const char *text;
	char *s;

	text = fyai_msg_text(c);

	if (c->is_native) {
		fyai_emit_native_item(ctx, mf, tgb, c, preview_lines, result_lang,
				      thinking);
		return;
	}

	/*
	 * A content sequence that carries an image has no string content, so it
	 * is shown as its text and the reference rows of its attachments.
	 */
	if (fyai_media_content_has_attachments(c->content)) {
		rowtext = fyai_media_text_references(tgb, c->content);
		text = fy_castp(&rowtext, "");
		if (fy_equal(c->role, "user")) {
			fyai_emit_blockquote(mf, text);
			fputs("\n\n", mf);
		} else
			fprintf(mf, "%s\n\n", text);
		return;
	}

	if (c->is_str && fy_equal(c->role, "system")) {
		fprintf(mf, "**System**\n\n");
		fyai_emit_italic(mf, text);
	} else if (c->is_str && fy_equal(c->role, "user")) {
		fyai_emit_blockquote(mf, text);
	} else if (c->is_str && fy_equal(c->role, "agent")) {
		origin = fy_get(c->msg, "origin", fy_invalid);
		fprintf(mf, "**Agent %s** (message %s)\n\n%s\n\n",
			fy_get(origin, "branch", "?"),
			fy_get(origin, "id", "?"), text);
	} else if (c->has_text) {
		fprintf(mf, "%s\n\n", text);
	} else if (fy_is_valid(c->content) && !fy_is_null(c->content)) {
		s = NULL;
		(void)fy_emit(tgb, c->content,
			FYOPEF_OUTPUT_TYPE_STRING |
			FYOPEF_MODE_YAML_1_2 |
			FYOPEF_STYLE_PRETTY |
			FYOPEF_WIDTH_INF, &s);
		fprintf(mf, "```yaml\n%s\n```\n\n", s ? s : "");
		free(s);
	}
}

static fy_generic fyai_turn_provider(fy_generic turn);

/*
 * Render a turn's reasoning trace for the offline `history` view from its
 * provider_stream (reasoning is non-canonical, so it is not in `messages`).
 * Handles Responses `reasoning` items (summary text; the encrypted_content blob
 * is never shown) and the Chat `reasoning_content` field. Returns true if it
 * emitted anything.
 */
static bool fyai_emit_turn_reasoning(const struct fyai_cfg *cfg, FILE *mf,
				     struct fy_generic_builder *tgb,
				     fy_generic turn, bool thinking)
{
	const char *prov;
	const char *rc;
	const char *r;
	fy_generic rv;
	fy_generic items;
	fy_generic it;
	fy_generic ps;
	fy_generic tp;
	bool emitted;

	ps = fy_get(turn, "provider_stream");
	tp = fyai_turn_provider(turn);
	prov = fy_castp(&tp, "");
	emitted = false;

	if (!prov || !thinking)
		return false;

	items = fy_get(ps, prov);
	fy_foreach(it, items) {
		if (fy_equal(fy_get(it, "type"), "reasoning")) {
			rv = fyai_reasoning_text(tgb, it);
			r = fy_castp(&rv, "");
			if (*r) {
				fyai_emit_reasoning(cfg, mf, r);
				emitted = true;
			} else if (fy_is_valid(fy_get(it, "encrypted_content"))) {
				fprintf(mf, "_💭 reasoning (encrypted)_\n\n");
				emitted = true;
			}
			continue;
		}

		/* Chat Completions: reasoning_content on the assistant msg. */
		rc = fy_get(it, "reasoning_content", "");
		if (*rc) {
			fyai_emit_reasoning(cfg, mf, rc);
			emitted = true;
		}
	}

	return emitted;
}

/*
 * The single tool-result rendering path shared by the live loop and the
 * `history` view: a string result is a decoration-free fenced block (highlighted
 * with @lang unless it is a tool error, which stays plain), a structured
 * builtin-shell result is rendered per stream, both bounded to @preview_lines
 * rendered rows. @content is the result generic (string or shell mapping/seq).
 */
/* Render the configured tool-output separator (display/tool_separator) before a
 * tool result, as themed markdown. Empty (the default) emits nothing. */
static void fyai_print_tool_separator(struct fyai_sink *sink,
				      struct fyai_cfg *cfg)
{
	if (cfg->tool_separator && *cfg->tool_separator)
		(void)fyai_sink_markdown(sink, FYAI_SINK_TRANSCRIPT,
					 cfg->tool_separator);
}

void fyai_render_tool_markdown(struct fyai_sink *sink, struct fyai_cfg *cfg,
			       const char *md, size_t len)
{
	fyai_print_tool_separator(sink, cfg);
	(void)fyai_print_markdown_body(sink, cfg, md, len);
}

void fyai_render_tool_result(struct fyai_sink *sink, struct fyai_cfg *cfg,
			     fy_generic content,
			     const char *lang, int preview_lines)
{
	const char *s = fy_castp(&content, "");
	size_t max_lines;

	if (!preview_lines)
		return;
	if (lang && !strcmp(lang, FYAI_RESULT_MARKDOWN) && fy_is_string(content)) {
		fyai_render_tool_markdown(sink, cfg, s, strlen(s));
		return;
	}
	max_lines = preview_lines < 0 ? 0 : (size_t)preview_lines;
	fyai_print_tool_separator(sink, cfg);
	if (fy_is_string(content)) {
		if (fyai_tool_result_is_error(s))
			lang = NULL;
		fyai_print_fenced(sink, cfg, s, strlen(s), lang, fy_invalid,
				  max_lines);
	} else if (fy_is_valid(content) &&
		   !fy_is_null(content)) {
		fyai_print_shell_output(sink, cfg, content,
					preview_lines < 0 ? 0 : preview_lines);
	}
}

/* One normalized tool exchange. @args belongs to @ctx and @lang is allocated. */
struct fyai_tool_view {
	struct fyai_ctx *ctx;
	const char *name;
	fy_generic args;
	int preview_lines;
	char *lang;
	/* What the user is shown: the result, or the Markdown a tool made. */
	fy_generic shown;
};

/* The context that this object stands on. */
__attribute__((used)) static inline struct fyai_ctx *
fyai_tool_view_ctx(const struct fyai_tool_view *o)
{
	return o->ctx;
}

static void fyai_tool_view_cleanup(struct fyai_tool_view *tv)
{
	if (!tv)
		return;
	free(tv->lang);
	tv->lang = NULL;
}

/*
 * Format a JSON object/array MCP tool result as multi-line YAML; return NULL
 * for non-MCP tools, errors, or non-JSON text. Shared by live rendering and
 * transcript replay. Caller frees the returned string.
 */
static char *fyai_mcp_result_yaml(struct fyai_ctx *ctx, const char *name,
				  fy_generic result)
{
	const char *text;

	if (!fyai_mcp_tool_name(name) || !fy_is_string(result))
		return NULL;
	text = fy_castp(&result, "");
	if ((*text != '{' && *text != '[') || fyai_tool_result_is_error(text))
		return NULL;
	return fyai_event_yaml(text, strlen(text), fyai_card_width(ctx));
}

/*
 * Normalize @tool_call and derive everything the two presentations need: the
 * tool name, its arguments, the preview row limit, and the highlighter for the
 * result. A patch is replaced by the form the tool resolved, which carries the
 * line numbers an envelope leaves out.
 */
static int fyai_tool_view_init(struct fyai_ctx *ctx, struct fyai_tool_view *tv,
			       fy_generic tool_call, fy_generic tool_result)
{
	struct fy_generic_builder *gb;
	const char *args_text;
	const char *resolved;
	const char *res_str;
	const struct fyai_tool_def *def;
	fy_generic gcmd;
	fy_generic gpath;
	char *text, *yaml;

	memset(tv, 0, sizeof(*tv));
	tv->ctx = ctx;
	tv->args = fy_invalid;
	gb = fyai_ctx_transient_gb(ctx);
	if (!gb)
		return -1;

	if (fy_equal(fy_get(tool_call, "type"), "shell_call")) {
		tv->name = "shell";
		gcmd = fy_get_at_path(tool_call, "action", "commands", 0);
		tv->args = fy_mapping(gb, "command", fy_castp(&gcmd, ""));
	} else {
		tv->name = fyai_tool_name_canonical(
			fy_get(tool_call, "name", ""));
		args_text = fy_get(tool_call, "arguments", "");
		tv->args = fyut_parse_json_string(gb, args_text);
	}
	if (!*tv->name)
		tv->name = "tool";
	tv->preview_lines = fyai_tool_preview_lines(ctx->cfg, tv->name);

	if (fy_equal(tv->name, "apply_patch")) {
		resolved = fyai_patch_display_text(ctx, tool_call);
		if (resolved)
			tv->args = fy_mapping(gb, "patch", resolved);
	}
	/*
	 * A read_file result is the file's contents, so highlight it with the
	 * language inferred from the requested path.
	 */
	res_str = fy_castp(&tool_result, "");
	if (fy_equal(tv->name, "read_file") && *res_str &&
	    !fyai_tool_result_is_error(res_str)) {
		gpath = fy_get(tv->args, "path");
		tv->lang = markdown_lang_for_path(fy_castp(&gpath, ""));
	}
	tv->shown = tool_result;
	/*
	 * Render JSON MCP tool results as multi-line YAML so preview folding
	 * breaks on rows rather than clipping horizontally.
	 */
	yaml = fyai_mcp_result_yaml(ctx, tv->name, tool_result);
	if (yaml) {
		tv->shown = fy_value(gb, yaml);
		free(tv->lang);
		tv->lang = strdup("yaml");
		free(yaml);
	}
	/* A tool that writes its result for the user shows that instead. */
	def = fyai_tool_find(tv->name);
	if (def && def->format_result && fy_is_string(tool_result) && *res_str &&
	    !fyai_tool_result_is_error(res_str)) {
		text = def->format_result(ctx, gb, tv->args, res_str);
		if (text) {
			tv->shown = fy_value(gb, text);
			free(tv->lang);
			tv->lang = strdup(FYAI_RESULT_MARKDOWN);
			free(text);
		}
	}
	return 0;
}

/*
 * Render one live tool exchange (the call header plus the result preview)
 * during execution. The call header uses the same fyai_emit_tool_call() emitter
 * as the `history` verb; the result goes through the shared
 * fyai_render_tool_result() path.
 */
static int fyai_display_tool_head(struct fyai_ctx *ctx, const char *md,
				  size_t len, bool ok, const char *cause,
				  const struct fyai_tool_meter *meter,
				  const char *call);

static void fyai_render_tool_exchange_common(struct fyai_ctx *ctx,
					     fy_generic tool_call,
					     fy_generic tool_result,
					     bool render_call, bool tool_ok)
{
	struct fyai_cfg *cfg = ctx->cfg;
	struct fyai_buf body = {0};
	struct fyai_tool_meter meter;
	struct fyai_tool_view tv;
	char *title;
	char *cause;

	if (fyai_tool_view_init(ctx, &tv, tool_call, tool_result))
		return;
	title = NULL;
	cause = tool_ok ? NULL : fyai_tool_error_cause(tool_result);
	fyai_tool_meter_of(tv.name, tv.args, tool_result, tool_ok, &meter);
	/* Draw a marked title and an optional frameless body. */
	if (render_call) {
		if (!fyai_tool_call_view(ctx, tv.name, tv.args, tv.preview_lines,
					 &title, &body)) {
			if (!fy_str_empty(title))
				(void)fyai_display_tool_head(ctx, title,
					strlen(title), tool_ok, cause,
					&meter, NULL);
			if (body.len)
				(void)fyai_sink_write(ctx->out->sink,
					FYAI_SINK_TRANSCRIPT, body.data,
					body.len);
		}
		free(title);
		free(body.data);
	}
	/* The shared renderer draws the result frameless and row-bounded. */
	fyai_render_tool_result(ctx->out->sink, cfg, tv.shown, tv.lang,
				tv.preview_lines);
	free(cause);
	fyai_tool_view_cleanup(&tv);
}

void fyai_render_tool_exchange(struct fyai_ctx *ctx, fy_generic tool_call,
			       fy_generic tool_result, bool tool_ok)
{
	fyai_render_tool_exchange_common(ctx, tool_call, tool_result, true,
					 tool_ok);
}

void fyai_render_tool_result_exchange(struct fyai_ctx *ctx,
				      fy_generic tool_call,
				      fy_generic tool_result)
{
	fyai_render_tool_exchange_common(ctx, tool_call, tool_result, false,
					 true);
}

/*
 * Append the canonical Markdown for a tool exchange to the one active
 * assistant output. Execution and terminal rendering are intentionally not
 * involved: this exact source is what is persisted and replayed by history.
 */
/* Record a terminal session as one durable tool exchange. */
int fyai_record_shell_screen(struct fyai_ctx *ctx, const char *description,
			     const char *command, const char *output,
			     bool ok, const char *cause)
{
	struct fyai_md_blocks blocks = {0};
	struct fy_generic_builder *gb;
	size_t inner_end;
	size_t base;
	size_t head;
	size_t start;
	size_t i;
	const char *nl;
	char *md = NULL;
	size_t mdlen = 0;
	FILE *mf;
	int rc;

	/* A stored turn has no open output document. */
	if (!ctx || !ctx->out->display_output)
		return 0;
	gb = fyai_ctx_transient_gb(ctx);
	if (!gb)
		return -1;
	/* The open output belongs to another builder: a session that ends
	 * beside a scratch line has no place in it. */
	if (!fyai_output_owns_builder(ctx, gb))
		return 0;

	base = strlen(fyai_output_markdown(ctx, NULL));
	mf = open_memstream(&md, &mdlen);
	fyai_error_check(ctx, mf, err, "could not format the session view");
	fyai_emit_tool_call(ctx, mf, gb, "shell",
			    fy_mapping(gb, "command", command ? command : "",
				       "description",
				       description ? description : ""),
			    -1, &blocks);
	rc = fclose(mf);
	fyai_error_check(ctx, !rc, err_closed,
			 "could not finish the session view");
	mf = NULL;
	rc = fyai_output_append_recorded(ctx, md, mdlen);
	fyai_error_check(ctx, !rc, err, "could not record the session view");
	nl = memchr(md, '\n', mdlen);
	head = nl ? (size_t)(nl - md) : 0;
	if (head && (!blocks.count || head <= blocks.item[0].start)) {
		rc = fyai_output_add_tool_head_fragment(ctx, base, base + head,
							"shell", NULL, ok, cause,
							NULL, true);
		fyai_error_check(ctx, !rc, err,
				 "could not record the session title");
	}
	for (i = 0; i < blocks.count; i++) {
		rc = fyai_output_add_fragment(ctx, "tool_body",
					      base + blocks.item[i].start,
					      base + blocks.item[i].end,
					      blocks.item[i].lang, "shell");
		fyai_error_check(ctx, !rc, err,
				 "could not record the session command");
	}
	fyai_md_blocks_free(&blocks);
	free(md);
	md = NULL;
	mdlen = 0;

	if (fy_str_empty(output))
		return 0;
	/* Store the screen as recorded source, not as a model result. */
	start = strlen(fyai_output_markdown(ctx, NULL));
	mf = open_memstream(&md, &mdlen);
	fyai_error_check(ctx, mf, err, "could not format the session output");
	fputs(output, mf);
	if (output[strlen(output) - 1] != '\n')
		fputc('\n', mf);
	inner_end = (size_t)ftell(mf);
	/* Keep separator whitespace outside the fragment. */
	fputc('\n', mf);
	rc = fclose(mf);
	fyai_error_check(ctx, !rc, err_closed,
			 "could not finish the session output");
	mf = NULL;
	rc = fyai_output_append_recorded(ctx, md, mdlen);
	fyai_error_check(ctx, !rc, err, "could not record the session output");
	rc = fyai_output_add_fragment(ctx, "tool_text", start,
				      start + inner_end, NULL, "shell");
	fyai_error_check(ctx, !rc, err,
			 "could not record the session output fragment");
	free(md);
	return 0;
err:
	if (mf)
		fclose(mf);
err_closed:
	fyai_md_blocks_free(&blocks);
	free(md);
	return -1;
}

#define FYAI_DIFF_SUMMARY_ROWS 20

/*
 * The Markdown of a diff counted by file: a title with the total, then one
 * row for each file, at most FYAI_DIFF_SUMMARY_ROWS of them. With @ui the
 * counts take the roles of the line numbers of a diff, and the source is UI
 * Markdown: the paths are escaped, and it is drawn with
 * fyai_print_markdown_body_ui(). The tags take no columns, so a source made
 * without @ui measures the same. Returns allocated source that the caller
 * frees, or NULL.
 */
static char *fyai_diff_summary_source(struct fyai_ctx *ctx, const char *diff,
				      size_t len, bool ui)
{
	struct fy_generic_builder *gb = ctx->transient->gb;
	fy_generic items[FYAI_DIFF_SUMMARY_ROWS + 1];
	fy_generic rows, row, data, keys, columns, opts, path, cadded, cremoved;
	long long added = 0, removed = 0, a, r, files, shown = 0;
	const char *name;
	char *escaped;
	bool binary;

	if (fyai_diff_stat(gb, diff, len, &rows))
		return NULL;
	files = (long long)fy_len(rows);
	fy_foreach(row, rows) {
		a = fy_get(row, "added", 0LL);
		r = fy_get(row, "removed", 0LL);
		binary = fy_get(row, "binary", false);
		added += a;
		removed += r;
		if (shown >= FYAI_DIFF_SUMMARY_ROWS)
			continue;
		path = fy_get(row, "path", fy_invalid);
		if (ui) {
			name = fy_castp(&path, "");
			escaped = markdown_ui_escape(name);
			if (!escaped)
				return NULL;
			path = fy_value(gb, escaped);
			free(escaped);
		}
		items[shown++] = fy_mapping(gb, "path", path,
			"added", binary ? fy_value(gb, "binary") :
					  fy_stringf(gb, "+%lld", a),
			"removed", binary ? fy_value(gb, "") :
					    fy_stringf(gb, "-%lld", r));
	}
	if (files > shown)
		items[shown++] = fy_mapping(gb,
			"path", fy_stringf(gb, "%lld more files", files - shown),
			"added", "", "removed", "");
	data = fy_gb_sequence_create(gb, (size_t)shown, items);
	keys = fy_sequence(gb, "path", "added", "removed");
	cadded = ui ? fy_mapping(gb, "name", "Added", "align", "right",
				 "role", "diff.lineno.add") :
		      fy_mapping(gb, "name", "Added", "align", "right");
	cremoved = ui ? fy_mapping(gb, "name", "Removed", "align", "right",
				   "role", "diff.lineno.del") :
			fy_mapping(gb, "name", "Removed", "align", "right");
	columns = fy_mapping(gb,
		"path", fy_mapping(gb, "name", "File", "align", "left"),
		"added", cadded, "removed", cremoved);
	opts = fy_mapping(gb,
		"title", fy_stringf(gb, "%lld file%s changed, +%lld -%lld",
				    files, files == 1 ? "" : "s", added, removed),
		"keys", keys, "columns", columns);
	if (!fy_is_valid(data) || !fy_is_valid(opts))
		return NULL;
	return fyai_generic_markdown_source(opts, data);
}

/*
 * The Markdown of a diff counted in one line: the files, then the added and
 * the removed lines, in the roles of the line numbers of a diff when @ui is
 * set. Returns allocated source that the caller frees, or NULL.
 */
static char *fyai_diff_total_source(struct fyai_ctx *ctx, const char *diff,
				    size_t len, bool ui)
{
	fy_generic rows, row;
	long long added = 0, removed = 0, files;
	char *md = NULL;
	int rc;

	if (fyai_diff_stat(ctx->transient->gb, diff, len, &rows))
		return NULL;
	files = (long long)fy_len(rows);
	fy_foreach(row, rows) {
		added += fy_get(row, "added", 0LL);
		removed += fy_get(row, "removed", 0LL);
	}
	if (ui)
		rc = asprintf(&md, "%lld file%s changed, "
			      "<fy-role name=\"diff.lineno.add\">+%lld</fy-role> "
			      "<fy-role name=\"diff.lineno.del\">-%lld</fy-role>\n",
			      files, files == 1 ? "" : "s", added, removed);
	else
		rc = asprintf(&md, "%lld file%s changed, +%lld -%lld\n", files,
			      files == 1 ? "" : "s", added, removed);
	return rc < 0 ? NULL : md;
}

/* The source of the counted view of @diff, or NULL: a view that is not counted
 * has none, and nor does one that cannot be made. */
static char *fyai_diff_view_source(struct fyai_ctx *ctx, const char *diff,
				   size_t len, bool ui)
{
	const char *view = ctx->cfg->tool_diff_view;

	if (!strcmp(view, "stat"))
		return fyai_diff_summary_source(ctx, diff, len, ui);
	if (!strcmp(view, "total"))
		return fyai_diff_total_source(ctx, diff, len, ui);
	return NULL;
}

/*
 * Draw a diff of a group of tool calls as display/tool_diff_view says: whole,
 * counted by file, counted in one line, or not at all. The live turn and the
 * history replay both use it.
 */
static int fyai_diff_draw(struct fyai_ctx *ctx, const char *diff, size_t len,
			  int preview_lines)
{
	struct fyai_cfg *cfg = ctx->cfg;
	char *md;
	bool ui;
	int rc;

	if (!strcmp(cfg->tool_diff_view, "none"))
		return 0;
	rc = fyai_sink_unit(ctx->out->sink, FYAI_SINK_TRANSCRIPT, FYAI_FLOW_TOOL_TEXT);
	if (rc)
		return rc;
	if (strcmp(cfg->tool_diff_view, "full")) {
		ui = cfg->markdown;
		md = fyai_diff_view_source(ctx, diff, len, ui);
		if (md) {
			fyai_print_tool_separator(ctx->out->sink, cfg);
			if (ui)
				(void)fyai_print_markdown_body_ui(ctx->out->sink, cfg,
								  md, strlen(md));
			else
				(void)fyai_print_markdown_body(ctx->out->sink, cfg,
							       md, strlen(md));
			free(md);
			return 0;
		}
		/* A count that cannot be made leaves the whole diff. */
	}
	fyai_print_tool_separator(ctx->out->sink, cfg);
	fyai_print_fenced(ctx->out->sink, cfg, diff, len, "diff", fy_invalid,
			  preview_lines < 0 ? 0 : (size_t)preview_lines);
	return 0;
}

int fyai_present_tool_diff(struct fyai_ctx *ctx, const char *diff, const char *digest,
			   const char *storage, const char *before,
			   const char *after, fy_generic calls)
{
	struct fyai_cfg *cfg;
	size_t start, length;
	char *md = NULL;
	size_t mdlen = 0;
	bool isolated = false;
	FILE *mf;
	int rc, lines;

	/* A stored turn has no open output document. */
	if (!ctx || !ctx->out->display_output || fy_str_empty(diff))
		return 0;
	cfg = ctx->cfg;
	length = strlen(diff);
	rc = fyai_output_start_block(ctx);
	fyai_error_check(ctx, !rc, err, "could not separate the tool diff from the calls");
	isolated = fyai_output_renders_live(ctx);
	rc = isolated ? fyai_output_checkpoint(ctx) : 0;
	fyai_error_check(ctx, !rc, err, "could not checkpoint output before the tool diff");

	/* Draw it as the replay draws it: one fenced block of the language diff. */
	lines = fyai_tool_preview_lines(cfg, "diff");
	rc = fyai_diff_draw(ctx, diff, length, lines);
	fyai_error_check(ctx, !rc, err_resume, "could not fence the tool diff");

	/* Store the source that was drawn, with the separator outside the fragment. */
	start = strlen(fyai_output_markdown(ctx, NULL));
	mf = open_memstream(&md, &mdlen);
	fyai_error_check(ctx, mf, err_resume, "could not format the tool diff");
	fputs(diff, mf);
	if (diff[length - 1] != '\n')
		fputc('\n', mf);
	rc = fflush(mf);
	fyai_error_check(ctx, !rc, err_closed, "could not format the tool diff");
	length = (size_t)ftell(mf);
	fputc('\n', mf);
	rc = fclose(mf);
	fyai_error_check(ctx, !rc, err_closed, "could not finish the tool diff");
	mf = NULL;
	rc = fyai_output_append_recorded(ctx, md, mdlen);
	fyai_error_check(ctx, !rc, err_resume, "could not record the tool diff");
	rc = fyai_output_add_diff_fragment(ctx, start, start + length, digest, storage,
					     before, after, calls);
	fyai_error_check(ctx, !rc, err_resume, "could not record the tool diff fragment");
	free(md);
	rc = isolated ? fyai_output_resume(ctx) : 0;
	fyai_error_check(ctx, !rc, err, "could not resume output after the tool diff");
	return 0;
err_closed:
	if (mf)
		fclose(mf);
err_resume:
	if (isolated)
		(void)fyai_output_resume(ctx);
err:
	free(md);
	return -1;
}

int fyai_display_recorded_diff(struct fyai_ctx *ctx, const char *diff,
			       size_t len)
{
	int lines = fyai_tool_preview_lines(ctx->cfg, "diff");

	if (!len)
		return 0;
	return fyai_diff_draw(ctx, diff, len, lines);
}

int fyai_present_hosted_call(struct fyai_ctx *ctx, const char *name,
			     fy_generic args, bool ok, const char *cause)
{
	char *md = NULL;
	const char *action, *detail, *verb;
	size_t mdlen = 0;
	size_t base;
	size_t head;
	const char *nl;
	bool isolated;
	FILE *mf;
	int rc;

	/* A stored turn has no open output document. */
	if (!ctx || !ctx->out->display_output)
		return 0;
	rc = fyai_output_start_block(ctx);
	fyai_error_check(ctx, !rc, err,
			 "could not separate the %s call from assistant output",
			 name);
	isolated = fyai_output_renders_live(ctx);
	rc = isolated ? fyai_output_checkpoint(ctx) : 0;
	fyai_error_check(ctx, !rc, err,
			 "could not checkpoint output before the %s call", name);

	base = strlen(fyai_output_markdown(ctx, NULL));
	mf = open_memstream(&md, &mdlen);
	fyai_error_check(ctx, mf, err_resume,
			 "could not format the %s call", name);
	fyai_emit_tool_call(ctx, mf, fyai_ctx_transient_gb(ctx), name, args,
			    -1, NULL);
	rc = fclose(mf);
	fyai_error_check(ctx, !rc, err_resume,
			 "could not finish the %s call", name);
	nl = memchr(md, '\n', mdlen);
	head = nl ? (size_t)(nl - md) : 0;

	/* The provider runs the call: a title row and no result fragment. */
	rc = fyai_output_append_recorded(ctx, md, mdlen);
	fyai_error_check(ctx, !rc, err_resume,
			 "could not record the %s call", name);
	if (head) {
		rc = fyai_output_add_tool_head_fragment(ctx, base, base + head,
							name, NULL, ok, cause,
							NULL, false);
		fyai_error_check(ctx, !rc, err_resume,
				 "could not record the %s call title", name);
		if (ctx->cfg->markdown)
			(void)fyai_display_tool_head(ctx, md, head, ok, cause,
						     NULL, NULL);
		else {
			action = fy_get(args, "action", "");
			verb = !strcmp(action, "open_page") ? "open page" :
				!strcmp(action, "find_in_page") ? "find in page" :
				!strcmp(action, "search") ? "" : action;
			detail = fy_get(args, "query", "");
			if (!strcmp(action, "open_page")) {
				detail = fy_get(args, "url", "");
				if (!*detail)
					detail = fy_get(args, "ref_id", "");
			} else if (!strcmp(action, "find_in_page")) {
				detail = fy_get(args, "pattern", "");
			}
			(void)fyai_sink_printf(ctx->out->sink, FYAI_SINK_STATUS,
				"%s%s%s%s%s%s\n", name,
				*verb ? " " : "", verb,
				*detail ? " " : "", detail,
				ok ? "" : " (failed)");
		}
	}
	free(md);
	md = NULL;
	rc = isolated ? fyai_output_resume(ctx) : 0;
	fyai_error_check(ctx, !rc, err,
			 "could not resume output after the %s call", name);
	return 0;
err_resume:
	if (isolated)
		(void)fyai_output_resume(ctx);
err:
	free(md);
	return -1;
}

int fyai_record_tool_exchange(struct fyai_ctx *ctx, fy_generic tool_call,
			      fy_generic tool_result, bool tool_ok, bool shown)
{
	struct fyai_md_blocks blocks = {0};
	struct fyai_tool_meter meter;
	struct fyai_tool_view tv;
	size_t base;
	size_t i;
	size_t head;
	char *md = NULL;
	char *cause;
	const char *nl;
	size_t mdlen = 0;
	size_t start, end;
	FILE *mf;
	int rc;

	if (fyai_tool_view_init(ctx, &tv, tool_call, tool_result))
		return -1;
	cause = tool_ok ? NULL : fyai_tool_error_cause(tool_result);
	fyai_tool_meter_of(tv.name, tv.args, tool_result, tool_ok, &meter);

	base = strlen(fyai_output_markdown(ctx, NULL));
	mf = open_memstream(&md, &mdlen);
	fyai_error_check(ctx, mf, err, "could not format tool display output");
	fyai_emit_tool_call(ctx, mf, fyai_ctx_transient_gb(ctx), tv.name, tv.args,
			    tv.preview_lines, &blocks);
	/* Render the separator at presentation time only. */
	rc = fclose(mf);
	fyai_error_check(ctx, !rc, err_closed,
			 "could not finish tool call display output");
	mf = NULL;
	rc = fyai_output_append_recorded(ctx, md, mdlen);
	fyai_error_check(ctx, !rc, err,
			 "could not append tool call display output");
	/* Store the title fragment before the body fragments. */
	nl = memchr(md, '\n', mdlen);
	head = nl ? (size_t)(nl - md) : 0;
	if (head && (!blocks.count || head <= blocks.item[0].start)) {
		rc = fyai_output_add_tool_head_fragment(ctx, base, base + head,
							tv.name,
							fy_get(tool_call, "call_id", ""),
							tool_ok, cause, &meter,
							shown);
		fyai_error_check(ctx, !rc, err,
				 "could not record tool head fragment");
	}
	/* Mark each tool body for frameless replay. */
	for (i = 0; i < blocks.count; i++) {
		rc = fyai_output_add_fragment(ctx, "tool_body",
						  base + blocks.item[i].start,
						  base + blocks.item[i].end,
						  blocks.item[i].lang, tv.name);
		fyai_error_check(ctx, !rc,
			err, "could not record tool body fragment");
	}
	fyai_md_blocks_free(&blocks);
	free(md);
	md = NULL;
	mdlen = 0;

	start = strlen(fyai_output_markdown(ctx, NULL));
	mf = open_memstream(&md, &mdlen);
	fyai_error_check(ctx, mf, err, "could not format tool result output");
	if (fy_is_string(tv.shown))
		fyai_emit_tool_result(mf, fy_castp(&tv.shown, ""), -1, tv.lang);
	else
		fyai_emit_shell_output(mf, tool_result, -1);
	rc = fclose(mf);
	fyai_error_check(ctx, !rc, err_closed,
			 "could not finish tool display output");
	mf = NULL;
	rc = fyai_output_append_recorded(ctx, md, mdlen);
	fyai_error_check(ctx, !rc, err,
			 "could not append tool display output");
	end = start + mdlen;
	rc = fyai_output_add_fragment(ctx, "tool_result", start, end,
				      tv.lang, tv.name);
	fyai_error_check(ctx, !rc, err,
			 "could not record tool result fragment");
	free(md);
	free(cause);
	fyai_tool_view_cleanup(&tv);
	return 0;
err:
	if (mf)
		fclose(mf);
err_closed:
	fyai_md_blocks_free(&blocks);
	free(md);
	free(cause);
	fyai_tool_view_cleanup(&tv);
	return -1;
}

/*
 * A read_file call and its result are separate canonical messages linked by a
 * call id (Responses `call_id`, Chat `tool_call_id`). Unlike the live loop,
 * the offline `history` walk sees them apart, so to fence a read result in the
 * file's language it first records id -> requested path for every read_file
 * call, then looks the path up when the matching output is rendered. The
 * mapping from call id to path is built in @tgb.
 */
static fy_generic fyai_read_map_scan(struct fy_generic_builder *tgb,
				     fy_generic reads, fy_generic m)
{
	fy_generic args, gid, gpath;

	if (fy_not_equal(fy_get(m, "type"), "function_call") ||
	    fy_not_equal(fy_get(m, "name"), "read_file"))
		return reads;
	args = fyut_parse_json_string(tgb, fy_get(m, "arguments", ""));
	gid = fy_get(m, "call_id");
	gpath = fy_get(args, "path");
	if (!fy_is_string(gid) || fy_empty(gid) || !fy_is_string(gpath))
		return reads;
	return fy_assoc(tgb, reads, gid, gpath);
}

/*
 * Fence language for a tool-output message @c that answers a read_file call:
 * the file's contents highlighted by the recorded path's extension. Returns a
 * newly allocated language name (caller frees) or NULL when @c is not a
 * read_file output, the result is a tool error, or the extension is unknown.
 */
static char *fyai_read_result_lang(fy_generic reads,
				   const struct fyai_msg_class *c)
{
	fy_generic gid;
	fy_generic gout;
	fy_generic gpath;
	const char *out;

	if (fy_not_equal(c->type, "function_call_output"))
		return NULL;
	gid = fy_get(c->msg, "call_id");
	gout = fy_get(c->msg, "output");

	if (!fy_is_string(gout))
		return NULL;
	out = fy_castp(&gout, "");
	if (!*out || fyai_tool_result_is_error(out))
		return NULL;

	gpath = fy_get(reads, gid, fy_invalid);
	if (!fy_is_string(gpath))
		return NULL;
	return markdown_lang_for_path(fy_castp(&gpath, ""));
}

/*
 * True when @c is a tool result (a function_call_output or shell_call_output
 * item), returning its result content generic (string or shell
 * mapping/sequence) in *out. Lets the history view route the
 * result through the shared frameless fyai_render_tool_result() path, exactly as
 * the live loop does, so tool output renders identically in both.
 */
static bool fyai_msg_is_tool_result(const struct fyai_msg_class *c,
				    fy_generic *out)
{
	if (!c->is_tool_msg)
		return false;
	*out = fy_get(c->msg, "output");
	return true;
}

/* Return true when a call belongs to a recorded terminal session. */
static bool stored_call_is_session(struct fyai_ctx *ctx, fy_generic call)
{
	struct fy_generic_builder *gb;
	fy_generic args, name;
	const char *n;

	name = fy_get(call, "name");
	n = fy_castp(&name, "");
	if (fy_str_empty(n))
		return false;
	if (fyai_tool_has(n, FYAI_TOOL_SILENT))
		return true;
	if (strcmp(n, FYAI_TOOL_EXEC_WIRE_NAME) && strcmp(n, "shell"))
		return false;
	/* A named shell is a session. */
	args = fy_get(call, "arguments");
	gb = fyai_ctx_transient_gb(ctx);
	if (gb && fy_is_string(args))
		args = fyut_parse_json_string(gb, fy_castp(&args, ""));
	name = fy_get(args, "name", fy_invalid);
	return !fy_str_empty(fy_castp(&name, ""));
}

static bool fyai_display_outputs_complete(struct fyai_ctx *ctx,
					   const struct fyai_turn_stack *stack,
					   size_t lo, size_t hi)
{
	struct fyai_msg_class c;
	fy_generic outputs, output, fragments, fragment, msgs, msg, result;
	size_t users = 0, assistants = 0;
	size_t user_outputs = 0, assistant_outputs = 0;
	size_t tool_results = 0, tool_fragments = 0;
	size_t session_calls = 0;
	size_t i;

	for (i = lo; i < hi; i++) {
		/*
		 * A compacted turn shows its stored outputs alone: its messages
		 * are the input of the model, not a user line.
		 */
		msgs = fyai_turn_compacted(stack->items[i]) ? fy_seq_empty :
		       fy_get(stack->items[i], "messages", fy_seq_empty);
		fy_foreach(msg, msgs) {
			if (fy_any_equal(fy_get(msg, "role"), "user", "agent"))
				users++;
			c = fyai_classify_message(msg);
			if (fyai_msg_is_tool_result(&c, &result))
				tool_results++;
			if (c.has_tc && stored_call_is_session(ctx, msg))
				session_calls++;
		}
		outputs = fy_get(stack->items[i], "display_outputs", fy_seq_empty);
		fy_foreach(output, outputs) {
			if (fy_any_equal(fy_get(output, "tag"), "user", "agent"))
				user_outputs++;
			else if (fy_equal(fy_get(output, "tag"), "assistant"))
				assistant_outputs++;
			fragments = fy_get(output, "fragments", fy_seq_empty);
			fy_foreach(fragment, fragments)
				if (fy_equal(fy_get(fragment, "kind"),
					     "tool_result"))
					tool_fragments++;
		}
	}
	/* Each selected user exchange must have both its user card and the
	 * consolidated assistant document. A system-only window is replayable
	 * whenever it has any stored output. */
	assistants = users;
	if (users)
		return user_outputs == users &&
		       assistant_outputs == assistants &&
		       tool_fragments + session_calls >= tool_results;
	for (i = lo; i < hi; i++)
		if (fy_len(fy_get(stack->items[i], "display_outputs",
				  fy_seq_empty)))
			return true;
	return false;
}

static int display_markdown_images(struct fyai_ctx *ctx, const char *md,
				   size_t len);
static size_t display_images_extra_rows(struct fyai_ctx *ctx, const char *md,
					size_t len);

static bool display_image_has(struct fyai_ctx *ctx, const char *digest);
static int fyai_display_markdown_range(struct fyai_ctx *ctx, const char *md,
				       size_t start, size_t end)
{
	size_t i;
	int rc;

	if (end <= start)
		return 0;
	/* Skip whitespace between stored fragments. */
	for (i = start; i < end; i++)
		if (!isspace((unsigned char)md[i]))
			break;
	if (i == end)
		return 0;
	rc = display_markdown_images(ctx, md + start, end - start);
	fyai_error_check(ctx, !rc, out, "could not render display Markdown");
	return 0;
out:
	return -1;
}

/* Render one stored tool body. */
/* Render a stored tool title row. */
static int fyai_display_tool_head(struct fyai_ctx *ctx, const char *md,
				  size_t len, bool ok, const char *cause,
				  const struct fyai_tool_meter *meter,
				  const char *call)
{
	struct fyai_buf head = {0};
	char *margin, *mark = NULL;
	int rc;

	while (len && (md[len - 1] == '\n' || md[len - 1] == '\r'))
		len--;
	margin = markdown_indicator_margin_cfg(ctx->cfg,
					       ok ? FYMD_INDICATOR_SUCCESS :
					       FYMD_INDICATOR_FAILURE);
	rc = markdown_render_tool_head(ctx->cfg, md, len, cause, meter,
				       margin ? margin :
				       markdown_gutter_blank(ctx->cfg),
				       markdown_gutter_blank(ctx->cfg), &head);
	if (!rc && head.len) {
		rc = fyai_sink_unit(ctx->out->sink, FYAI_SINK_TRANSCRIPT,
				    FYAI_FLOW_TOOL_HEAD);
		/* The transcript view finds the call by this mark. */
		if (!rc && ctx->cfg->row_marks && !fy_str_empty(call)) {
			if (asprintf(&mark, "\033]7733;call;%s\007", call) < 0)
				rc = -1;
			else
				rc = fyai_sink_write(ctx->out->sink,
						     FYAI_SINK_TRANSCRIPT, mark,
						     strlen(mark));
			free(mark);
		}
		if (!rc)
			rc = fyai_sink_write(ctx->out->sink, FYAI_SINK_TRANSCRIPT,
					     head.data, head.len);
	}
	free(margin);
	free(head.data);
	return rc;
}

static int fyai_display_tool_body(struct fyai_ctx *ctx, const char *md,
				  size_t len, const char *lang,
				  size_t max_lines, bool head)
{
	struct fyai_buf body = {0};
	int rc;

	rc = view_append_block(ctx, &body, md, len, lang, max_lines, head);
	if (!rc && body.len)
		rc = fyai_sink_write(ctx->out->sink, FYAI_SINK_TRANSCRIPT,
				     body.data, body.len);
	free(body.data);
	return rc;
}

/*
 * Present the stored result of a tool call that a band showed while it ran:
 * a local session prints it when the band is gone. @md is the recorded
 * fenced block. The tool decides how much of it is shown.
 */
int fyai_display_recorded_result(struct fyai_ctx *ctx, const char *md,
				 size_t len, const char *lang,
				 const char *tool)
{
	int preview = fyai_tool_preview_lines(ctx->cfg, tool);
	const char *nl, *text;
	size_t tlen;

	if (!preview)
		return 0;
	/* A tool that wrote Markdown for the user records it as it is. */
	if (lang && !strcmp(lang, FYAI_RESULT_MARKDOWN)) {
		fyai_render_tool_markdown(ctx->out->sink, ctx->cfg, md, len);
		return 0;
	}
	/* The record is a fenced block: the text is between the fences. */
	if (len < 3 || memcmp(md, "```", 3)) {
		text = md;
		tlen = len;
	} else {
		nl = memchr(md, '\n', len);
		if (!nl)
			return 0;
		text = nl + 1;
		tlen = len - (size_t)(text - md);
	}
	while (tlen && (text[tlen - 1] == '\n' || text[tlen - 1] == '\r'))
		tlen--;
	if (tlen >= 3 && !memcmp(text + tlen - 3, "```", 3))
		tlen -= 3;
	if (lang && !strcmp(lang, FYAI_RESULT_MARKDOWN)) {
		fyai_render_tool_markdown(ctx->out->sink, ctx->cfg, text, tlen);
		return 0;
	}
	fyai_print_tool_separator(ctx->out->sink, ctx->cfg);
	fyai_print_fenced(ctx->out->sink, ctx->cfg, text, tlen,
			  lang && *lang ? lang : NULL, fy_invalid,
			  preview < 0 ? 0 : (size_t)preview);
	return 0;
}

/*
 * Present the title row of a recorded call that no band or surface showed
 * while it ran, as a local session presents it when the call ends.
 */
int fyai_display_recorded_head(struct fyai_ctx *ctx, const char *md,
			       size_t len, bool ok, const char *cause,
			       const struct fyai_tool_meter *meter)
{
	return fyai_display_tool_head(ctx, md, len, ok, cause, meter, NULL);
}

/* Present a body of such a call: its preview rows, or the first rows of a
 * command. */
int fyai_display_recorded_body(struct fyai_ctx *ctx, const char *md,
			       size_t len, const char *lang, const char *tool)
{
	struct fyai_cfg *cfg = ctx->cfg;
	int preview = fyai_tool_preview_lines(cfg, tool);
	bool command;
	int rc;

	command = cfg->tool_command_lines > 0 &&
		  fyai_tool_has(tool, FYAI_TOOL_COMMAND_BODY);
	if (command)
		preview = cfg->tool_command_lines;
	rc = fyai_sink_unit(ctx->out->sink, FYAI_SINK_TRANSCRIPT,
			    FYAI_FLOW_TOOL_BODY);
	if (rc)
		return rc;
	return fyai_display_tool_body(ctx, md, len, lang,
				      preview > 0 ? (size_t)preview : 0,
				      command);
}

/*
 * One walk over the fragments of a stored document. A render pass and a
 * measuring pass drive it, so measurement matches the render.
 */
struct fyai_fragment {
	enum fyai_flow_unit unit;
	fy_generic frag;
	fy_generic content;	/* tool_result payload, else fy_invalid */
	const char *md;		/* the slice this fragment covers */
	size_t len;
	const char *lang;	/* empty when the fragment carries none */
	const char *tool;	/* backfilled; empty when unknown */
	int preview_lines;
	bool command;		/* command body: first preview_lines rows */
	bool ok;		/* tool_head outcome */
	const char *cause;	/* tool_head failure cause, empty if none */
	const char *call;	/* tool_head call id, empty if none */
	struct fyai_tool_meter meter;	/* tool_head meter */
};

struct fyai_fragment_ops {
	/* source between fragments, and before the first and after the last */
	int (*gap)(void *user, const char *md, size_t len,
		   enum fyai_flow_unit next);
	int (*unit)(void *user, const struct fyai_fragment *f);
	/* no fragments, or they do not describe the source */
	int (*whole)(void *user, const char *md, size_t len);
};

static enum fyai_flow_unit fragment_unit(fy_generic kind)
{
	if (fy_equal(kind, "tool_head"))
		return FYAI_FLOW_TOOL_HEAD;
	if (fy_equal(kind, "tool_body"))
		return FYAI_FLOW_TOOL_BODY;
	if (fy_equal(kind, "tool_text"))
		return FYAI_FLOW_TOOL_TEXT;
	if (fy_equal(kind, "tool_result"))
		return FYAI_FLOW_TOOL_RESULT;
	return FYAI_FLOW_PROSE;
}

/*
 * Whether images can be drawn: in the UI, or on a plain terminal that draws
 * kitty graphics (the CLI). @cw and @ch are the pixels of a cell, or 0.
 */
static bool display_gfx(struct fyai_ctx *ctx, unsigned int *cw,
			unsigned int *ch)
{
	const struct fypal_term *term;

	if (fyai_ui_gfx(ctx, cw, ch))
		return true;
	if (!ctx->tty->stdout_tty || (ctx->screen && ctx->screen->ui))
		return false;
	term = fyai_terminal_probe_output(ctx->cfg);
	if (!(term->flags & FYPAL_TERM_KITTY_GRAPHICS) ||
	    !(term->flags & FYPAL_TERM_ANSWERED))
		return false;
	*cw = term->flags & FYPAL_TERM_CELL_PIXELS ? term->cell_width : 0;
	*ch = term->flags & FYPAL_TERM_CELL_PIXELS ? term->cell_height : 0;
	return true;
}

/* Send graphics bytes: to the terminal of the UI, or in the transcript. */
static int display_gfx_emit(struct fyai_ctx *ctx, const char *buf, size_t len)
{
	unsigned int cw, ch;

	if (fyai_ui_gfx(ctx, &cw, &ch))
		return fyai_ui_gfx_emit(ctx, buf, len);
	return fyai_sink_write(ctx->out->sink, FYAI_SINK_TRANSCRIPT, buf, len);
}

/*
 * Re-read the image file named by stored fragment @frag (target and digest,
 * no bytes) and cache it only if the current BLAKE3 digest still matches
 * the stored digest.
 */
static void display_image_locate(struct fyai_ctx *ctx, fy_generic frag,
				 const char *md, size_t len)
{
	struct fyai_mdimage_ref ref[1];
	const char *digest = fy_get(frag, "digest", "");
	unsigned int cw, ch;
	char *line;
	size_t n;

	if (!*digest || !display_gfx(ctx, &cw, &ch) ||
	    display_image_has(ctx, digest))
		return;
	line = strndup(md, len);
	if (!line)
		return;
	n = fyai_mdimage_refs(ctx, line, ref, 1);
	if (n && !strcmp(ref[0].digest, digest))
		(void)fyai_display_image_keep(ctx, digest,
					      fyai_media_type_name(ref[0].type),
					      ref[0].width, ref[0].height,
					      ref[0].data, ref[0].target);
	fyai_mdimage_refs_free(ref, n);
	free(line);
}

static int fyai_fragment_walk(struct fyai_ctx *ctx, fy_generic output,
			      fy_generic results, size_t *result_pos,
			      const struct fyai_fragment_ops *ops, void *user)
{
	struct fyai_cfg *cfg = ctx->cfg;
	fy_generic fragments, fragment, gmd, glang, gtool, gcause, gcall;
	struct fyai_fragment f;
	const char *md;
	long long llstart, llend;
	size_t start, end, pos, len;
	int rc;

	gmd = fy_get(output, "markdown");
	md = fy_castp(&gmd, "");
	len = strlen(md);
	fragments = fy_get(output, "fragments", fy_seq_empty);
	if (!fy_len(fragments))
		return ops->whole(user, md, len);

	pos = 0;
	fy_foreach(fragment, fragments) {
		llstart = fy_get(fragment, "start", -1LL);
		llend = fy_get(fragment, "end", -1LL);
		/* A fragment that does not describe the source ends the walk. */
		if (llstart < 0 || llend < llstart ||
		    (unsigned long long)llend > len ||
		    (size_t)llstart < pos)
			return ops->whole(user, md, len);
		start = (size_t)llstart;
		end = (size_t)llend;
		rc = ops->gap(user, md + pos, start - pos,
			      fragment_unit(fy_get(fragment, "kind")));
		if (rc)
			return rc;

		memset(&f, 0, sizeof(f));
		f.unit = fragment_unit(fy_get(fragment, "kind"));
		f.frag = fragment;
		f.content = fy_invalid;
		f.md = md + start;
		f.len = end - start;
		glang = fy_get(fragment, "lang");
		f.lang = fy_castp(&glang, "");
		gtool = fy_get(fragment, "tool");
		f.tool = fy_castp(&gtool, "");
		if (f.unit == FYAI_FLOW_TOOL_RESULT) {
			f.content = fy_get(results, (*result_pos)++, fy_invalid);
			/* A fragment stored before tool metadata names the shape. */
			if (fy_str_empty(f.tool) && !fy_str_empty(f.lang))
				f.tool = "read_file";
			else if (fy_str_empty(f.tool) && !fy_is_string(f.content))
				f.tool = "shell";
		}
		f.preview_lines = fyai_tool_preview_lines(cfg, f.tool);
		/* A command shows its first rows and a count of the rest. */
		f.command = f.unit == FYAI_FLOW_TOOL_BODY &&
			    cfg->tool_command_lines > 0 &&
			    fyai_tool_has(f.tool, FYAI_TOOL_COMMAND_BODY);
		if (f.command)
			f.preview_lines = cfg->tool_command_lines;
		if (f.unit == FYAI_FLOW_TOOL_HEAD) {
			gcause = fy_get(fragment, "cause");
			f.ok = !fy_equal(fy_get(fragment, "ok"), fy_false);
			f.cause = fy_castp(&gcause, "");
			gcall = fy_get(fragment, "call");
			f.call = fy_castp(&gcall, "");
			fyai_tool_meter_parse(fy_get(fragment, "meter"),
					      &f.meter);
		}
		if (f.unit == FYAI_FLOW_PROSE &&
		    fy_equal(fy_get(fragment, "kind"), "image"))
			display_image_locate(ctx, fragment, f.md, f.len);
		rc = ops->unit(user, &f);
		if (rc)
			return rc;
		pos = end;
	}
	return ops->gap(user, md + pos, len - pos, FYAI_FLOW_PROSE);
}

struct render_walk {
	struct fyai_ctx *ctx;
};

/* The context that this object stands on. */
static inline struct fyai_ctx *render_walk_ctx(const struct render_walk *o)
{
	return o->ctx;
}

/* Test if the range presents anything. */
static bool range_has_content(const char *md, size_t len)
{
	size_t i;

	for (i = 0; i < len; i++)
		if (!isspace((unsigned char)md[i]))
			return true;
	return false;
}

static int render_walk_gap(void *user, const char *md, size_t len,
			   enum fyai_flow_unit next)
{
	struct render_walk *w = user;
	struct fyai_flow *flow;
	int rc;

	if (!range_has_content(md, len))
		return 0;
	flow = fyai_sink_flow(render_walk_ctx(w)->out->sink);
	/* A gap inside a tool exchange is part of that exchange. */
	if (!flow || !fyai_flow_unit_is_tool(flow->prev) ||
	    !fyai_flow_unit_is_tool(next)) {
		rc = fyai_sink_unit(render_walk_ctx(w)->out->sink, FYAI_SINK_TRANSCRIPT,
				    FYAI_FLOW_PROSE);
		if (rc)
			return rc;
	}
	return fyai_display_markdown_range(render_walk_ctx(w), md, 0, len);
}

static int render_walk_whole(void *user, const char *md, size_t len)
{
	struct render_walk *w = user;

	(void)len;
	return fyai_render_display_output(render_walk_ctx(w), "assistant", md);
}

static int render_walk_unit(void *user, const struct fyai_fragment *f)
{
	struct render_walk *w = user;
	struct fyai_ctx *ctx = render_walk_ctx(w);
	struct fyai_cfg *cfg = ctx->cfg;
	char *yaml;
	int rc;

	switch (f->unit) {
	case FYAI_FLOW_TOOL_HEAD:
		rc = fyai_display_tool_head(ctx, f->md, f->len, f->ok,
					    f->cause, &f->meter, f->call);
		fyai_error_check(ctx, !rc, out, "could not replay a tool title");
		return 0;
	case FYAI_FLOW_TOOL_BODY:
		rc = fyai_sink_unit(ctx->out->sink, FYAI_SINK_TRANSCRIPT, f->unit);
		fyai_error_check(ctx, !rc, out, "could not fence a tool body");
		rc = fyai_display_tool_body(ctx, f->md, f->len, f->lang,
					    f->preview_lines > 0 ?
					    (size_t)f->preview_lines : 0,
					    f->command);
		fyai_error_check(ctx, !rc, out, "could not replay a tool body");
		return 0;
	case FYAI_FLOW_TOOL_TEXT:
		if (!strcmp(f->tool, "diff")) {
			rc = fyai_diff_draw(ctx, f->md, f->len, f->preview_lines);
			fyai_error_check(ctx, !rc, out,
					 "could not replay a tool diff");
			return 0;
		}
		/* Recorded terminal source draws as a tool result. */
		rc = fyai_sink_unit(ctx->out->sink, FYAI_SINK_TRANSCRIPT, f->unit);
		fyai_error_check(ctx, !rc, out, "could not fence a tool screen");
		fyai_print_tool_separator(ctx->out->sink, cfg);
		fyai_print_fenced(ctx->out->sink, cfg, f->md, f->len,
				  *f->lang ? f->lang : NULL, fy_invalid,
				  f->preview_lines < 0 ? 0 :
				  (size_t)f->preview_lines);
		return 0;
	case FYAI_FLOW_TOOL_RESULT:
		fyai_error_check(ctx, fy_is_valid(f->content), out,
				 "missing a stored tool result");
		rc = fyai_sink_unit(ctx->out->sink, FYAI_SINK_TRANSCRIPT, f->unit);
		fyai_error_check(ctx, !rc, out, "could not fence a tool result");
		/* The stored source is the Markdown the tool wrote for the user. */
		if (!strcmp(f->lang, FYAI_RESULT_MARKDOWN)) {
			fyai_render_tool_markdown(ctx->out->sink, cfg, f->md, f->len);
			return 0;
		}
		/* Match live rendering by formatting JSON MCP results as YAML. */
		yaml = fyai_mcp_result_yaml(ctx, f->tool, f->content);
		if (yaml) {
			fyai_render_tool_result(ctx->out->sink, cfg,
						fy_value(fyai_ctx_transient_gb(ctx), yaml),
						"yaml", f->preview_lines);
			free(yaml);
			return 0;
		}
		fyai_render_tool_result(ctx->out->sink, cfg, f->content, f->lang,
					f->preview_lines);
		return 0;
	default:
		break;
	}
	rc = fyai_display_markdown_range(ctx, f->md, 0, f->len);
	fyai_error_check(ctx, !rc, out, "could not replay assistant Markdown");
	return 0;
out:
	return -1;
}

static const struct fyai_fragment_ops render_walk_ops = {
	.gap = render_walk_gap,
	.unit = render_walk_unit,
	.whole = render_walk_whole,
};

static int fyai_display_assistant_output(struct fyai_ctx *ctx,
					 fy_generic output,
					 const char *md,
					 fy_generic tool_results,
					 size_t *tool_result_pos)
{
	struct render_walk w = { .ctx = ctx };

	(void)md;
	return fyai_fragment_walk(ctx, output, tool_results, tool_result_pos,
				  &render_walk_ops, &w);
}


/* The stored tool results of a turn range, in fragment order. */
static fy_generic fyai_tool_results(struct fyai_ctx *ctx,
				    const struct fyai_turn_stack *stack,
				    size_t lo, size_t hi)
{
	struct fy_generic_builder *gb;
	struct fyai_msg_class c;
	fy_generic msgs, msg, result;
	fy_generic results;
	size_t i;

	gb = fyai_ctx_transient_gb(ctx);
	fyai_error_check(ctx, gb, err_out, "could not collect tool results");
	results = fy_seq_empty;
	for (i = lo; i < hi; i++) {
		msgs = fy_get(stack->items[i], "messages", fy_seq_empty);
		fy_foreach(msg, msgs) {
			c = fyai_classify_message(msg);
			if (!fyai_msg_is_tool_result(&c, &result))
				continue;
			results = fy_append(gb, results, result);
			fyai_error_check(ctx, fy_is_valid(results), err_out,
					 "could not collect a tool result");
		}
	}
	return results;

err_out:
	return fy_seq_empty;
}

/* A stored slash command: its card, then the output it drew into the
 * transcript, which the record keeps as the rows that were presented. */
static void fyai_display_command_output(struct fyai_ctx *ctx,
					fy_generic output, const char *line)
{
	fy_generic gtext = fy_get(output, "output");
	const char *text = fy_castp(&gtext, "");
	size_t len = strlen(text);
	struct fyai_buf washed = {0};
	uint32_t bg;

	(void)fyai_render_display_output(ctx, "user", line);
	if (!len)
		return;
	(void)fyai_sink_unit(ctx->out->sink, FYAI_SINK_TRANSCRIPT, FYAI_FLOW_NOTICE);
	if (markdown_command_ground(ctx->cfg, &bg) &&
	    !markdown_ground_rows(ctx->cfg, bg, text, len, &washed) &&
	    washed.len)
		(void)fyai_sink_write(ctx->out->sink, FYAI_SINK_TRANSCRIPT,
				      washed.data, washed.len);
	else
		(void)fyai_sink_write(ctx->out->sink, FYAI_SINK_TRANSCRIPT, text,
				      len);
	free(washed.data);
	if (text[len - 1] != '\n')
		(void)fyai_sink_write(ctx->out->sink, FYAI_SINK_TRANSCRIPT, "\n", 1);
}

/*
 * Give the display the image attachments that the stored messages of turns
 * [@lo, @hi) carry, so the cards of their user outputs can draw them.
 */
static void fyai_display_stored_images(struct fyai_ctx *ctx,
				       const struct fyai_turn_stack *stack,
				       size_t lo, size_t hi)
{
	fy_generic msg, part, content;
	unsigned int cw, ch;
	size_t i;

	if (!display_gfx(ctx, &cw, &ch))
		return;
	for (i = lo; i < hi; i++)
		fy_foreach(msg, fy_get(stack->items[i], "messages", fy_seq_empty)) {
			content = fy_get(msg, "content", fy_seq_empty);
			if (!fy_is_sequence(content))
				continue;
			fy_foreach(part, content) {
				if (!fyai_media_part_has_bytes(part))
					continue;
				(void)fyai_display_image_keep(ctx,
					fy_get(part, "digest", ""),
					fy_get(part, "media_type", ""),
					fy_get(part, "width", 0LL),
					fy_get(part, "height", 0LL),
					fy_get(part, "data", fy_invalid),
					"");
			}
		}
}

static int fyai_display_stored_outputs(struct fyai_ctx *ctx,
				       const struct fyai_turn_stack *stack,
				       size_t lo, size_t hi, bool *emitted_io)
{
	struct fyai_cfg *cfg = ctx->cfg;
	struct fyai_display_args *args = &cfg->cmd.args.display;
	fy_generic outputs, output;
	fy_generic tool_results;
	const char *tag, *md;
	size_t i;
	size_t tool_result_pos = 0;
	bool emitted = *emitted_io;

	tool_results = fyai_tool_results(ctx, stack, lo, hi);
	fyai_display_stored_images(ctx, stack, lo, hi);

	for (i = lo; i < hi; i++) {
		outputs = fy_get(stack->items[i], "display_outputs", fy_seq_empty);
		fy_foreach(output, outputs) {
			tag = fy_get(output, "tag", "assistant");
			md = fy_get(output, "markdown", "");
			if (!cfg->transcript_system && fy_equal(tag, "system"))
				continue;
			if (args->raw && emitted)
				(void)fyai_sink_write(ctx->out->sink,
					FYAI_SINK_TRANSCRIPT, "\n\n", 2);
			if (emitted &&
			    fy_any_equal(tag, "user", "agent", "system") &&
			    cfg->turn_separator &&
			    *cfg->turn_separator) {
				if (args->raw) {
					(void)fyai_sink_write(ctx->out->sink,
						FYAI_SINK_TRANSCRIPT,
						cfg->turn_separator,
						strlen(cfg->turn_separator));
					(void)fyai_sink_write(ctx->out->sink,
						FYAI_SINK_TRANSCRIPT, "\n\n", 2);
				} else
					(void)fyai_sink_markdown(ctx->out->sink,
						FYAI_SINK_TRANSCRIPT,
						cfg->turn_separator);
			}
			if (args->raw)
				(void)fyai_sink_write(ctx->out->sink,
					FYAI_SINK_TRANSCRIPT, md, strlen(md));
			else if (fy_equal(tag, "assistant")) {
				if (fyai_display_assistant_output(ctx, output, md,
						tool_results,
						&tool_result_pos))
					return -1;
			} else if (fy_equal(tag, "command"))
				fyai_display_command_output(ctx, output, md);
			else
				(void)fyai_render_display_output(ctx, tag, md);
			emitted = true;
		}
	}
	*emitted_io = emitted;
	return 0;
}

struct fyai_display_render {
	struct fyai_ctx *ctx;
	struct fyai_cfg *cfg;
	struct fyai_display_args *args;
	struct fy_generic_builder *tgb;
	const struct fyai_turn_stack *stack;
	fy_generic reads;		/* call id to path, built in tgb */
	FILE *mf;
	char *md;
	size_t mdlen;
	bool prev_tool;
	bool emitted;
};

/* The context that this object stands on. */
static inline struct fyai_ctx *fyai_display_render_ctx(const struct fyai_display_render *o)
{
	return o->ctx;
}

static void fyai_display_scan_reads(struct fyai_display_render *view,
				    size_t lo, size_t hi)
{
	fy_generic msgs;
	fy_generic m;
	size_t i;

	for (i = lo; i < hi; i++) {
		msgs = fy_get(view->stack->items[i], "messages", fy_seq_empty);
		fy_foreach(m, msgs)
			view->reads = fyai_read_map_scan(view->tgb, view->reads, m);
	}
}

/* Flush pending markdown and start a fresh buffer for an inline result. */
static int fyai_display_flush_reopen(struct fyai_display_render *view)
{
	int rc;

	rc = fclose(view->mf);
	view->mf = NULL;
	fyai_error_check(fyai_display_render_ctx(view), !rc, out,
			 "could not finish the display buffer");
	if (view->md)
		(void)fyai_sink_markdown(fyai_display_render_ctx(view)->out->sink, FYAI_SINK_TRANSCRIPT,
					 view->md);
	free(view->md);
	view->md = NULL;
	view->mdlen = 0;
	view->mf = open_memstream(&view->md, &view->mdlen);
	fyai_error_check(fyai_display_render_ctx(view), view->mf, out,
			 "could not create the display buffer");
	return 0;
out:
	return -1;
}

static int fyai_display_reasoning(struct fyai_display_render *view,
				  fy_generic turn, size_t message_count)
{
	char *rmd;
	size_t rlen;
	FILE *rf;
	bool any;
	int rc;

	if (!message_count)
		return 0;
	rmd = NULL;
	rlen = 0;
	rf = open_memstream(&rmd, &rlen);
	fyai_error_check(fyai_display_render_ctx(view), rf, out,
			 "could not create the reasoning display buffer");
	any = fyai_emit_turn_reasoning(fyai_display_render_ctx(view)->cfg, rf, view->tgb, turn,
				       view->cfg->thinking);
	rc = fclose(rf);
	rf = NULL;
	fyai_error_check(fyai_display_render_ctx(view), !rc, out,
			 "could not finish the reasoning display buffer");
	if (any) {
		if (view->emitted)
			fprintf(view->mf, "%s\n\n", view->cfg->turn_separator);
		fputs(rmd, view->mf);
		view->prev_tool = true;
		view->emitted = true;
	}
	free(rmd);
	return 0;
out:
	if (rf)
		fclose(rf);
	free(rmd);
	return -1;
}

static int fyai_display_message(struct fyai_display_render *view,
				fy_generic message)
{
	struct fyai_msg_class c;
	fy_generic result;
	char *rlang;
	int rc;

	c = fyai_classify_message(message);
	if (c.skip || (!view->cfg->transcript_system &&
		       fy_equal(c.role, "system")))
		return 0;

	if (c.is_str && fy_equal(c.role, "user") && !view->args->raw &&
	    view->cfg->markdown && fyai_display_render_ctx(view)->tty->stdout_tty) {
		rc = fyai_display_flush_reopen(view);
		fyai_error_check(fyai_display_render_ctx(view), !rc, out,
				 "could not flush the display buffer");
		if (view->emitted)
			(void)fyai_sink_write(fyai_display_render_ctx(view)->out->sink,
					      FYAI_SINK_TRANSCRIPT, "\n", 1);
		fyai_print_user_turn(fyai_display_render_ctx(view), fyai_msg_text(&c), false);
		view->prev_tool = true;
		view->emitted = true;
		return 0;
	}

	if (!view->args->raw && view->cfg->markdown &&
	    fyai_msg_is_tool_result(&c, &result)) {
		rc = fyai_display_flush_reopen(view);
		fyai_error_check(fyai_display_render_ctx(view), !rc, out,
				 "could not flush the display buffer");
		rlang = fyai_read_result_lang(view->reads, &c);
		fyai_render_tool_result(fyai_display_render_ctx(view)->out->sink, view->cfg, result, rlang,
					view->cfg->tool_preview_lines);
		free(rlang);
		view->prev_tool = c.tool_related;
		view->emitted = true;
		return 0;
	}

	if (view->emitted &&
	    !(view->prev_tool && (c.tool_related || c.is_assistant)))
		fprintf(view->mf, "%s\n\n", view->cfg->turn_separator);
	rlang = fyai_read_result_lang(view->reads, &c);
	fyai_emit_message_md(fyai_display_render_ctx(view), view->mf, view->tgb, &c,
				     view->cfg->tool_preview_lines, rlang,
				     view->cfg->thinking);
	free(rlang);
	view->prev_tool = c.tool_related;
	view->emitted = true;
	return 0;
out:
	return -1;
}

static int fyai_display_message_list(struct fyai_display_render *view,
				     fy_generic messages)
{
	fy_generic message;
	int rc;

	fy_foreach(message, messages) {
		rc = fyai_display_message(view, message);
		fyai_error_check(fyai_display_render_ctx(view), !rc, out,
				 "could not render a display message");
	}
	return 0;
out:
	return -1;
}

static int fyai_display_turns(struct fyai_display_render *view,
				      size_t lo, size_t hi)
{
	fy_generic msgs;
	size_t i;
	int rc;

	for (i = lo; i < hi; i++) {
		msgs = fy_get(view->stack->items[i], "messages", fy_seq_empty);
		rc = fyai_display_reasoning(view, view->stack->items[i],
					    fy_len(msgs));
		fyai_error_check(fyai_display_render_ctx(view), !rc, out,
				 "could not render turn reasoning");
		rc = fyai_display_message_list(view, msgs);
		fyai_error_check(fyai_display_render_ctx(view), !rc, out,
				 "could not render turn messages");
	}
	return 0;
out:
	return -1;
}

static int fyai_display_finish(struct fyai_display_render *view)
{
	int rc;

	rc = fclose(view->mf);
	view->mf = NULL;
	fyai_error_check(fyai_display_render_ctx(view), !rc, out,
			 "could not finish the display buffer");
	if (view->md) {
		if (view->args->raw)
			(void)fyai_sink_write(fyai_display_render_ctx(view)->out->sink,
					      FYAI_SINK_TRANSCRIPT, view->md,
					      strlen(view->md));
		else
			(void)fyai_sink_markdown(fyai_display_render_ctx(view)->out->sink,
						 FYAI_SINK_TRANSCRIPT,
						 view->md);
	}
	free(view->md);
	view->md = NULL;
	if (fyai_display_render_ctx(view)->tty->stdout_tty && !view->args->raw)
		(void)fyai_sink_write(fyai_display_render_ctx(view)->out->sink, FYAI_SINK_TRANSCRIPT,
				      "\n", 1);
	return 0;
out:
	return -1;
}

/* Find the end of the exchange that starts at @start. */
static size_t fyai_display_exchange_end(const struct fyai_turn_stack *stack,
					size_t start, size_t hi)
{
	fy_generic msgs, msg;
	size_t i;
	bool user;

	for (i = start + 1; i < hi; i++) {
		user = false;
		msgs = fy_get(stack->items[i], "messages", fy_seq_empty);
		fy_foreach(msg, msgs) {
			if (fy_any_equal(fy_get(msg, "role"), "user", "agent")) {
				user = true;
				break;
			}
		}
		if (user)
			return i;
	}
	return hi;
}

/*
 * Render [lo, hi) from the canonical messages, for an exchange that has no
 * stored display output to replay. Owns the buffer it renders through.
 */
static int fyai_display_reconstructed(struct fyai_ctx *ctx,
				      struct fy_generic_builder *tgb,
				      struct fyai_turn_stack *stack,
				      size_t lo, size_t hi)
{
	struct fyai_display_render view;
	int close_rc;
	int rc;

	memset(&view, 0, sizeof(view));
	view.ctx = ctx;
	view.cfg = ctx->cfg;
	view.args = &ctx->cfg->cmd.args.display;
	view.tgb = tgb;
	view.stack = stack;
	view.reads = fy_map_empty;
	view.mf = open_memstream(&view.md, &view.mdlen);
	rc = -1;
	fyai_error_check(ctx, view.mf, out, "could not create the display buffer");
	fyai_display_scan_reads(&view, lo, hi);
	rc = fyai_display_turns(&view, lo, hi);
	fyai_error_check(ctx, !rc, out, "could not render the conversation");
	rc = fyai_display_finish(&view);
	fyai_error_check(ctx, !rc, out,
			 "could not finish the conversation display");
	rc = 0;
out:
	if (view.mf) {
		close_rc = fclose(view.mf);
		view.mf = NULL;
		if (close_rc) {
			fyai_error(ctx, "could not close the display buffer");
			rc = -1;
		}
	}
	free(view.md);
	return rc;
}

/*
 * Human-digestible rendering of the canonical conversation: each message
 * becomes prose rendered through markdown. Unlike `dump`, this is
 * not a faithful serialization - tool results (command output) are reduced
 * to a one-line size summary rather than reproduced verbatim, and assistant
 * tool calls are shown as the invoked command. Honors --first/--last/--range
 * as user-visible exchanges: one user message plus the assistant/tool records
 * that follow it.
 */
/* Replay a turn window one exchange at a time. */
static int fyai_display_window(struct fyai_ctx *ctx,
			       struct fy_generic_builder *tgb,
			       struct fyai_turn_stack *stack,
			       size_t lo, size_t hi, bool *emitted_io)
{
	size_t seg;
	size_t seg_end;
	int rc;

	for (seg = lo; seg < hi; seg = seg_end) {
		seg_end = fyai_display_exchange_end(stack, seg, hi);
		if (fyai_display_outputs_complete(ctx, stack, seg, seg_end)) {
			rc = fyai_display_stored_outputs(ctx, stack, seg,
							 seg_end, emitted_io);
			fyai_error_check(ctx, !rc, err_out,
					 "could not replay stored output");
		} else {
			rc = fyai_display_reconstructed(ctx, tgb, stack, seg,
							seg_end);
			fyai_error_check(ctx, !rc, err_out,
					 "could not reconstruct output");
			*emitted_io = true;
		}
	}
	return 0;

err_out:
	return -1;
}

int fyai_display_foreach_turn(struct fyai_ctx *ctx,
			      const struct fyai_turn_selector_args *sel,
			      int (*fn)(void *arg, fy_generic turn), void *arg)
{
	struct fyai_turn_stack stack;
	size_t lo, hi, i;
	int rc;

	memset(&stack, 0, sizeof(stack));
	rc = fyai_turn_stack_init(&stack, ctx->turn->last_message, fy_invalid);
	fyai_error_check(ctx, !rc, out, "could not read the conversation");
	fyai_exchange_window(sel, &stack, &lo, &hi);
	for (i = lo; !rc && i < hi; i++)
		rc = fn(arg, stack.items[i]);
out:
	fyai_turn_stack_cleanup(&stack);
	return rc ? -1 : 0;
}

int fyai_display_view(struct fyai_ctx *ctx)
{
	struct fyai_cfg *cfg = ctx->cfg;
	struct fyai_display_args *args = &cfg->cmd.args.display;
	const char *saved_tool_detail = cfg->tool_detail;
	struct fy_generic_builder_cfg gcfg;
	struct fy_generic_builder *tgb;
	struct fyai_turn_stack stack;
	size_t lo;
	size_t hi;
	bool emitted;
	int rc;

	tgb = NULL;
	memset(&stack, 0, sizeof(stack));
	rc = -1;
	if (args->tool_detail)
		cfg->tool_detail = args->tool_detail;
	memset(&gcfg, 0, sizeof(gcfg));
	gcfg.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED;
	tgb = fy_generic_builder_create(&gcfg);
	fyai_error_check(ctx, tgb, err_out,
			 "could not create display storage");

	rc = fyai_turn_stack_init(&stack, ctx->turn->last_message, fy_invalid);
	fyai_error_check(ctx, !rc, err_out,
			 "could not read the conversation");

	fyai_exchange_window(&args->turn_sel, &stack, &lo, &hi);
	/*
	 * Select stored or reconstructed output for each exchange.
	 */
	emitted = false;
	rc = fyai_display_window(ctx, tgb, &stack, lo, hi, &emitted);
	fyai_error_check(ctx, !rc, err_out,
			 "could not render the conversation");
	if (ctx->tty->stdout_tty && !args->raw)
		(void)fyai_sink_write(ctx->out->sink, FYAI_SINK_TRANSCRIPT, "\n", 1);
	rc = 0;

err_out:
	cfg->tool_detail = saved_tool_detail;
	fyai_turn_stack_cleanup(&stack);
	/* Only the UI outlives a view; a batch run frees its image cache. */
	if (ctx->screen && !ctx->screen->ui)
		fyai_display_images_release(ctx);
	if (tgb)
		fy_generic_builder_destroy(tgb);
	return rc;
}

/* Count rows after rendering Markdown at @width columns. */
size_t fyai_display_source_rows(const struct fyai_cfg *cfg, const char *md,
				size_t len, size_t width)
{
	size_t rows = 0;

	if (!width || markdown_measure_rows(cfg, md, len, width, &rows))
		return 0;
	return rows;
}

/* Count rows through the renderer the pass keeps. */
static size_t measure_rows(struct fymd_renderer *m, const char *md,
			   size_t len)
{
	size_t rows = 0;

	if (!m || fymd_measure_rows(m, md, len, &rows))
		return 0;
	return rows;
}

/*
 * Rows a capped fragment contributes. Only the preview reaches the screen,
 * thus measure a prefix that can fill it.
 */
static size_t measure_capped_rows(struct fymd_renderer *m, const char *md,
				  size_t len, size_t cap)
{
	size_t probe;
	size_t rows;
	size_t lines;
	size_t i;

	/* Take one line more than the cap can show, at a line boundary. */
	lines = 0;
	probe = len;
	for (i = 0; i < len; i++) {
		if (md[i] != '\n')
			continue;
		lines++;
		if (lines > cap + 1) {
			probe = i + 1;
			break;
		}
	}
	rows = measure_rows(m, md, probe);
	if (probe < len && rows < cap)
		rows = measure_rows(m, md, len);
	return rows < cap ? rows : cap;
}

/* The source lines a stored tool result holds. */
static size_t fyai_content_lines(fy_generic content)
{
	fy_generic item;
	fy_generic part;
	const char *s;
	size_t lines;
	size_t i;

	if (fy_is_string(content)) {
		s = fy_castp(&content, "");
		lines = 0;
		for (i = 0; s[i]; i++)
			if (s[i] == '\n' || !s[i + 1])
				lines++;
		return lines;
	}
	if (!fy_is_valid(content) || fy_is_null(content))
		return 0;
	lines = 0;
	fy_foreach(item, content) {
		part = fy_get(item, "stdout");
		lines += fyai_content_lines(part);
		part = fy_get(item, "stderr");
		lines += fyai_content_lines(part);
	}
	return lines;
}

/*
 * Rows a stored tool result contributes. The replay renders the message,
 * thus the fragment span does not give its size.
 */
static size_t fyai_display_result_rows(fy_generic content, int preview)
{
	size_t lines;

	if (!preview)
		return 0;
	lines = fyai_content_lines(content);
	if (!lines)
		return 0;
	if (preview > 0 && lines > (size_t)preview)
		lines = (size_t)preview + 1;
	/* The separator and the two fence rows. */
	return lines + 3;
}

/*
 * Measure stored output with tool preview limits applied. It drives the render
 * walk and the same manager, so the recap window measures the rows it draws.
 */
struct measure_walk {
	struct fyai_ctx *ctx;
	struct fymd_renderer *m;
	struct fyai_flow flow;
	size_t rows;
};

/* The context that this object stands on. */
static inline struct fyai_ctx *measure_walk_ctx(const struct measure_walk *o)
{
	return o->ctx;
}

static int measure_walk_gap(void *user, const char *md, size_t len,
			    enum fyai_flow_unit next)
{
	struct measure_walk *w = user;
	struct fyai_flow_sep sep;

	if (range_has_content(md, len) &&
	    (!fyai_flow_unit_is_tool(w->flow.prev) ||
	     !fyai_flow_unit_is_tool(next))) {
		sep = fyai_flow_before(&w->flow, FYAI_FLOW_PROSE);
		w->rows += fyai_flow_sep_rows(&sep);
		fyai_flow_emitted(&w->flow, FYAI_FLOW_PROSE, true);
	}
	w->rows += measure_rows(w->m, md, len) +
		   display_images_extra_rows(measure_walk_ctx(w), md, len);
	return 0;
}

static int measure_walk_whole(void *user, const char *md, size_t len)
{
	struct measure_walk *w = user;

	w->rows = measure_rows(w->m, md, len) +
		  display_images_extra_rows(measure_walk_ctx(w), md, len);
	return 0;
}

static int measure_walk_unit(void *user, const struct fyai_fragment *f)
{
	struct measure_walk *w = user;
	struct fyai_flow_sep sep;
	size_t cap;
	char *md;

	if (f->unit == FYAI_FLOW_TOOL_TEXT && !strcmp(f->tool, "diff") &&
	    !strcmp(measure_walk_ctx(w)->cfg->tool_diff_view, "none"))
		return 0;
	sep = fyai_flow_before(&w->flow, f->unit);
	w->rows += fyai_flow_sep_rows(&sep);
	fyai_flow_emitted(&w->flow, f->unit, true);

	/* Include the preview and the row that reports the omission. */
	cap = f->preview_lines > 0 ? (size_t)f->preview_lines + 1 : 0;
	md = NULL;
	if (f->unit == FYAI_FLOW_TOOL_TEXT && !strcmp(f->tool, "diff"))
		md = fyai_diff_view_source(measure_walk_ctx(w), f->md, f->len,
					   false);
	if (md) {
		w->rows += measure_rows(w->m, md, strlen(md));
		free(md);
	} else if (f->unit == FYAI_FLOW_TOOL_RESULT &&
	    !strcmp(f->lang, FYAI_RESULT_MARKDOWN))
		w->rows += measure_rows(w->m, f->md, f->len);
	else if (f->unit == FYAI_FLOW_TOOL_RESULT)
		w->rows += fyai_display_result_rows(f->content,
						    f->preview_lines);
	else if (f->unit == FYAI_FLOW_TOOL_HEAD || !cap)
		w->rows += measure_rows(w->m, f->md, f->len);
	else
		w->rows += measure_capped_rows(w->m, f->md, f->len, cap);
	return 0;
}

static const struct fyai_fragment_ops measure_walk_ops = {
	.gap = measure_walk_gap,
	.unit = measure_walk_unit,
	.whole = measure_walk_whole,
};

static size_t fyai_display_output_rows(struct fyai_ctx *ctx,
				       struct fymd_renderer *m,
				       fy_generic output, fy_generic results,
				       size_t *result_pos)
{
	struct measure_walk w;
	fy_generic gtext;
	const char *text;
	size_t rows;

	memset(&w, 0, sizeof(w));
	w.ctx = ctx;
	w.m = m;
	fyai_flow_reset(&w.flow, ctx->cfg);
	(void)fyai_fragment_walk(ctx, output, results, result_pos,
				 &measure_walk_ops, &w);
	rows = w.rows;
	/* A command keeps the rows its output drew, and the row above them. */
	if (fy_equal(fy_get(output, "tag"), "command")) {
		gtext = fy_get(output, "output");
		text = fy_castp(&gtext, "");
		if (*text)
			rows += 1 + fyai_count_newlines(text, strlen(text)) +
				(text[strlen(text) - 1] != '\n');
	}
	return rows;
}

/* Estimate the rendered rows for one exchange. */
static size_t fyai_display_exchange_rows(struct fyai_ctx *ctx,
					 struct fymd_renderer *m,
					 const struct fyai_turn_stack *stack,
					 size_t lo, size_t hi, size_t budget)
{
	struct fyai_flow_sep sep;
	struct fyai_flow flow;
	fy_generic outputs;
	fy_generic output;
	fy_generic results;
	size_t result_pos;
	size_t rows;
	size_t stored;
	size_t i;
	bool stored_replay;

	/* A turn with no stored output draws nothing on the stored path. */
	stored_replay = fyai_display_outputs_complete(ctx, stack, lo, hi);
	results = fyai_tool_results(ctx, stack, lo, hi);
	result_pos = 0;
	rows = 0;
	for (i = lo; i < hi; i++) {
		outputs = fy_get(stack->items[i], "display_outputs",
				 fy_seq_empty);
		stored = 0;
		fy_foreach(output, outputs) {
			rows += fyai_display_output_rows(ctx, m, output,
							 results, &result_pos);
			stored++;
			/* The window is settled once the screen is full. */
			if (rows > budget)
				return rows + 1;
		}
		if (!stored && !stored_replay)
			rows += 4 * fy_len(fy_get(stack->items[i], "messages",
						  fy_seq_empty));
		if (rows > budget)
			return rows + 1;
	}
	/* The separation between exchanges. */
	fyai_flow_reset(&flow, ctx->cfg);
	fyai_flow_emitted(&flow, FYAI_FLOW_PROSE, true);
	sep = fyai_flow_before(&flow, FYAI_FLOW_USER_CARD);
	return rows + fyai_flow_sep_rows(&sep);
}

size_t fyai_display_turn_range_rows(struct fyai_ctx *ctx,
				    struct fymd_renderer *m,
				    struct fyai_turn_stack *stack, size_t lo,
				    size_t hi)
{
	if (!ctx || !m || !stack || lo >= hi || hi > stack->count)
		return 0;
	return fyai_display_exchange_rows(ctx, m, stack, lo, hi,
					  SIZE_MAX / 2);
}

/* Return the transcript screen height. */
static int display_screen_rows(struct fyai_ctx *ctx)
{
	int cols = 0;
	int rows = 0;

	if (!fyai_ui_size(ctx, &cols, &rows) && rows > 0)
		return rows;
	return markdown_render_height();
}

/* Repaint recent stored exchanges at the current display width. */
int fyai_display_repaint(struct fyai_ctx *ctx, int rows)
{
	if (!ctx || !ctx->cfg->markdown || !ctx->tty->stdout_tty)
		return 0;
	if (rows <= 0)
		rows = display_screen_rows(ctx);
	/* Reserve rows for display chrome. */
	rows = rows > 8 ? rows - 6 : 0;
	if (rows <= 0)
		return 0;
	return fyai_display_recap(ctx, -1, rows) < 0 ? -1 : 0;
}

int fyai_display_turn_range(struct fyai_ctx *ctx,
			    struct fyai_turn_stack *stack, size_t lo,
			    size_t hi, bool after)
{
	struct fyai_cfg *cfg = ctx->cfg;
	struct fyai_display_args *args = &cfg->cmd.args.display;
	struct fyai_display_args saved_args = *args;
	const char *saved_tool_detail = cfg->tool_detail;
	struct fy_generic_builder_cfg gcfg;
	struct fy_generic_builder *tgb;
	/* The rule between exchanges goes before this one when one stood
	 * before it. */
	bool emitted = after;
	int rc = -1;

	if (!stack || lo >= hi || hi > stack->count)
		return 0;
	memset(args, 0, sizeof(*args));
	memset(&gcfg, 0, sizeof(gcfg));
	gcfg.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED;
	tgb = fy_generic_builder_create(&gcfg);
	fyai_error_check(ctx, tgb, out, "could not create replay storage");
	rc = fyai_display_window(ctx, tgb, stack, lo, hi, &emitted);
	fyai_error_check(ctx, !rc, out, "could not replay the conversation");
out:
	cfg->tool_detail = saved_tool_detail;
	*args = saved_args;
	if (tgb)
		fy_generic_builder_destroy(tgb);
	return rc;
}

/* Replay recent exchanges within the count and row limits. */
int fyai_display_recap(struct fyai_ctx *ctx, int max_exchanges, int max_rows)
{
	struct fyai_cfg *cfg = ctx->cfg;
	struct fyai_display_args *args = &cfg->cmd.args.display;
	struct fyai_display_args saved_args = *args;
	const char *saved_tool_detail = cfg->tool_detail;
	struct fy_generic_builder_cfg gcfg;
	struct fy_generic_builder *tgb;
	struct fyai_turn_stack stack;
	struct fymd_renderer *measurer;
	size_t *starts;
	size_t exchanges;
	size_t budget;
	size_t width;
	size_t rows;
	size_t count;
	size_t shown;
	size_t lo;
	size_t i;
	bool emitted;
	int rc;

	if (!max_exchanges)
		return 0;

	tgb = NULL;
	starts = NULL;
	measurer = NULL;
	shown = 0;
	memset(&stack, 0, sizeof(stack));
	memset(args, 0, sizeof(*args));

	memset(&gcfg, 0, sizeof(gcfg));
	gcfg.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED;
	tgb = fy_generic_builder_create(&gcfg);
	fyai_error_check(ctx, tgb, out, "could not create recap storage");

	rc = fyai_turn_stack_init(&stack, ctx->turn->last_message, fy_invalid);
	fyai_error_check(ctx, !rc, out, "could not read the conversation");
	count = stack.count;
	if (!count)
		goto out;

	starts = calloc(count + 1, sizeof(*starts));
	fyai_error_check(ctx, starts, out, "could not select the recap window");
	exchanges = 0;
	for (i = 0; i < count; i++)
		if (fyai_turn_has_user_message(stack.items[i]))
			starts[exchanges++] = i;
	/* Treat a conversation without user messages as a single exchange. */
	if (!exchanges)
		starts[exchanges++] = 0;
	starts[0] = 0;
	starts[exchanges] = count;

	width = cfg->render_width > 0 ? (size_t)cfg->render_width : 80;
	budget = max_rows > 0 ? (size_t)max_rows : 0;
	if (max_exchanges < 0) {
		measurer = markdown_measurer_create(cfg, width);
		fyai_error_check(ctx, measurer, out,
				 "could not measure the recap window");
	}
	/* Include complete recent exchanges and the first one over budget. */
	rows = 0;
	lo = starts[exchanges - 1];
	for (i = exchanges; i-- > 0; ) {
		if (max_exchanges > 0 && shown == (size_t)max_exchanges)
			break;
		lo = starts[i];
		shown++;
		if (max_exchanges < 0) {
			rows += fyai_display_exchange_rows(ctx, measurer,
							   &stack, starts[i],
							   starts[i + 1],
							   budget - rows);
			if (rows > budget)
				break;
		}
	}

	emitted = false;
	rc = fyai_display_window(ctx, tgb, &stack, lo, count, &emitted);
	fyai_error_check(ctx, !rc, out, "could not replay the conversation");
	if (!emitted)
		shown = 0;

out:
	fymd_renderer_destroy(measurer);
	free(starts);
	cfg->tool_detail = saved_tool_detail;
	*args = saved_args;
	fyai_turn_stack_cleanup(&stack);
	if (tgb)
		fy_generic_builder_destroy(tgb);
	return (int)shown;
}

int fyai_dump_view(struct fyai_ctx *ctx)
{
	struct fyai_cfg *cfg = ctx->cfg;
	struct fyai_dump_args *args = &cfg->cmd.args.dump;
	struct fy_generic_builder_cfg gcfg;
	struct fy_generic_builder *tgb;
	struct fyai_turn_stack stack;
	const char *provider;
	const char *role;
	fy_generic msgs;
	fy_generic out;
	fy_generic ps;
	fy_generic m;
	fy_generic tp;
	const char *note;
	size_t count;
	size_t lo;
	size_t hi;
	size_t i;
	bool providers;
	int rc;

	tgb = NULL;
	memset(&stack, 0, sizeof(stack));
	rc = -1;
	providers = args->provider_stream;

	memset(&gcfg, 0, sizeof(gcfg));
	gcfg.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED;
	tgb = fy_generic_builder_create(&gcfg);
	if (!tgb)
		goto err_out;

	/* The anchored view dumps the full turn graph, no selection. */
	if (args->anchors) {
		emit_generic_to_sink_anchored(ctx, "conversation",
			fy_is_valid(ctx->turn->last_message) ?
			ctx->turn->last_message : fy_null, true, true);
		rc = 0;
		goto err_out;
	}

	if (fyai_turn_stack_init(&stack, ctx->turn->last_message, fy_invalid))
		goto err_out;
	count = stack.count;

	fyai_dump_window(&args->turn_sel, count, &lo, &hi);

	out = fy_seq_empty;
	for (i = lo; i < hi; i++) {
		tp = fyai_turn_provider(stack.items[i]);
		provider = fy_castp(&tp, "");

		if (providers) {
			ps = fy_get(stack.items[i], "provider_stream");

			if (fy_is_invalid(ps) ||
			    fy_is_null(ps))
				continue;
			if (args->decorate) {
				note = fy_sprintfa("turn %zu", i);
				ps = fyai_decorate(tgb, ps, note);
			}
			out = fy_append(tgb, out, ps);
			continue;
		}

		/* canonical: flatten this turn's messages */
		msgs = fy_get(stack.items[i], "messages", fy_seq_empty);

		fy_foreach(m, msgs) {
			if (args->decorate) {
				role = fy_get(m, "role", "");

				if (provider)
					note = fy_sprintfa(
						"turn %zu  role=%s  provider=%s",
						i, role, provider);
				else
					note = fy_sprintfa(
						"turn %zu  role=%s", i, role);
				m = fyai_decorate(tgb, m, note);
			}
			out = fy_append(tgb, out, m);
		}
	}

	fyai_result(ctx, "\n%s:\n", providers ? "provider-streams" : "conversation");
	(void)fy_emit(tgb, out,
		FYOPEF_DISABLE_DIRECTORY | FYOPEF_OUTPUT_TYPE_STDOUT |
		FYOPEF_MODE_YAML_1_2 | FYOPEF_STYLE_PRETTY |
		FYOPEF_WIDTH_INF | FYOPEF_OUTPUT_COMMENTS |
		FYOPEF_BINARY_BASE64, NULL);
	(void)fyai_result(ctx, "\n");

	rc = 0;

err_out:
	fyai_turn_stack_cleanup(&stack);
	if (tgb)
		fy_generic_builder_destroy(tgb);
	return rc;
}

fy_generic fyai_list_turns_data(struct fyai_ctx *ctx,
				struct fy_generic_builder *gb)
{
	struct fyai_turn_stack stack;
	fy_generic out;
	const char *prov;
	const char *role;
	const char *api;
	fy_generic meta;
	fy_generic msgs;
	fy_generic m;
	fy_generic m0;
	fy_generic tp;
	fy_generic type;
	long long tokens;
	size_t count;
	size_t i;

	out = fy_seq_empty;
	if (fyai_turn_stack_init(&stack, ctx->turn->last_message, fy_invalid))
		return fy_invalid;
	count = stack.count;

	if (!count)
		goto out;

	for (i = 0; i < count; i++) {
		msgs = fy_get(stack.items[i], "messages", fy_seq_empty);
		m0 = fy_invalid;
		fy_foreach(m, msgs) {
			m0 = m;
			break;
		}

		role = fy_get(m0, "role", "");
		if (!*role) {
			type = fy_get(m0, "type");
			if (fyai_item_type_is_call(type))
				role = "assistant";
			else if (fyai_item_type_is_call_output(type))
				role = "tool";
			else if (fy_equal(type, "message"))
				role = "assistant";
			else
				role = fy_castp(&type, "");
		}

		if (!*role)
			role = "?";

		tp = fyai_turn_provider(stack.items[i]);
		prov = fy_castp(&tp, "");
		meta = fyai_turn_meta(stack.items[i]);
		tokens = fy_get(fy_get(meta, "usage"), "total", 0LL);
		api = fy_get(meta, "api", "-");

		out = fy_append(gb, out,
			fy_mapping(gb,
				   "index", i,
				   "role", fy_value(gb, role),
				   "provider", fy_value(gb, prov ? prov : "-"),
				   "api", fy_value(gb, api),
				   "tokens", tokens));
	}

out:
	fyai_turn_stack_cleanup(&stack);
	return out;
}

/*
 * Walk the root ref log from the current head back along each root's prev link,
 * newest first: one row per root update - turn commits and turnless config
 * changes alike. The ref column is the content-addressed root value (our commit
 * id); kind distinguishes a head-advancing "turn" from a "config"-only update
 * (head unchanged from the predecessor). Capped so a very long history cannot
 * produce unbounded output. Pre-chain roots (no prev) simply end the walk.
 */
#define FYAI_REFLOG_MAX 500

static bool branch_previous_head_matches(const struct fyai_branch *b)
{
	struct fyai_branch previous;

	return fyai_branch_decode(b->prev, &previous) &&
	       b->head.v == previous.head.v;
}

fy_generic fyai_list_reflog_data(struct fyai_ctx *ctx,
				 struct fy_generic_builder *gb)
{
	struct fyai_branch b;
	fy_generic out, entry;
	const char *kind, *name;
	char ref[256], brief[13];
	long long idx;

	out = fy_seq_empty;
	name = fyai_ctx_branch(ctx);
	entry = ctx->bstate->prev;

	for (idx = 0; idx < FYAI_REFLOG_MAX && fy_is_valid(entry);
	     idx++) {
		if (!fyai_branch_decode(entry, &b))
			break;

		/* Compare heads only when the operation was not stored. */
		if (fy_is_valid(b.op)) {
			kind = fy_castp(&b.op, "");
		} else if (fy_is_valid(b.prev)) {
			kind = branch_previous_head_matches(&b) ? "config" : "turn";
		} else {
			kind = fy_is_valid(b.head) ? "turn" : "config";
		}

		/*
		 * The reference is symbolic. A raw arena address would not
		 * survive gc, which relocates objects; "<branch>@{N}" stays
		 * correct and is what fyai_resolve_ref() accepts back.
		 */
		snprintf(ref, sizeof(ref), "%s@{%lld}", name, idx);
		/* The start of the root is enough to tell two states apart. */
		snprintf(brief, sizeof(brief), "%.12s",
			 fy_get(fy_get(entry, "project", fy_invalid), "root", ""));

		out = fy_append(gb, out,
			fy_mapping(gb,
				   "index", idx,
				   "ref", fy_value(gb, ref),
				   "created", fy_value(gb, (long long)
					fyai_branch_updated(&b)),
				   "model", fy_value(gb,
					fy_get(b.config, "model", "-")),
				   "kind", fy_value(gb, kind),
				   "from", fy_value(gb,
					fy_get(entry, "from", "")),
				   "project", fy_value(gb, brief)));
		/* Validate the next link before following it. */
		if (!fyai_branch_entry_contained(ctx->arena->durable_allocator,
						 b.prev, 1))
			break;
		entry = b.prev;
	}
	return out;
}

fy_generic fyai_list_exchanges_data(struct fyai_ctx *ctx,
				    struct fy_generic_builder *gb)
{
	struct fyai_turn_stack stack;
	size_t *starts;
	fy_generic out;
	const char *prov;
	const char *api;
	fy_generic meta;
	fy_generic tp;
	long long tokens;
	size_t count;
	size_t exchanges;
	size_t i;
	size_t j;

	out = fy_seq_empty;
	starts = NULL;
	if (fyai_turn_stack_init(&stack, ctx->turn->last_message, fy_invalid))
		return fy_invalid;
	count = stack.count;

	if (!count)
		goto out;

	starts = calloc(count + 1, sizeof(*starts));
	if (!starts) {
		out = fy_invalid;
		goto out;
	}

	exchanges = 0;
	for (i = 0; i < count; i++)
		if (fyai_turn_has_user_message(stack.items[i]))
			starts[exchanges++] = i;
	if (!exchanges) {
		starts[exchanges++] = 0;
	} else if (starts[0] > 0) {
		starts[0] = 0;
	}
	starts[exchanges] = count;

	for (i = 0; i < exchanges; i++) {
		prov = "-";
		api = "-";
		tokens = 0;
		for (j = starts[i]; j < starts[i + 1]; j++) {
			tp = fyai_turn_provider(stack.items[j]);
			if (fy_is_valid(tp))
				prov = fy_castp(&tp, "");
			meta = fyai_turn_meta(stack.items[j]);
			api = fy_get(meta, "api", api);
			tokens += fy_get(fy_get(meta, "usage"), "total", 0LL);
		}

		out = fy_append(gb, out,
			fy_mapping(gb,
				   "index", i,
				   "provider", fy_value(gb, prov ? prov : "-"),
				   "api", fy_value(gb, api),
				   "tokens", tokens));
	}

out:
	free(starts);
	fyai_turn_stack_cleanup(&stack);
	return out;
}


/*
 * On entering the interactive loop, show where the conversation stands: a
 * one-line preview of the last reply, or the previous exchanges themselves
 * when they are replayed. The settings of the conversation are on the status
 * row of the display, so they are not said again here.
 */
void fyai_interactive_recap(struct fyai_ctx *ctx)
{
	struct fyai_cfg *cfg = ctx->cfg;
	const char *d;
	const char *r;
	const char *t;
	fy_generic preview;
	fy_generic msgs;
	fy_generic last;
	fy_generic m;
	fy_generic role;
	fy_generic type;
	size_t len;
	size_t i;
	size_t n;
	int replayed;
	int rows;
	bool color;

	color = ansi_color_on(cfg->color, STDERR_FILENO);
	d = color ? markdown_role_on(cfg, "chrome", FYAI_ANSI_DIM) : "";
	r = color ? FYAI_ANSI_RESET : "";
	last = ctx->turn->last_message;
	preview = fy_invalid;

	if (fy_is_invalid(last) || fy_is_null(last))
		return;

	replayed = cfg->recap_exchanges && cfg->markdown && ctx->tty->stdout_tty;

	/* Last assistant reply on the most recent turn, first line only. */
	msgs = fy_get(last, "messages");
	n = fy_len(msgs);
	for (i = n; i-- > 0; ) {
		m = fy_get(msgs, i);
		role = fy_get(m, "role");
		type = fy_get(m, "type");
		if (fy_equal(role, "assistant") ||
		    fy_equal(type, "message")) {
			preview = fyai_item_text(ctx, m);
			break;
		}
	}
	/* A turn that a worker sent has no assistant message: its reply is
	 * the first line that the worker kept. */
	if (!fy_is_string(preview))
		preview = fy_get(last, "reply", fy_invalid);
	if (fy_is_string(preview) && !replayed) {
		t = fy_castp(&preview, "");
		len = strcspn(t, "\n");
		if (len > 78)
			len = 78;
		if (len)
			fyai_report(ctx, "  %s\xe2\x86\xb3 %.*s%s%s\n", d,
				(int)len, t, len == 78 ? "..." : "", r);
	}

	/* Show previous exchanges after the preview. */
	if (replayed) {
		rows = display_screen_rows(ctx);
		rows = rows > 8 ? rows - 6 : 0;
		(void)fyai_display_recap(ctx, cfg->recap_exchanges, rows);
	}
}

/*
 * After linenoise accepts an interactive prompt it leaves the raw "> ..." input
 * line on screen. Erase it and re-display the just-entered text as a user turn:
 * a full-width reverse card rendered by libfymd4c. Only meaningful on a tty
 * with markdown on; otherwise there is nothing to redraw.
 */
/*
 * Emit a blank reverse-card "fence" row: the card background from the styling,
 * then EL (\033[K) to fill the row to the true terminal edge, and a reset. The
 * colour comes from the shipped styling YAML (elements.reverse), read back via
 * markdown_reverse_pair() - no escapes are hard-coded here. @on/@off are that
 * pair; EL and the reset are terminal control, not styling.
 */
/* Write a blank card row through the live or transcript path. */
/*
 * Present card bytes. A live session commits directly. Every other
 * destination writes through the sink.
 */
static void card_write(struct fyai_ctx *ctx, bool live, const char *buf,
		       size_t len)
{
	if (!len)
		return;
	if (live && fyai_ui_active(ctx))
		(void)fyai_ui_commit(ctx, buf, len);
	else
		(void)fyai_sink_write(ctx->out->sink, FYAI_SINK_TRANSCRIPT, buf, len);
}

static void fyai_bubble_fence(struct fyai_ctx *ctx, const char *on,
			      const char *off, bool live)
{
	char *line;

	/* fy_sprintfa() returns frame storage; it is not freed. */
	line = fy_sprintfa("%s\033[K%s\n", on, off);
	if (line)
		card_write(ctx, live, line, strlen(line));
}

/* Draw a user card through the live or transcript path. */
static void fyai_print_card(struct fyai_ctx *ctx, const char *line, bool live);
struct display_image;
/*
 * The most images that one card draws inside its bubble. The card says where:
 * a line of the Markdown that holds only "fyaiimgN" becomes the rows of
 * images[N] once the card is rendered.
 */
#define CARD_IMAGES 8
#define CARD_MARK "fyaiimg"

struct card_images {
	struct display_image *im[CARD_IMAGES];
	size_t n;
};

static char *display_card_mark(struct fyai_ctx *ctx, const char *line,
			       struct card_images *ci);
static void display_card_place(struct fyai_ctx *ctx, struct fyai_buf *rb,
			       const struct card_images *ci);

/*
 * Draw a user card. An event, which is a line for the model in brackets, is
 * drawn as the user should read it: see fyai_event_pretty().
 */
static void fyai_print_user_turn(struct fyai_ctx *ctx, const char *line,
				 bool live)
{
	char *pretty = fyai_event_pretty(line, ctx->cfg->render_width);

	fyai_print_card(ctx, pretty ? pretty : line, live);
	free(pretty);
}

static void fyai_print_card(struct fyai_ctx *ctx, const char *line, bool live)
{
	struct fyai_cfg *cfg = ctx->cfg;
	struct fyai_buf rb = {0};
	struct fyai_flow *flow;
	const char *on;
	const char *off;
	char *quoted;
	char *escaped;
	char *styled;
	char *marked;
	struct card_images ci;
	size_t quotedlen;
	size_t end;
	bool fenced;
	bool line_start;
	int rc;
	FILE *mf;

	quoted = NULL;
	quotedlen = 0;

	if (!cfg->markdown || !ctx->tty->stdout_tty)
		return;

	/*
	 * The card is UI Markdown, so the words cannot place fy-* tags of their
	 * own; an attachment row is bold and in the ref colour.
	 */
	/* An image that the display holds gets a line inside the bubble. */
	marked = display_card_mark(ctx, line, &ci);
	escaped = markdown_ui_escape(marked ? marked : line);
	free(marked);
	styled = escaped ? fyai_media_rows_styled(escaped) : NULL;
	free(escaped);

	/* Render the input as a blockquote so the bubble keeps the "> " rail. */
	mf = styled ? open_memstream(&quoted, &quotedlen) : NULL;
	if (mf) {
		fyai_emit_blockquote(mf, styled);
		fclose(mf);
	}
	free(styled);

	rc = quoted ? markdown_render_reverse(cfg, quoted, quotedlen, &rb, true,
					      cfg->theme_variant) : -1;
	if (rc != 0) {
		/* renderer failed or no width: plain fallback. */
		fyai_result(ctx, "> %s\n", line);
		free(quoted);
		free(rb.data);
		return;
	}
	free(quoted);
	if (ci.n)
		display_card_place(ctx, &rb, &ci);

	/* The card is one unit. Its rows continue it. */
	flow = fyai_sink_flow(ctx->out->sink);
	fenced = markdown_reverse_pair(cfg, &on, &off);
	(void)fyai_sink_unit(ctx->out->sink, FYAI_SINK_TRANSCRIPT,
			     FYAI_FLOW_USER_CARD);
	fyai_flow_emitted(flow, FYAI_FLOW_PROSE, true);

	/* Drop renderer padding rows, including ANSI-only SGR/EL rows. */
	end = terminal_trim_blank_rows(rb.data, rb.len);
	line_start = terminal_text_at_line_start(rb.data, end);
	/*
	 * One blank card row fences the content top and bottom. Without a
	 * loaded styling the card renders unfenced.
	 */
	if (fenced)
		fyai_bubble_fence(ctx, on, off, live);
	card_write(ctx, live, rb.data, end);
	if (end && !line_start)
		card_write(ctx, live, "\n", 1);
	if (fenced)
		fyai_bubble_fence(ctx, on, off, live);
	/* The bottom row of a fenced card is the card, not a blank row. */
	fyai_flow_emitted(flow, FYAI_FLOW_USER_CARD, true);
	free(rb.data);
}

void fyai_echo_user_turn(struct fyai_ctx *ctx, const char *line)
{
	const char *shown;

	if (!ctx || !ctx->cfg->markdown || !ctx->tty->stdout_tty)
		return;
	/*
	 * The card shows the attachment rows beside the words that carry them.
	 * The parts are still pending here: they wait for the message this line
	 * is about to become.
	 */
	shown = fyai_media_pending_display(ctx, line);
	fyai_print_user_turn(ctx, shown ? shown : line, true);
}

/* The most cells an image takes in the transcript. */
#define DISPLAY_IMAGE_MAX_COLS 80
#define DISPLAY_IMAGE_MAX_ROWS 20
/* The boxes of an image that stay in the terminal: a resize makes one each. */
#define DISPLAY_IMAGE_BOXES 4

/*
 * Where the PNG of an image is. FAILED is terminal: nothing converts it.
 *
 *   SOURCE	-draw, converter starts->	CONVERTING
 *   SOURCE	-draw, no converter->		FAILED
 *   CONVERTING	-converter made a PNG->		PNG
 *   CONVERTING	-converter did not->		FAILED
 */
enum display_image_state {
	DISPLAY_IMAGE_PNG,	/* @data is the PNG */
	DISPLAY_IMAGE_SOURCE,	/* @data is another type */
	DISPLAY_IMAGE_CONVERTING,
	DISPLAY_IMAGE_FAILED,
};

struct display_box {
	uint32_t id;		/* of the image in this box */
	int cols, rows;
	unsigned long used;	/* when it was drawn last */
};

/*
 * An image that a card names: the owner sent its bytes with the document of
 * the card. The card is drawn again from its stored text, which holds the
 * digest and no bytes, so the bytes wait here by digest. The terminal keeps
 * what it was sent, so each box of an image is sent one time.
 */
struct display_image {
	struct fyai_display_images *images;
	fy_generic digest;		/* in the builder */
	fy_generic data;		/* in the builder */
	enum fyai_media_type type;
	enum display_image_state state;
	struct fyai_imgconv_job *job;
	long long width, height;
	int blank_w, blank_h;		/* cell pixels, for a placeholder */
	char *target;			/* answer-referenced path, or NULL */
	unsigned long used;
	struct display_box box[DISPLAY_IMAGE_BOXES];
	size_t nbox;
};

/*
 * The images of the transcript of one branch of a screen. Their bytes live in
 * an arena of their own, which is made again without the images that are
 * dropped. A view draws on a copy of the screen that shares this object, so it
 * changes in place and only the release frees it.
 */
struct fyai_display_images {
	struct fyai_ctx *ctx;		/* of the UI, which outlives a view */
	struct fy_generic_builder *gb;
	fy_generic branch;		/* in the builder */
	struct display_image **im;
	size_t n, cap;
	size_t bytes;			/* the bytes of each @data */
	unsigned long clock;
};

static inline struct fyai_ctx *
display_images_ctx(const struct fyai_display_images *images)
{
	return images->ctx;
}

static struct fy_generic_builder *display_images_builder(void)
{
	struct fy_generic_builder_cfg gcfg = {
		.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED,
	};

	return fy_generic_builder_create(&gcfg);
}

static size_t display_image_bytes(const struct display_image *im)
{
	fy_generic data = im->data;
	fy_generic_sized_string raw = fy_castp(&data, fy_szstr_empty);

	return raw.size;
}

/* Record the most recent answer-referenced path for @im. */
static void display_image_name(struct display_image *im, const char *target)
{
	char *copy;

	if (!target || !*target)
		return;
	copy = strdup(target);
	if (!copy)
		return;
	free(im->target);
	im->target = copy;
}

/* Forget @im. The builder keeps its bytes until the next rebuild. */
static void display_image_drop(struct fyai_display_images *images, size_t i)
{
	struct display_image *im = images->im[i];

	fyai_imgconv_cancel(im->job);
	images->bytes -= display_image_bytes(im);
	free(im->target);
	free(im);
	memmove(&images->im[i], &images->im[i + 1],
		(--images->n - i) * sizeof(*images->im));
}

/*
 * Make the builder again with the images that are left, so that the bytes of
 * the dropped ones are free. On a failure the old builder stays.
 */
static void display_images_compact(struct fyai_display_images *images,
				   const char *branch)
{
	struct fy_generic_builder *gb = display_images_builder();
	fy_generic *kept, name, data;
	fy_generic_sized_string raw;
	size_t i;

	kept = calloc(2 * images->n + 1, sizeof(*kept));
	if (!gb || !kept)
		goto err;
	for (i = 0; i < images->n; i++) {
		data = images->im[i]->data;
		raw = fy_castp(&data, fy_szstr_empty);
		kept[2 * i] = fy_value(gb,
				fy_castp(&images->im[i]->digest, ""));
		kept[2 * i + 1] = fy_value(gb, raw);
		if (!fy_is_string(kept[2 * i]) ||
		    !fy_is_string(kept[2 * i + 1]))
			goto err;
	}
	name = fy_value(gb, branch);
	if (!fy_is_string(name))
		goto err;
	for (i = 0; i < images->n; i++) {
		images->im[i]->digest = kept[2 * i];
		images->im[i]->data = kept[2 * i + 1];
	}
	images->branch = name;
	fy_generic_builder_destroy(images->gb);
	images->gb = gb;
	free(kept);
	return;
err:
	free(kept);
	if (gb)
		fy_generic_builder_destroy(gb);
}

/* The images of another branch are not in the transcript of this one. */
static void display_images_follow(struct fyai_display_images *images)
{
	const char *branch = fyai_ctx_branch(display_images_ctx(images));

	if (!branch)
		branch = "";
	if (fy_equal(images->branch, branch))
		return;
	while (images->n)
		display_image_drop(images, images->n - 1);
	display_images_compact(images, branch);
}

/* Drop the images drawn longest ago, never @keep, down to the limit. */
static void display_images_trim(struct fyai_display_images *images,
				const struct display_image *keep)
{
	long long max = display_images_ctx(images)->cfg->media_image_cache_bytes;
	size_t i, old;
	bool dropped = false;

	while (max > 0 && images->bytes > (size_t)max && images->n > 1) {
		old = SIZE_MAX;
		for (i = 0; i < images->n; i++)
			if (images->im[i] != keep &&
			    (old == SIZE_MAX ||
			     images->im[i]->used < images->im[old]->used))
				old = i;
		display_image_drop(images, old);
		dropped = true;
	}
	if (dropped)
		display_images_compact(images,
				       fy_castp(&images->branch, ""));
}

void fyai_display_images_release(struct fyai_ctx *ctx)
{
	struct fyai_display_images *images = ctx->screen->images;

	if (!images)
		return;
	while (images->n)
		display_image_drop(images, images->n - 1);
	fy_generic_builder_destroy(images->gb);
	free(images->im);
	free(images);
	ctx->screen->images = NULL;
}

static struct fyai_display_images *display_images_get(struct fyai_ctx *ctx)
{
	struct fyai_display_images *images = ctx->screen->images;

	if (images)
		return images;
	images = calloc(1, sizeof(*images));
	if (!images)
		return NULL;
	images->ctx = ctx;
	images->gb = display_images_builder();
	if (!images->gb) {
		free(images);
		return NULL;
	}
	images->branch = fy_value(images->gb, "");
	ctx->screen->images = images;
	return images;
}

static struct display_image *
display_image_find(struct fyai_display_images *images, const char *digest)
{
	size_t i;

	for (i = 0; images && i < images->n; i++)
		if (fy_equal(images->im[i]->digest, digest))
			return images->im[i];
	return NULL;
}

int fyai_display_image_keep(struct fyai_ctx *ctx, const char *digest,
			    const char *media_type, long long px_w,
			    long long px_h, fy_generic data, const char *target)
{
	struct fyai_display_images *images;
	struct display_image *im, **grown;
	enum fyai_media_type type;
	fy_generic_sized_string raw;
	size_t cap;

	raw = fy_castp(&data, fy_szstr_empty);
	type = fyai_media_type_parse(media_type);
	if (!digest || !*digest || !raw.size || px_w <= 0 || px_h <= 0 ||
	    px_w > UINT_MAX || px_h > UINT_MAX ||
	    type == FYAI_MEDIA_TYPE_UNKNOWN)
		return -1;
	images = display_images_get(ctx);
	if (!images)
		return -1;
	display_images_follow(images);
	im = display_image_find(images, digest);
	if (im) {
		display_image_name(im, target);
		return 0;
	}
	if (images->n == images->cap) {
		cap = images->cap ? images->cap * 2 : 8;
		grown = realloc(images->im, cap * sizeof(*grown));
		if (!grown)
			return -1;
		images->im = grown;
		images->cap = cap;
	}
	im = calloc(1, sizeof(*im));
	if (!im)
		return -1;
	im->images = images;
	im->digest = fy_value(images->gb, digest);
	im->data = fy_value(images->gb, raw);
	if (!fy_is_string(im->digest) || !fy_is_string(im->data)) {
		free(im);
		return -1;
	}
	display_image_name(im, target);
	im->type = type;
	im->state = type == FYAI_MEDIA_TYPE_PNG ? DISPLAY_IMAGE_PNG :
						  DISPLAY_IMAGE_SOURCE;
	im->width = px_w;
	im->height = px_h;
	im->used = ++images->clock;
	images->im[images->n++] = im;
	images->bytes += raw.size;
	display_images_trim(images, im);
	return 0;
}

/* Send what @im has for @box: the PNG, or a blank that holds the box. */
static int display_box_send(struct fyai_ctx *ctx, struct display_image *im,
			    const struct display_box *box)
{
	struct fyai_buf send = {0};
	fy_generic data = im->data;
	fy_generic_sized_string raw = fy_castp(&data, fy_szstr_empty);
	char *b64 = NULL;
	int h, rc = -1;

	if (im->state == DISPLAY_IMAGE_PNG) {
		b64 = fyai_base64_encode((const unsigned char *)raw.data,
					 raw.size);
		if (!b64 || fyai_gfx_transmit(&send, box->id, b64, strlen(b64),
					      box->cols, box->rows))
			goto out;
	} else {
		/* One pixel for a column: the shape of the box, and small. */
		h = (box->rows * im->blank_h + im->blank_w / 2) / im->blank_w;
		if (fyai_gfx_transmit_blank(&send, box->id,
					    box->cols < 2 ? 2 : box->cols,
					    h < 2 ? 2 : h, box->cols, box->rows,
					    im->state == DISPLAY_IMAGE_FAILED))
			goto out;
	}
	rc = display_gfx_emit(ctx, send.data, send.len);
out:
	free(b64);
	fyai_buf_free(&send);
	return rc;
}

/*
 * A converter ended. The boxes hold a blank: the same id sent again takes its
 * place in every cell, also in the scrollback, with nothing rendered again.
 */
static void display_image_converted(void *userdata, const void *png,
				    size_t len)
{
	struct display_image *im = userdata;
	struct fyai_display_images *images = im->images;
	fy_generic_sized_string raw = { .data = png, .size = len };
	fy_generic data = fy_invalid;
	size_t i;

	im->job = NULL;
	if (png)
		data = fy_value(images->gb, raw);
	if (fy_is_string(data)) {
		images->bytes -= display_image_bytes(im);
		im->data = data;
		images->bytes += len;
		im->state = DISPLAY_IMAGE_PNG;
	} else {
		im->state = DISPLAY_IMAGE_FAILED;
	}
	for (i = 0; i < im->nbox; i++)
		(void)display_box_send(display_images_ctx(images), im,
				       &im->box[i]);
	display_images_trim(images, im);
}

/*
 * Send the box of @cols by @rows cells of @im to the terminal if it has none
 * of it. The box drawn longest ago makes room, and the terminal frees it.
 */
static const struct display_box *
display_image_box(struct fyai_ctx *ctx, struct display_image *im, int cols,
		  int rows)
{
	struct fyai_buf gone = {0};
	struct display_box box = { .cols = cols, .rows = rows }, *slot;
	size_t i, old = 0;

	box.id = fyai_gfx_id(fy_castp(&im->digest, ""), cols, rows);
	if (!box.id)
		return NULL;
	box.used = ++im->images->clock;
	for (i = 0; i < im->nbox; i++) {
		if (im->box[i].id == box.id) {
			im->box[i].used = box.used;
			return &im->box[i];
		}
		if (im->box[i].used < im->box[old].used)
			old = i;
	}
	if (display_box_send(ctx, im, &box))
		return NULL;
	if (im->nbox < DISPLAY_IMAGE_BOXES) {
		slot = &im->box[im->nbox++];
	} else {
		slot = &im->box[old];
		if (!fyai_gfx_delete(&gone, slot->id))
			(void)display_gfx_emit(ctx, gone.data, gone.len);
		fyai_buf_free(&gone);
	}
	*slot = box;
	return slot;
}

/*
 * Draw @im for a card of @width columns: send it for the box of this width if
 * the terminal has not got that box, and write the rows of placeholder cells.
 * An image that needs a converter gets a blank now and its PNG when the
 * program ends.
 */
static const struct display_box *
display_image_prepare(struct fyai_ctx *ctx, struct display_image *im,
		      int max_cols)
{
	struct fyai_display_images *images = im->images;
	fy_generic data = im->data;
	fy_generic_sized_string raw = fy_castp(&data, fy_szstr_empty);
	unsigned int cw, ch;
	int cols, nrows;

	if (!display_gfx(ctx, &cw, &ch))
		return NULL;
	if (im->state == DISPLAY_IMAGE_SOURCE) {
		im->job = fyai_imgconv_start(display_images_ctx(images),
					     fyai_media_type_name(im->type), NULL,
					     raw.data, raw.size,
					     display_image_converted, im);
		im->state = im->job ? DISPLAY_IMAGE_CONVERTING :
				      DISPLAY_IMAGE_FAILED;
	}
	/* With no converter the card keeps its text and no more. */
	if (im->state == DISPLAY_IMAGE_FAILED && !im->nbox)
		return NULL;
	if (max_cols > DISPLAY_IMAGE_MAX_COLS)
		max_cols = DISPLAY_IMAGE_MAX_COLS;
	if (fyai_gfx_box((unsigned int)im->width, (unsigned int)im->height, cw,
			 ch, max_cols, DISPLAY_IMAGE_MAX_ROWS, &cols, &nrows))
		return NULL;
	im->blank_w = cw ? (int)cw : 8;
	im->blank_h = ch ? (int)ch : 16;
	im->used = ++images->clock;
	return display_image_box(ctx, im, cols, nrows);
}

/* Return true if the display cache already holds @digest. */
static bool display_image_has(struct fyai_ctx *ctx, const char *digest)
{
	return display_image_find(ctx->screen->images, digest) != NULL;
}

/* Return the newest cached image matching answer target @target, or NULL. */
static struct display_image *display_image_named(struct fyai_ctx *ctx,
						 const char *target)
{
	struct fyai_display_images *images = ctx->screen->images;
	unsigned int cw, ch;
	size_t i;

	if (!images || !display_gfx(ctx, &cw, &ch))
		return NULL;
	display_images_follow(images);
	for (i = images->n; i-- > 0;)
		if (images->im[i]->target && !strcmp(images->im[i]->target,
						     target))
			return images->im[i];
	return NULL;
}

/*
 * Return the cached image for a standalone Markdown image line (@line, @len),
 * or NULL if the line does not reference a cached answer image.
 */
static struct display_image *display_line_image(struct fyai_ctx *ctx,
						const char *line, size_t len)
{
	struct display_image *im = NULL;
	size_t prefix;
	char *target;

	if (!ctx->screen->images || !fyai_mdimage_line(line, len, &prefix,
						       &target))
		return NULL;
	im = display_image_named(ctx, target);
	free(target);
	return im;
}

/* Return the terminal row height for @im, or 0 if it cannot render. */
static int display_image_rows(struct fyai_ctx *ctx, struct display_image *im)
{
	unsigned int cw, ch;
	int cols, rows, max_cols = fyai_card_width(ctx);

	if (!display_gfx(ctx, &cw, &ch) || im->state == DISPLAY_IMAGE_FAILED)
		return 0;
	if (max_cols > DISPLAY_IMAGE_MAX_COLS)
		max_cols = DISPLAY_IMAGE_MAX_COLS;
	if (fyai_gfx_box((unsigned int)im->width, (unsigned int)im->height, cw,
			 ch, max_cols, DISPLAY_IMAGE_MAX_ROWS, &cols, &rows))
		return 0;
	return rows;
}

/*
 * Emit kitty placeholder rows for @im into the transcript. Return 1 on
 * success, or 0 to leave the Markdown line as text.
 */
static int display_image_draw(struct fyai_ctx *ctx, struct display_image *im)
{
	const struct display_box *box;
	struct fyai_buf out = {0};
	int r, pad, max_cols = fyai_card_width(ctx), rc = 0;

	box = display_image_prepare(ctx, im, max_cols);
	if (!box)
		return 0;
	if (max_cols > DISPLAY_IMAGE_MAX_COLS)
		max_cols = DISPLAY_IMAGE_MAX_COLS;
	pad = fyai_gfx_pad(markdown_image_align(ctx->cfg), max_cols, box->cols);
	for (r = 0; r < box->rows; r++)
		if (fyai_gfx_spaces(&out, pad) ||
		    fyai_gfx_row(&out, box->id, r, box->cols) ||
		    fyai_buf_append(&out, "\x1b[0m\n"))
			goto out;
	(void)fyai_sink_unit(ctx->out->sink, FYAI_SINK_TRANSCRIPT,
			     FYAI_FLOW_PROSE);
	rc = !fyai_sink_write(ctx->out->sink, FYAI_SINK_TRANSCRIPT, out.data,
			      out.len);
out:
	fyai_buf_free(&out);
	return rc;
}

/*
 * Render @md through the transcript sink, replacing each standalone line that
 * references a cached image with its kitty placeholder rows.
 */
static int display_markdown_images(struct fyai_ctx *ctx, const char *md,
				   size_t len)
{
	struct display_image *im;
	const char *line, *next, *bang, *run = md, *end = md + len;
	char *slice;
	int rc;

	for (line = md; line < end; line = next) {
		next = memchr(line, '\n', (size_t)(end - line));
		next = next ? next + 1 : end;
		bang = memchr(line, '!', (size_t)(next - line));
		im = bang && bang + 1 < next && bang[1] == '[' ?
		     display_line_image(ctx, line, (size_t)(next - line)) : NULL;
		if (!im || display_image_rows(ctx, im) <= 0)
			continue;
		slice = strndup(run, (size_t)(line - run));
		fyai_error_check(ctx, slice, out,
				 "could not copy display Markdown");
		rc = *slice ? fyai_sink_markdown(ctx->out->sink,
						 FYAI_SINK_TRANSCRIPT, slice) : 0;
		free(slice);
		if (rc)
			return rc;
		if (display_image_draw(ctx, im))
			run = next;
		else
			run = line;
	}
	if (run >= end)
		return 0;
	slice = strndup(run, (size_t)(end - run));
	fyai_error_check(ctx, slice, out, "could not copy display Markdown");
	rc = fyai_sink_markdown(ctx->out->sink, FYAI_SINK_TRANSCRIPT, slice);
	free(slice);
	return rc;
out:
	return -1;
}

/*
 * Return the extra terminal rows that rendered images in @md add beyond their
 * single-line Markdown source.
 */
static size_t display_images_extra_rows(struct fyai_ctx *ctx, const char *md,
					size_t len)
{
	struct display_image *im;
	const char *line, *next, *end = md + len;
	size_t extra = 0;
	int rows;

	for (line = md; line < end; line = next) {
		next = memchr(line, '\n', (size_t)(end - line));
		next = next ? next + 1 : end;
		im = display_line_image(ctx, line, (size_t)(next - line));
		rows = im ? display_image_rows(ctx, im) : 0;
		if (rows > 1)
			extra += (size_t)rows - 1;
	}
	return extra;
}

/*
 * Give each image that a row `fyai-media:DIGEST` of @line names, and that the
 * display holds, a line of its own after that row. Returns the new text, or
 * NULL when no image is drawn: the card is then rendered as it is.
 */
static char *display_card_mark(struct fyai_ctx *ctx, const char *line,
			       struct card_images *ci)
{
	static const char hook[] = "fyai-media:";
	struct fyai_display_images *images = ctx->screen->images;
	struct fyai_buf out = {0};
	struct display_image *im;
	unsigned int cw, ch;
	const char *p, *e, *eol, *from = line;
	char digest[80], mark[32];
	size_t n;

	ci->n = 0;
	if (!images || !display_gfx(ctx, &cw, &ch))
		return NULL;
	display_images_follow(images);
	for (p = line; ci->n < CARD_IMAGES && (p = strstr(p, hook)); p = eol) {
		p += sizeof(hook) - 1;
		e = strchr(p, ')');
		eol = strchr(p, '\n');
		if (!eol)
			eol = p + strlen(p);
		if (!e || e > eol || (n = (size_t)(e - p)) >= sizeof(digest))
			continue;
		memcpy(digest, p, n);
		digest[n] = '\0';
		im = display_image_find(images, digest);
		if (!im)
			continue;
		snprintf(mark, sizeof(mark), "\n\n" CARD_MARK "%zu", ci->n);
		if (fyai_buf_append_data(&out, from, (size_t)(eol - from)) ||
		    fyai_buf_append(&out, mark))
			goto err;
		from = eol;
		ci->im[ci->n++] = im;
	}
	if (!ci->n)
		return NULL;
	if (fyai_buf_append(&out, from) || fyai_buf_append_data(&out, "", 1))
		goto err;
	return out.data;
err:
	fyai_buf_free(&out);
	ci->n = 0;
	return NULL;
}

/*
 * Replace each line of the rendered card @rb that holds a mark with the rows
 * of its image, each after the start of the line (the rail of the bubble).
 * The end of each row takes the ground of the bubble.
 */
static void display_card_place(struct fyai_ctx *ctx, struct fyai_buf *rb,
			       const struct card_images *ci)
{
	struct fyai_buf out = {0}, rows = {0};
	const struct display_box *box;
	const char *line, *next, *mark, *end = rb->data + rb->len;
	char *q;
	unsigned long idx;
	int r, lead, max_cols, pad;
	enum fymd_image_align align = markdown_image_align(ctx->cfg);

	for (line = rb->data; line < end; line = next) {
		next = memchr(line, '\n', (size_t)(end - line));
		next = next ? next + 1 : end;
		mark = memmem(line, (size_t)(next - line), CARD_MARK,
			      strlen(CARD_MARK));
		idx = mark ? strtoul(mark + strlen(CARD_MARK), &q, 10) : 0;
		if (!mark || idx >= ci->n) {
			if (fyai_buf_append_data(&out, line,
						 (size_t)(next - line)))
				goto err;
			continue;
		}
		lead = fyai_gfx_cols(line, mark);
		max_cols = fyai_card_width(ctx) - lead;
		box = max_cols > 0 ?
		      display_image_prepare(ctx, ci->im[idx], max_cols) : NULL;
		pad = box ? fyai_gfx_pad(align, max_cols, box->cols) : 0;
		/* An image that cannot be placed leaves no row at all. */
		for (r = 0; box && r < box->rows; r++) {
			rows.len = 0;
			if (fyai_buf_append_data(&out, line,
						 (size_t)(mark - line)) ||
			    fyai_gfx_spaces(&out, pad) ||
			    fyai_gfx_row(&out, box->id, r, box->cols) ||
			    fyai_buf_append(&out, "\x1b[K\x1b[0m\n"))
				goto err;
		}
	}
	fyai_buf_free(rb);
	*rb = out;
	fyai_buf_free(&rows);
	return;
err:
	fyai_buf_free(&out);
	fyai_buf_free(&rows);
}

int fyai_render_display_output(struct fyai_ctx *ctx, const char *tag,
			       const char *markdown)
{
	struct fyai_cfg *cfg;
	char *quoted = NULL;
	size_t quotedlen = 0;
	char *styled, *pretty;
	FILE *mf;

	if (!ctx || !tag || !markdown)
		return -1;
	cfg = ctx->cfg;
	if (!strcmp(tag, "user")) {
		if (cfg->markdown && ctx->tty->stdout_tty) {
			fyai_print_user_turn(ctx, markdown, false);
			return 0;
		}
		mf = open_memstream(&quoted, &quotedlen);
		if (!mf)
			return -1;
		/*
		 * Format event payloads as human-readable Markdown cards when
		 * Markdown rendering is enabled.
		 */
		pretty = cfg->markdown ?
			 fyai_event_pretty(markdown, fyai_card_width(ctx)) : NULL;
		fyai_emit_blockquote(mf, pretty ? pretty : markdown);
		fclose(mf);
		/* The unit ends at its last row. The manager adds the separation. */
		while (quotedlen > 1 && quoted[quotedlen - 1] == '\n' &&
		       quoted[quotedlen - 2] == '\n')
			quotedlen--;
		(void)fyai_sink_unit(ctx->out->sink, FYAI_SINK_TRANSCRIPT,
				     FYAI_FLOW_USER_CARD);
		if (pretty)
			(void)fyai_sink_markdown(ctx->out->sink,
						 FYAI_SINK_TRANSCRIPT, quoted);
		else
			(void)fyai_sink_write(ctx->out->sink, FYAI_SINK_TRANSCRIPT,
					      quoted, quotedlen);
		free(pretty);
		fyai_flow_emitted(fyai_sink_flow(ctx->out->sink),
				  FYAI_FLOW_USER_CARD, true);
		free(quoted);
		return 0;
	}
	if (!strcmp(tag, "system")) {
		styled = fy_sprintfa("**System**\n\n*%s*\n\n", markdown);
		if (!styled)
			return -1;
		(void)fyai_sink_unit(ctx->out->sink, FYAI_SINK_TRANSCRIPT,
				     FYAI_FLOW_SYSTEM);
		(void)fyai_sink_markdown(ctx->out->sink, FYAI_SINK_TRANSCRIPT, styled);
		return 0;
	}
	(void)fyai_sink_unit(ctx->out->sink, FYAI_SINK_TRANSCRIPT, FYAI_FLOW_PROSE);
	(void)display_markdown_images(ctx, markdown, strlen(markdown));
	return 0;
}
