/*
 * fyai_mcp_oauth_urls_test.c - unit tests for the URLs of OAuth discovery
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#include <string.h>

#include "fyai_mcp_oauth_urls.h"
#include "fyai_test.h"

#include "fyai_test_registry.h"

FYAI_TEST_ENTRY(mcp_oauth_urls, challenge_wins, urls_challenge)
FYAI_TEST_ENTRY(mcp_oauth_urls, resource_well_known_order, urls_resource)
FYAI_TEST_ENTRY(mcp_oauth_urls, issuer_with_path, urls_issuer_path)
FYAI_TEST_ENTRY(mcp_oauth_urls, issuer_without_path, urls_issuer_plain)
FYAI_TEST_ENTRY(mcp_oauth_urls, resource_must_match, urls_same_resource)

int urls_challenge(void)
{
	char *u[FYAI_MCP_OAUTH_CANDIDATES_MAX];
	size_t n = fyai_mcp_oauth_resource_urls("https://h/mcp",
						"https://h/meta", u);

	FYAI_TCHECK(n == 1 && !strcmp(u[0], "https://h/meta"));
	fyai_mcp_oauth_urls_free(u, n);
	return 0;
}

int urls_resource(void)
{
	char *u[FYAI_MCP_OAUTH_CANDIDATES_MAX];
	size_t n = fyai_mcp_oauth_resource_urls("HTTPS://Host:8443/a/b/", NULL, u);

	FYAI_TCHECK(n == 2);
	FYAI_TCHECK(!strcmp(u[0], "https://host:8443/.well-known/"
			    "oauth-protected-resource/a/b"));
	FYAI_TCHECK(!strcmp(u[1], "https://host:8443/.well-known/"
			    "oauth-protected-resource"));
	fyai_mcp_oauth_urls_free(u, n);
	/* A root endpoint has one candidate. */
	n = fyai_mcp_oauth_resource_urls("https://h/", NULL, u);
	FYAI_TCHECK(n == 1 && !strcmp(u[0], "https://h/.well-known/"
				      "oauth-protected-resource"));
	fyai_mcp_oauth_urls_free(u, n);
	FYAI_TCHECK(!fyai_mcp_oauth_resource_urls("ftp://h/x", NULL, u));
	return 0;
}

int urls_issuer_path(void)
{
	char *u[FYAI_MCP_OAUTH_CANDIDATES_MAX];
	size_t n = fyai_mcp_oauth_issuer_urls("https://as.example/tenant1", u);

	FYAI_TCHECK(n == 3);
	FYAI_TCHECK(!strcmp(u[0], "https://as.example/.well-known/"
			    "oauth-authorization-server/tenant1"));
	FYAI_TCHECK(!strcmp(u[1], "https://as.example/.well-known/"
			    "openid-configuration/tenant1"));
	FYAI_TCHECK(!strcmp(u[2], "https://as.example/tenant1/.well-known/"
			    "openid-configuration"));
	fyai_mcp_oauth_urls_free(u, n);
	return 0;
}

int urls_issuer_plain(void)
{
	char *u[FYAI_MCP_OAUTH_CANDIDATES_MAX];
	size_t n = fyai_mcp_oauth_issuer_urls("https://as.example", u);

	FYAI_TCHECK(n == 2);
	FYAI_TCHECK(!strcmp(u[0], "https://as.example/.well-known/"
			    "oauth-authorization-server"));
	FYAI_TCHECK(!strcmp(u[1], "https://as.example/.well-known/"
			    "openid-configuration"));
	fyai_mcp_oauth_urls_free(u, n);
	return 0;
}

int urls_same_resource(void)
{
	FYAI_TCHECK(fyai_mcp_oauth_same_resource("https://h/mcp",
						 "https://H:443/mcp/"));
	FYAI_TCHECK(!fyai_mcp_oauth_same_resource("https://h/other",
						  "https://h/mcp"));
	FYAI_TCHECK(!fyai_mcp_oauth_same_resource("http://h/mcp",
						  "https://h/mcp"));
	FYAI_TCHECK(!fyai_mcp_oauth_same_resource("https://h:8443/mcp",
						  "https://h/mcp"));
	FYAI_TCHECK(!fyai_mcp_oauth_same_resource("https://h/mcp#x",
						  "https://h/mcp"));
	return 0;
}
