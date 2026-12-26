/*
 * fyai_mcp_oauth_spec.c - the names of the ways a client proves itself
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stddef.h>

#include "fyai_mcp_oauth_spec.h"

const char *fyai_mcp_oauth_client_auth_name(enum fyai_mcp_oauth_client_auth auth)
{
	switch (auth) {
	case FYAI_MCP_CLIENT_POST:
		return "client_secret_post";
	case FYAI_MCP_CLIENT_BASIC:
		return "client_secret_basic";
	case FYAI_MCP_CLIENT_KEY:
		return "private_key_jwt";
	case FYAI_MCP_CLIENT_NONE:
		break;
	}
	return "none";
}
