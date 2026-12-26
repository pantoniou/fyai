/*
 * fyai_mcp_channel.h - Claude Code channel servers
 *
 * A channel server is a legacy stdio server that declares the experimental
 * capability claude/channel and sends notifications/claude/channel. fyai
 * takes it as an event source with one kind, `channel`. This module makes
 * the kind and the records, and holds the messages that wait for room in the
 * event window: a channel cannot send a message again.
 * doc/mcp-modern-plan.md, section 10.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_MCP_CHANNEL_H
#define FYAI_MCP_CHANNEL_H

#include <stdbool.h>

#include <libfyaml.h>
#include <libfyaml/libfyaml-generic.h>

#define MCP_CHANNEL_KIND	"channel"
/* Most bytes of the content of one message. */
#define MCP_CHANNEL_CONTENT_MAX	(64 * 1024)
/* Most messages that wait for room in the event window. */
#define MCP_CHANNEL_BACKLOG_MAX	256

/*
 *   NONE   -- the server offers one      -->  OFFERED
 *   WANTED -- the server declares it     -->  ACTIVE
 *   ACTIVE -- the connection goes        -->  WANTED
 */
enum mcp_channel_state {
	MCP_CHAN_NONE,		/* no channel: not set and not offered */
	MCP_CHAN_OFFERED,	/* the server has one; the configuration not */
	MCP_CHAN_WANTED,	/* configured; the server has not declared it */
	MCP_CHAN_ACTIVE,	/* its messages are events */
};

struct mcp_channel;

/* A channel in the state MCP_CHAN_NONE, or NULL. */
struct mcp_channel *mcp_channel_create(void);
void mcp_channel_destroy(struct mcp_channel *ch);

/* A NULL channel is in the state MCP_CHAN_NONE. */
enum mcp_channel_state mcp_channel_state_get(const struct mcp_channel *ch);
void mcp_channel_state_set(struct mcp_channel *ch, enum mcp_channel_state state);
/* The epoch of the connection, which the ids of the records carry. */
void mcp_channel_set_epoch(struct mcp_channel *ch, long long epoch);
/* Count one message that was not enabled, not valid, or had no room. */
void mcp_channel_lose(struct mcp_channel *ch);
unsigned long mcp_channel_lost(const struct mcp_channel *ch);
/* The messages that wait. */
unsigned int mcp_channel_queued(const struct mcp_channel *ch);

/* Whether the configuration asks for the channel of this server. */
bool mcp_channel_configured(const struct mcp_channel *ch);
bool mcp_channel_active(const struct mcp_channel *ch);

/*
 * The kind `channel`, built in @gb: @config is the mapping `channel` of the
 * server entry and @policy the member `channel` of its event_policy. Either
 * can be invalid.
 */
fy_generic mcp_channel_kind(struct fy_generic_builder *gb, fy_generic config,
			    fy_generic policy);

/*
 * The record of the message @params, {kind, id, data}, built in @gb. Keys of
 * `meta` that are not identifiers are left out, as Claude Code leaves them
 * out, and the content is cut at MCP_CHANNEL_CONTENT_MAX, which sets @cut.
 * fy_invalid for a message with no text content.
 */
fy_generic mcp_channel_record(struct mcp_channel *ch,
			      struct fy_generic_builder *gb, fy_generic params,
			      bool *cut);

/* Keep @record until there is room. 1 when the backlog is full, -1 on failure. */
int mcp_channel_push(struct mcp_channel *ch, struct fy_generic_builder *gb,
		     fy_generic record);

/* The oldest record that waits, built in @gb, or fy_invalid. */
fy_generic mcp_channel_pop(struct mcp_channel *ch,
			   struct fy_generic_builder *gb);

/* Drop the messages that wait. */
void mcp_channel_release(struct mcp_channel *ch);

#endif
