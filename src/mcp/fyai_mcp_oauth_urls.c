/*
 * fyai_mcp_oauth_urls.c - the URLs of OAuth discovery for an MCP server
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis@konsulko.com>
 * SPDX-License-Identifier: MIT
 */
#define FYAI_MODULE FYAIEM_UNKNOWN
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <curl/curl.h>
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#include <string.h>

#include "fyai_mcp_oauth_urls.h"

/* The parts of a URL; @path has no trailing slash, "" for the root. */
struct oauth_url {
	char *scheme, *host, *port, *path, *query;
};

static void oauth_url_free(struct oauth_url *u)
{
	curl_free(u->scheme);
	curl_free(u->host);
	curl_free(u->port);
	curl_free(u->path);
	curl_free(u->query);
	memset(u, 0, sizeof(*u));
}

/* Split @text; false when it is not an absolute http(s) URL or has a fragment. */
static bool oauth_url_split(const char *text, struct oauth_url *u)
{
	CURLU *url = curl_url();
	char *fragment = NULL;
	size_t len;
	bool ok = false;
	char *c;

	memset(u, 0, sizeof(*u));
	if (!url || !text || curl_url_set(url, CURLUPART_URL, text, 0))
		goto out;
	if (!curl_url_get(url, CURLUPART_FRAGMENT, &fragment, 0))
		goto out;
	if (curl_url_get(url, CURLUPART_SCHEME, &u->scheme, 0) ||
	    curl_url_get(url, CURLUPART_HOST, &u->host, 0))
		goto out;
	for (c = u->scheme; *c; c++)
		*c = (char)tolower((unsigned char)*c);
	for (c = u->host; *c; c++)
		*c = (char)tolower((unsigned char)*c);
	if (strcmp(u->scheme, "https") && strcmp(u->scheme, "http"))
		goto out;
	/* The default port of the scheme is given, so 443 equals none. */
	if (curl_url_get(url, CURLUPART_PORT, &u->port, CURLU_DEFAULT_PORT))
		goto out;
	if (curl_url_get(url, CURLUPART_PATH, &u->path, 0))
		goto out;
	/* No query is NULL, and that is no error. */
	(void)curl_url_get(url, CURLUPART_QUERY, &u->query, 0);
	len = strlen(u->path);
	while (len > 0 && u->path[len - 1] == '/')
		u->path[--len] = '\0';
	ok = true;
out:
	curl_free(fragment);
	if (!ok)
		oauth_url_free(u);
	curl_url_cleanup(url);
	return ok;
}

static bool oauth_same_query(const struct oauth_url *a, const struct oauth_url *b)
{
	return !strcmp(a->query ? a->query : "", b->query ? b->query : "");
}

/* "scheme://host[:port]" without the default port of the scheme. */
static char *oauth_origin(const struct oauth_url *u)
{
	bool dflt = (!strcmp(u->scheme, "https") && !strcmp(u->port, "443")) ||
		    (!strcmp(u->scheme, "http") && !strcmp(u->port, "80"));
	char *out = NULL;

	if (asprintf(&out, "%s://%s%s%s", u->scheme, u->host, dflt ? "" : ":",
		     dflt ? "" : u->port) < 0)
		return NULL;
	return out;
}

/* ORIGIN + "/.well-known/" + @what + @path, or NULL. */
static char *oauth_wellknown(const struct oauth_url *u, const char *what,
			     bool with_path)
{
	char *origin = oauth_origin(u), *out = NULL;

	if (origin && asprintf(&out, "%s/.well-known/%s%s", origin, what,
			       with_path ? u->path : "") < 0)
		out = NULL;
	free(origin);
	return out;
}

static size_t oauth_push(char *out[FYAI_MCP_OAUTH_CANDIDATES_MAX], size_t n,
			 char *url)
{
	size_t i;

	if (!url)
		return n;
	for (i = 0; i < n; i++)
		if (!strcmp(out[i], url)) {
			free(url);
			return n;
		}
	out[n] = url;
	return n + 1;
}

