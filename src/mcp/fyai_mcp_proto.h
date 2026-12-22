/*
 * fyai_mcp_proto.h - MCP protocol constants
 *
 * The protocol revisions that the client speaks, the reserved _meta keys,
 * and the error codes of the 2026-07-28 revision. doc/mcp-modern-plan.md
 * explains the two eras.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_MCP_PROTO_H
#define FYAI_MCP_PROTO_H

#include <stdbool.h>
#include <string.h>

/* A modern revision has no initialize and no session; see the plan, 4.1. */
#define MCP_VERSION_MODERN	"2026-07-28"
/* The revision that fyai asks for in initialize. */
#define MCP_VERSION_LEGACY	"2025-11-25"

/* Keys that every modern request carries in params._meta. */
#define MCP_META_PREFIX		"io.modelcontextprotocol/"
#define MCP_META_VERSION	MCP_META_PREFIX "protocolVersion"
#define MCP_META_CAPS		MCP_META_PREFIX "clientCapabilities"
#define MCP_META_CLIENT		MCP_META_PREFIX "clientInfo"
#define MCP_META_SERVER		MCP_META_PREFIX "serverInfo"
#define MCP_META_LOG_LEVEL	MCP_META_PREFIX "logLevel"
#define MCP_META_SUBSCRIPTION	MCP_META_PREFIX "subscriptionId"

/* The extension of skills served as resources (SEP-2640). */
#define MCP_SKILLS_EXT		MCP_META_PREFIX "skills"

/* The other extensions that fyai speaks, and what they define. */
#define MCP_EXT_EVENTS		MCP_META_PREFIX "events"
#define MCP_EXT_TASKS		MCP_META_PREFIX "tasks"
#define MCP_EXT_DELIVERY	"io.github.pantoniou.fyai/delivery"
#define MCP_NOTIFY_OUTCOME	"notifications/io.github.pantoniou.fyai/outcome"
#define MCP_META_KIND		"io.github.pantoniou.fyai/kind"
#define MCP_META_DECISION	"io.github.pantoniou.fyai/decision"
/* The experimental capability and notification of a Claude Code channel. */
#define MCP_CHANNEL_CAP		"claude/channel"
#define MCP_CHANNEL_NOTIFY	"notifications/claude/channel"

/* Error codes of the 2026-07-28 revision. */
#define MCP_ERR_HEADER_MISMATCH		(-32020LL)
#define MCP_ERR_MISSING_CAPABILITY	(-32021LL)
#define MCP_ERR_UNSUPPORTED_VERSION	(-32022LL)
/* A legacy server wants URL pages opened before it takes the call. */
#define MCP_ERR_URL_ELICITATION		(-32042LL)

/* How a server entry picks the era: probe, or fix it. */
enum mcp_proto_mode {
	MCP_PROTO_AUTO,
	MCP_PROTO_MODERN,
	MCP_PROTO_LEGACY,
};

/* The era of a connection, once known. */
enum mcp_era {
	MCP_ERA_UNKNOWN,
	MCP_ERA_LEGACY,
	MCP_ERA_MODERN,
};

/* Revisions that fyai accepts in the answer to initialize, newest first. */
static inline bool mcp_legacy_version_supported(const char *version)
{
	static const char *const versions[] = {
		"2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05", NULL
	};
	size_t i;

	for (i = 0; versions[i]; i++)
		if (!strcmp(version, versions[i]))
			return true;
	return false;
}

static inline bool mcp_modern_version_supported(const char *version)
{
	return !strcmp(version, MCP_VERSION_MODERN);
}

/* Parse "auto", "modern" or "legacy"; false when @s is none of them. */
static inline bool mcp_proto_mode_parse(const char *s,
					enum mcp_proto_mode *mode)
{
	if (!strcmp(s, "auto"))
		*mode = MCP_PROTO_AUTO;
	else if (!strcmp(s, "modern"))
		*mode = MCP_PROTO_MODERN;
	else if (!strcmp(s, "legacy"))
		*mode = MCP_PROTO_LEGACY;
	else
		return false;
	return true;
}

#endif
