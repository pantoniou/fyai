/*
 * fyai_mcp_channel.c - Claude Code channel servers
 *
 * SPDX-License-Identifier: MIT
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "fyai_mcp_channel.h"
#include "utils.h"

struct mcp_channel_msg {
	struct mcp_channel_msg *next;
	char json[];		/* the record */
};

fy_generic mcp_channel_kind(struct fy_generic_builder *gb, fy_generic config,
			    fy_generic policy)
{
	static const char *const keys[] = {
		"principal", "conversation", "actions", "render", "durable",
	};
	fy_generic kind, schema, props, v;
	size_t i;

	props = fy_mapping(gb,
		"content", fy_mapping(gb, "type", "string"),
		"meta", fy_mapping(gb, "type", "object"));
	schema = fy_mapping(gb, "type", "object",
			    "required", fy_sequence(gb, "content"),
			    "properties", props);
	/* Durable: what is lost here cannot be sent again. */
	kind = fy_mapping(gb, "name", MCP_CHANNEL_KIND, "schema", schema,
			  "durable", true,
			  "render", fy_mapping(gb, "text", "content"));
	for (i = 0; i < ARRAY_SIZE(keys); i++) {
		v = fy_get(config, keys[i], fy_invalid);
		if (fy_is_valid(v))
			kind = fy_assoc(gb, kind, keys[i], v);
	}
	v = fy_get(policy, "overflow", fy_invalid);
	if (fy_is_valid(v))
		kind = fy_assoc(gb, kind, "overflow", v);
	v = fy_get(policy, "depth", fy_invalid);
	if (fy_is_valid(v))
		kind = fy_assoc(gb, kind, "depth", v);
	return kind;
}

static bool channel_meta_key(const char *s)
{
	if (!*s)
		return false;
	for (; *s; s++)
		if (!isalnum((unsigned char)*s) && *s != '_')
			return false;
	return true;
}

fy_generic mcp_channel_record(struct mcp_channel *ch,
			      struct fy_generic_builder *gb, fy_generic params,
			      bool *cut)
{
	fy_generic content, meta, kept, key, val, data;
	const char *text;
	size_t len;

	*cut = false;
	content = fy_get(params, "content", fy_invalid);
	if (!fy_is_string(content))
		return fy_invalid;
	text = fy_castp(&content, "");
	len = strlen(text);
	if (len > MCP_CHANNEL_CONTENT_MAX) {
		len = MCP_CHANNEL_CONTENT_MAX;
		/* Not within a UTF-8 sequence. */
		while (len && ((unsigned char)text[len] & 0xc0) == 0x80)
			len--;
		content = fy_stringf(gb, "%.*s", (int)len, text);
		*cut = true;
	}
	kept = fy_map_empty;
	meta = fy_get(params, "meta", fy_invalid);
	if (fy_is_mapping(meta))
		fy_foreach_key_value(key, val, meta)
			if (fy_is_string(val) &&
			    channel_meta_key(fy_castp(&key, "")))
				kept = fy_assoc(gb, kept, key, val);
	data = fy_mapping(gb, "content", content, "meta", kept);
	return fy_mapping(gb,
		"kind", MCP_CHANNEL_KIND,
		"id", fy_stringf(gb, "ch-%lld-%llu", ch->epoch, ++ch->seq),
		"data", data);
}

int mcp_channel_push(struct mcp_channel *ch, struct fy_generic_builder *gb,
		     fy_generic record)
{
	struct mcp_channel_msg *m;
	const char *json;
	size_t len;

	if (ch->queued >= MCP_CHANNEL_BACKLOG_MAX)
		return 1;
	json = emit_json_string(gb, record);
	if (!json)
		return -1;
	len = strlen(json) + 1;
	m = malloc(sizeof(*m) + len);
	if (!m)
		return -1;
	m->next = NULL;
	memcpy(m->json, json, len);
	if (ch->tail)
		ch->tail->next = m;
	else
		ch->head = m;
	ch->tail = m;
	ch->queued++;
	return 0;
}

fy_generic mcp_channel_pop(struct mcp_channel *ch,
			   struct fy_generic_builder *gb)
{
	struct mcp_channel_msg *m = ch->head;
	fy_generic record;

	if (!m)
		return fy_invalid;
	ch->head = m->next;
	if (!ch->head)
		ch->tail = NULL;
	ch->queued--;
	record = parse_json_string(gb, m->json);
	free(m);
	return record;
}

void mcp_channel_release(struct mcp_channel *ch)
{
	struct mcp_channel_msg *m;

	while ((m = ch->head)) {
		ch->head = m->next;
		free(m);
	}
	ch->tail = NULL;
	ch->queued = 0;
}
