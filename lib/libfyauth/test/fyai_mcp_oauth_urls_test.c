/*
 * fyai_mcp_oauth_urls_test.c - unit tests for the URLs of OAuth discovery
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#include <stdlib.h>
#include <string.h>

#include "fyai_mcp_oauth_urls.h"
#include "fyai_test.h"

#include "fyai_test_registry.h"

FYAI_TEST_ENTRY(mcp_oauth_urls, challenge_wins, urls_challenge)
FYAI_TEST_ENTRY(mcp_oauth_urls, resource_well_known_order, urls_resource)
FYAI_TEST_ENTRY(mcp_oauth_urls, issuer_with_path, urls_issuer_path)
FYAI_TEST_ENTRY(mcp_oauth_urls, issuer_without_path, urls_issuer_plain)
FYAI_TEST_ENTRY(mcp_oauth_urls, resource_must_match, urls_same_resource)
FYAI_TEST_ENTRY(mcp_oauth_urls, resource_of_the_origin, urls_root_resource)
FYAI_TEST_ENTRY(mcp_oauth_urls, origin_of_a_url, urls_origin)
FYAI_TEST_ENTRY(mcp_oauth_urls, unusable_urls, urls_unusable)

static void check_origin(const char *url, const char *want)
{
	char *origin = fyai_mcp_oauth_origin(url);

	if (!want)
		FYAI_TCHECK(!origin);
	else
		FYAI_TCHECK(origin && !strcmp(origin, want));
	free(origin);
}

int urls_origin(void)
{
	check_origin("HTTPS://Host.Example:443/a?q=1", "https://host.example");
	check_origin("http://h:80/", "http://h");
	check_origin("http://h:443/", "http://h:443");
	check_origin("https://h:80/", "https://h:80");
	check_origin("https://user:pw@h:8443/x", "https://h:8443");
	check_origin("https://[::1]:9/x", "https://[::1]:9");
	return 0;
}

int urls_unusable(void)
{
	const char *const bad[] = {
		"", "not a url", "/relative", "ftp://h/x", "file:///etc/passwd",
		"https://h/x#frag", NULL,
	};
	char *u[FYAI_MCP_OAUTH_CANDIDATES_MAX];
	const char *root = "https://h/.well-known/oauth-protected-resource";
	size_t i;

	for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
		check_origin(bad[i], NULL);
		FYAI_TCHECK(!fyai_mcp_oauth_issuer_urls(bad[i], u));
		FYAI_TCHECK(!fyai_mcp_oauth_resource_urls(bad[i], "", u));
		FYAI_TCHECK(!fyai_mcp_oauth_same_resource(bad[i], "https://h"));
		FYAI_TCHECK(!fyai_mcp_oauth_same_resource("https://h", bad[i]));
		FYAI_TCHECK(!fyai_mcp_oauth_root_resource(bad[i], "https://h",
							  root));
		FYAI_TCHECK(!fyai_mcp_oauth_root_resource("https://h", bad[i],
							  root));
		FYAI_TCHECK(!fyai_mcp_oauth_root_resource("https://h",
							  "https://h", bad[i]));
	}
	fyai_mcp_oauth_urls_free(u, 0);
	return 0;
}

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
	/* The query names the resource too. */
	FYAI_TCHECK(fyai_mcp_oauth_same_resource("https://h/mcp?tenant=A",
						 "https://h/mcp/?tenant=A"));
	FYAI_TCHECK(!fyai_mcp_oauth_same_resource("https://h/mcp?tenant=A",
						  "https://h/mcp?tenant=B"));
	FYAI_TCHECK(!fyai_mcp_oauth_same_resource("https://h/mcp?tenant=A",
						  "https://h/mcp"));
	FYAI_TCHECK(!fyai_mcp_oauth_same_resource("https://h/mcp",
						  "https://h/mcp?tenant=A"));
	FYAI_TCHECK(!fyai_mcp_oauth_root_resource("https://h?tenant=A",
		"https://h/mcp?tenant=B",
		"https://h/.well-known/oauth-protected-resource"));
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

int urls_root_resource(void)
{
	const char *root = "https://h/.well-known/oauth-protected-resource";

	/* The root document can name the origin. */
	FYAI_TCHECK(fyai_mcp_oauth_root_resource("https://h", "https://h/mcp",
						 root));
	FYAI_TCHECK(fyai_mcp_oauth_root_resource("https://h/", "https://h/mcp",
						 root));
	/* No other document, origin or path can. */
	FYAI_TCHECK(!fyai_mcp_oauth_root_resource("https://h", "https://h/mcp",
			"https://h/.well-known/oauth-protected-resource/mcp"));
	FYAI_TCHECK(!fyai_mcp_oauth_root_resource("https://h", "https://h/mcp",
			"https://other/.well-known/oauth-protected-resource"));
	FYAI_TCHECK(!fyai_mcp_oauth_root_resource("https://other",
						  "https://h/mcp", root));
	FYAI_TCHECK(!fyai_mcp_oauth_root_resource("https://h/x",
						  "https://h/mcp", root));
	return 0;
}