size_t fyai_mcp_oauth_resource_urls(const char *endpoint, const char *challenge,
				    char *out[FYAI_MCP_OAUTH_CANDIDATES_MAX])
{
	struct oauth_url u;
	const char *what = "oauth-protected-resource";
	size_t n = 0;

	if (challenge && *challenge) {
		out[0] = strdup(challenge);
		return out[0] ? 1 : 0;
	}
	if (!oauth_url_split(endpoint, &u))
		return 0;
	n = oauth_push(out, n, oauth_wellknown(&u, what, true));
	n = oauth_push(out, n, oauth_wellknown(&u, what, false));
	oauth_url_free(&u);
	return n;
}

size_t fyai_mcp_oauth_issuer_urls(const char *issuer,
				  char *out[FYAI_MCP_OAUTH_CANDIDATES_MAX])
{
	struct oauth_url u;
	char *origin, *url = NULL;
	size_t n = 0;

	if (!oauth_url_split(issuer, &u))
		return 0;
	if (*u.path) {
		n = oauth_push(out, n, oauth_wellknown(&u,
				"oauth-authorization-server", true));
		n = oauth_push(out, n, oauth_wellknown(&u,
				"openid-configuration", true));
		origin = oauth_origin(&u);
		if (origin && asprintf(&url, "%s%s/.well-known/"
				       "openid-configuration", origin,
				       u.path) < 0)
			url = NULL;
		free(origin);
		n = oauth_push(out, n, url);
	} else {
		n = oauth_push(out, n, oauth_wellknown(&u,
				"oauth-authorization-server", false));
		n = oauth_push(out, n, oauth_wellknown(&u,
				"openid-configuration", false));
	}
	oauth_url_free(&u);
	return n;
}

bool fyai_mcp_oauth_same_resource(const char *resource, const char *endpoint)
{
	struct oauth_url a, b;
	bool same = false;

	if (!oauth_url_split(resource, &a))
		return false;
	if (oauth_url_split(endpoint, &b)) {
		same = !strcmp(a.scheme, b.scheme) && !strcmp(a.host, b.host) &&
		       !strcmp(a.port, b.port) && !strcmp(a.path, b.path) &&
		       oauth_same_query(&a, &b);
		oauth_url_free(&b);
	}
	oauth_url_free(&a);
	return same;
}

bool fyai_mcp_oauth_root_resource(const char *resource, const char *endpoint,
				  const char *metadata_url)
{
	struct oauth_url r, e, m;
	bool root = false;

	if (!oauth_url_split(resource, &r))
		return false;
	if (!oauth_url_split(endpoint, &e))
		goto out_r;
	if (!oauth_url_split(metadata_url, &m))
		goto out_e;
	root = (!*r.path || !strcmp(r.path, "/")) &&
	       (!r.query || oauth_same_query(&r, &e)) &&
	       !strcmp(r.scheme, e.scheme) && !strcmp(r.host, e.host) &&
	       !strcmp(r.port, e.port) && !strcmp(r.scheme, m.scheme) &&
	       !strcmp(r.host, m.host) && !strcmp(r.port, m.port) &&
	       !strcmp(m.path, "/.well-known/oauth-protected-resource");
	oauth_url_free(&m);
out_e:
	oauth_url_free(&e);
out_r:
	oauth_url_free(&r);
	return root;
}

char *fyai_mcp_oauth_origin(const char *url)
{
	struct oauth_url u;
	char *origin;

	if (!oauth_url_split(url, &u))
		return NULL;
	origin = oauth_origin(&u);
	oauth_url_free(&u);
	return origin;
}

void fyai_mcp_oauth_urls_free(char *out[FYAI_MCP_OAUTH_CANDIDATES_MAX],
			      size_t count)
{
	while (count--)
		free(out[count]);
}
