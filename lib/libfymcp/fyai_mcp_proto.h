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
#define FYMCP_VERSION_MODERN	"2026-07-28"
/* The revision that fyai asks for in initialize. */
#define FYMCP_VERSION_LEGACY	"2025-11-25"

/* Keys that every modern request carries in params._meta. */
#define FYMCP_META_PREFIX		"io.modelcontextprotocol/"
#define FYMCP_META_VERSION	FYMCP_META_PREFIX "protocolVersion"
#define FYMCP_META_CAPS		FYMCP_META_PREFIX "clientCapabilities"
#define FYMCP_META_CLIENT		FYMCP_META_PREFIX "clientInfo"
#define FYMCP_META_SERVER		FYMCP_META_PREFIX "serverInfo"
#define FYMCP_META_LOG_LEVEL	FYMCP_META_PREFIX "logLevel"
#define FYMCP_META_SUBSCRIPTION	FYMCP_META_PREFIX "subscriptionId"

/* The extension of skills served as resources (SEP-2640). */
#define FYMCP_SKILLS_EXT		FYMCP_META_PREFIX "skills"

/* The other extensions that fyai speaks, and what they define. */
#define FYMCP_EXT_EVENTS		FYMCP_META_PREFIX "events"
#define FYMCP_EXT_TASKS		FYMCP_META_PREFIX "tasks"
#define FYMCP_EXT_DELIVERY	"io.github.pantoniou.fyai/delivery"
#define FYMCP_NOTIFY_OUTCOME	"notifications/io.github.pantoniou.fyai/outcome"
#define FYMCP_META_KIND		"io.github.pantoniou.fyai/kind"
#define FYMCP_META_DECISION	"io.github.pantoniou.fyai/decision"
/* The experimental capability and notification of a Claude Code channel. */
#define FYMCP_CHANNEL_CAP		"claude/channel"
#define FYMCP_CHANNEL_NOTIFY	"notifications/claude/channel"

/* Error codes of the 2026-07-28 revision. */
#define FYMCP_ERR_HEADER_MISMATCH		(-32020LL)
#define FYMCP_ERR_MISSING_CAPABILITY	(-32021LL)
#define FYMCP_ERR_UNSUPPORTED_VERSION	(-32022LL)
/* A legacy server wants URL pages opened before it takes the call. */
#define FYMCP_ERR_URL_ELICITATION		(-32042LL)

/* How a server entry picks the era: probe, or fix it. */
enum fymcp_proto_mode {
	FYMCP_PROTO_AUTO,
	FYMCP_PROTO_MODERN,
	FYMCP_PROTO_LEGACY,
};

/* The era of a connection, once known. */
enum fymcp_era {
	FYMCP_ERA_UNKNOWN,
	FYMCP_ERA_LEGACY,
	FYMCP_ERA_MODERN,
};

/* Revisions that fyai accepts in the answer to initialize, newest first. */
static inline bool fymcp_legacy_version_supported(const char *version)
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

static inline bool fymcp_modern_version_supported(const char *version)
{
	return !strcmp(version, FYMCP_VERSION_MODERN);
}

/* Parse "auto", "modern" or "legacy"; false when @s is none of them. */
static inline bool fymcp_proto_mode_parse(const char *s,
					  enum fymcp_proto_mode *mode)
{
	if (!strcmp(s, "auto"))
		*mode = FYMCP_PROTO_AUTO;
	else if (!strcmp(s, "modern"))
		*mode = FYMCP_PROTO_MODERN;
	else if (!strcmp(s, "legacy"))
		*mode = FYMCP_PROTO_LEGACY;
	else
		return false;
	return true;
}

#endif
