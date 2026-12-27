/*
 * fyai_mcp_oauth_urls.h - the URLs of OAuth discovery for an MCP server
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis@konsulko.com>
 * SPDX-License-Identifier: MIT
 *
 * Pure functions over strings (doc/mcp-modern-plan.md, section 11.1): the
 * candidates of the protected resource metadata and of the authorization
 * server metadata, in the order that they are tried, and the check that the
 * resource of the metadata is the endpoint of the server.
 */

#ifndef FYAI_MCP_OAUTH_URLS_H
#define FYAI_MCP_OAUTH_URLS_H

#include <stdbool.h>
#include <stddef.h>
#include <libfyaml/libfyaml-util.h>

/* The most candidates of either list. */
#define FYAI_MCP_OAUTH_CANDIDATES_MAX	4

/*
 * The URLs of the protected resource metadata of @endpoint: @challenge (the
 * resource_metadata of a WWW-Authenticate header) alone when it is given,
 * else the well-known URL with the path of the endpoint, then without it.
 * Fills @out with malloc'd strings and returns their number, 0 on failure.
 */
size_t fyai_mcp_oauth_resource_urls(const char *endpoint, const char *challenge,
				    char *out[FYAI_MCP_OAUTH_CANDIDATES_MAX])
	FY_EXPORT;

/*
 * The URLs of the metadata of the authorization server @issuer, in the order
 * of RFC 8414 and OpenID Connect Discovery. Same return as above.
 */
size_t fyai_mcp_oauth_issuer_urls(const char *issuer,
				  char *out[FYAI_MCP_OAUTH_CANDIDATES_MAX])
	FY_EXPORT;

/*
 * Whether @resource (of the metadata) names @endpoint: the same scheme, host
 * and port, and the same path up to a trailing slash. No fragment.
 */
bool fyai_mcp_oauth_same_resource(const char *resource, const char *endpoint)
	FY_EXPORT;

/* The scheme, host and port of @url, allocated, or NULL. */
char *fyai_mcp_oauth_origin(const char *url)
	FY_EXPORT;

/* Free the strings of a list. */
void fyai_mcp_oauth_urls_free(char *out[FYAI_MCP_OAUTH_CANDIDATES_MAX],
			      size_t count)
	FY_EXPORT;

/*
 * Whether @resource is the bare origin of @endpoint and the metadata that
 * names it, at @metadata_url, is the root well-known document of that origin.
 */
bool fyai_mcp_oauth_root_resource(const char *resource, const char *endpoint,
				  const char *metadata_url)
	FY_EXPORT;

#endif
