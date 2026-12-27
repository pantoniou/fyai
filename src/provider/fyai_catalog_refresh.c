/*
 * fyai_catalog_refresh.c - refresh a provider model list from its public API
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 *
 * A provider that declares models_url publishes its model list there, in the
 * format that models_format names (fyai_model_list.h). With models_key the
 * list needs the provider API key, which goes only to a models_url under the
 * provider root; else the request carries no credential. It never carries a
 * conversation identity. A refresh replaces the offerings with the listed
 * chat models and reconciles their canonical ids with the top-level models.
 * A failed fetch or validation leaves the catalogue as it was.
 */

#define FYAI_MODULE FYAIEM_CATALOG

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <curl/curl.h>

#include "fyai.h"
#include "fyai_buf.h"
#include "fyai_catalog.h"
#include "fyai_config.h"
#include "fyai_cred.h"
#include "fyai_curl.h"
#include "fyai_grammar.h"
#include "fyai_model_list.h"
#include "fyai_provider_error.h"
#include "fyai_secret.h"
#include "fyai_transport_boot.h"
#include "fyai_transport_cfg.h"
#include "fyai_transport_client.h"
#include "utils.h"

/* A model list is small; refuse a runaway response. */
#define CATALOG_REFRESH_MAX_BODY	(4 * 1024 * 1024)
#define CATALOG_REFRESH_TIMEOUT_S	60L

struct fyai_catalog_refresh_request {
	struct fyai_ctx *ctx;
	fyai_catalog_refresh_complete_fn complete;
	void *userdata;
	char *provider;
	char *url;
	struct fyai_buf body;
	struct curl_slist *headers;
	CURL *curl;
	struct fyai_curl_transfer *xfer;
	struct fyai_tcall *call;	/* under credential isolation */
	const char *tp_why;		/* the transport failed */
	char tp_message[256];
	long status;
	CURLcode code;
	bool done;
	bool cancelled;
};

static inline struct fyai_ctx *
fyai_catalog_refresh_request_ctx(const struct fyai_catalog_refresh_request *o)
{
	return o->ctx;
}

static void refresh_fail(char *why, size_t size, const char *fmt, ...)
{
	va_list ap;

	if (!why || !size)
		return;
	va_start(ap, fmt);
	vsnprintf(why, size, fmt, ap);
	va_end(ap);
}

static bool refresh_is_date(const char *s)
{
	size_t i;

	if (!s || strlen(s) != 10)
		return false;
	for (i = 0; i < 10; i++) {
		if (i == 4 || i == 7) {
			if (s[i] != '-')
				return false;
		} else if (!isdigit((unsigned char)s[i])) {
			return false;
		}
	}
	return true;
}

/*
 * A comparison key for a model id: lower-case, with '-', '_' and '.'
 * equivalent and repeated separators dropped. A canonical id may carry the
 * vendor prefix; it is removed when @strip_vendor is set.
 */
static char *refresh_key_dup(const char *s, bool strip_vendor)
{
	const char *p;
	char *out, *q;
	unsigned char c;

	if (!s || !*s)
		return NULL;
	if (strip_vendor) {
		p = strchr(s, '/');
		if (p && p[1])
			s = p + 1;
	}
	out = malloc(strlen(s) + 1);
	if (!out)
		return NULL;
	q = out;
	for (; *s; s++) {
		c = (unsigned char)*s;
		if (c == '-' || c == '_')
			c = '.';
		c = (unsigned char)tolower(c);
		if (c == '.' && q > out && q[-1] == '.')
			continue;
		*q++ = (char)c;
	}
	while (q > out && q[-1] == '.')
		q--;
	*q = '\0';
	return out;
}

/*
 * The key without a trailing four-digit date stamp, or NULL. Only used as
 * a final canonical match fallback: an exact id or key match always wins.
 */
static char *refresh_date_key_dup(const char *key)
{
	const char *dot;
	size_t n, i;

	if (!key)
		return NULL;
	dot = strrchr(key, '.');
	if (!dot || dot == key)
		return NULL;
	n = strlen(dot + 1);
	if (n != 4)
		return NULL;
	for (i = 0; i < n; i++)
		if (!isdigit((unsigned char)dot[1 + i]))
			return NULL;
	return strndup(key, (size_t)(dot - key));
}

static char *refresh_lower_dup(const char *s)
{
	char *out;
	size_t i;

	if (!s || !*s)
		return NULL;
	out = strdup(s);
	if (!out)
		return NULL;
	for (i = 0; out[i]; i++)
		out[i] = (char)tolower((unsigned char)out[i]);
	return out;
}

static fy_generic refresh_append_unique(struct fy_generic_builder *gb,
					fy_generic seq, const char *text)
{
	fy_generic item, out;

	if (!text || !*text)
		return seq;
	fy_foreach(item, seq)
		if (fy_equal(item, text))
			return seq;
	out = fy_append(gb, seq, fy_value(gb, (const char *)text));
	return out;
}

static const char *refresh_modality(const char *m)
{
	if (!m)
		return NULL;
	if (!strcasecmp(m, "text"))
		return "text";
	if (!strcasecmp(m, "image"))
		return "image";
	if (!strcasecmp(m, "audio"))
		return "audio";
	if (!strcasecmp(m, "video"))
		return "video";
	if (!strcasecmp(m, "file"))
		return "pdf";
	if (!strncasecmp(m, "image/", 6))
		return "image";
	if (!strncasecmp(m, "audio/", 6))
		return "audio";
	if (!strncasecmp(m, "video/", 6))
		return "video";
	if (!strcasecmp(m, "application/pdf"))
		return "pdf";
	return NULL;
}

static bool refresh_map_modalities(struct fy_generic_builder *gb,
				   fy_generic entry, fy_generic *modalitiesp,
				   fy_generic *reportedp)
{
	fy_generic input, item, mods, reported;
	const char *text, *mapped;

	mods = fy_seq_empty;
	reported = fy_seq_empty;
	*modalitiesp = fy_invalid;
	if (reportedp)
		*reportedp = fy_invalid;
	input = fy_get(fy_get(entry, "modalities", fy_invalid), "input",
		       fy_invalid);
	if (fy_is_sequence(input)) {
		fy_foreach(item, input) {
			if (!fy_is_string(item))
				continue;
			text = fy_castp(&item, "");
			reported = refresh_append_unique(gb, reported, text);
			if (!fy_is_valid(reported))
				return false;
			mapped = refresh_modality(text);
			if (!mapped)
				continue;
			mods = refresh_append_unique(gb, mods, mapped);
			if (!fy_is_valid(mods))
				return false;
		}
	}
	*modalitiesp = mods;
	if (reportedp)
		*reportedp = reported;
	return true;
}

static fy_generic refresh_map_capabilities(struct fy_generic_builder *gb,
					   fy_generic entry)
{
	fy_generic caps, tools, reasoning, effort, seq;
	bool supported;

	seq = fy_seq_empty;
	caps = fy_get(entry, "capabilities", fy_invalid);
	if (!fy_is_mapping(caps))
		return seq;
	tools = fy_get(caps, "tools", fy_invalid);
	supported = fy_get(tools, "supported", false);
	if (supported) {
		seq = refresh_append_unique(gb, seq, "tool_calling");
		if (!fy_is_valid(seq))
			return fy_invalid;
	}
	supported = fy_get(caps, "structured_output", false);
	if (supported) {
		seq = refresh_append_unique(gb, seq, "structured_outputs");
		if (!fy_is_valid(seq))
			return fy_invalid;
	}
	reasoning = fy_get(caps, "reasoning", fy_invalid);
	supported = fy_get(reasoning, "supported", false);
	if (supported) {
		seq = refresh_append_unique(gb, seq, "reasoning");
		if (!fy_is_valid(seq))
			return fy_invalid;
		effort = fy_get(reasoning, "effort", fy_invalid);
		if (fy_is_sequence(effort) && fy_len(effort)) {
			seq = refresh_append_unique(gb, seq, "reasoning_effort");
			if (!fy_is_valid(seq))
				return fy_invalid;
		}
	}
	return seq;
}

static fy_generic refresh_reported_capabilities(struct fy_generic_builder *gb,
						fy_generic entry)
{
	fy_generic caps, tools, reasoning, seq;
	bool supported;

	seq = fy_seq_empty;
	caps = fy_get(entry, "capabilities", fy_invalid);
	if (!fy_is_mapping(caps))
		return seq;
	tools = fy_get(caps, "tools", fy_invalid);
	supported = fy_get(tools, "supported", false);
	if (supported) {
		seq = refresh_append_unique(gb, seq, "tools");
		if (!fy_is_valid(seq))
			return fy_invalid;
	}
	reasoning = fy_get(caps, "reasoning", fy_invalid);
	supported = fy_get(reasoning, "supported", false);
	if (supported) {
		seq = refresh_append_unique(gb, seq, "reasoning");
		if (!fy_is_valid(seq))
			return fy_invalid;
	}
	supported = fy_get(caps, "structured_output", false);
	if (supported) {
		seq = refresh_append_unique(gb, seq, "structured_output");
		if (!fy_is_valid(seq))
			return fy_invalid;
	}
	supported = fy_get(caps, "temperature", false);
	if (supported) {
		seq = refresh_append_unique(gb, seq, "temperature");
		if (!fy_is_valid(seq))
			return fy_invalid;
	}
	supported = fy_get(caps, "top_p", false);
	if (supported) {
		seq = refresh_append_unique(gb, seq, "top_p");
		if (!fy_is_valid(seq))
			return fy_invalid;
	}
	supported = fy_get(caps, "top_k", false);
	if (supported) {
		seq = refresh_append_unique(gb, seq, "top_k");
		if (!fy_is_valid(seq))
			return fy_invalid;
	}
	supported = fy_get(caps, "system_updates", false);
	if (supported) {
		seq = refresh_append_unique(gb, seq, "system_updates");
		if (!fy_is_valid(seq))
			return fy_invalid;
	}
	supported = fy_get(caps, "effort_updates", false);
	if (supported) {
		seq = refresh_append_unique(gb, seq, "effort_updates");
		if (!fy_is_valid(seq))
			return fy_invalid;
	}
	return seq;
}

static bool refresh_number(fy_generic v, double *out)
{
	if (fy_is_int(v)) {
		*out = (double)fy_cast(v, 0LL);
		return true;
	}
	if (fy_is_float(v)) {
		*out = fy_cast(v, 0.0);
		return true;
	}
	return false;
}

/* A sanitized extra pricing key such as cache_write_5m. */
static void refresh_cache_write_key(const char *key, char *out, size_t size)
{
	const char prefix[] = "cache_write_";
	size_t i, j;
	unsigned char c;

	if (!out || !size)
		return;
	j = 0;
	for (i = 0; prefix[i] && j + 1 < size; i++)
		out[j++] = prefix[i];
	for (i = 0; key && key[i] && j + 1 < size; i++) {
		c = (unsigned char)key[i];
		out[j++] = isalnum(c) ? (char)c : '_';
	}
	out[j] = '\0';
}

static bool refresh_map_pricing(struct fy_generic_builder *gb, fy_generic entry,
				fy_generic *pricingp)
{
	fy_generic cost, textcost, inp, outp, cache, read, write;
	fy_generic key, val, extra, pricing;
	const char *k;
	char keybuf[96];
	double in_price, out_price, value, min;
	bool have_in, have_out, have_extra, any_write;

	*pricingp = fy_invalid;
	cost = fy_get(entry, "cost", fy_invalid);
	textcost = fy_get(cost, "text", fy_invalid);
	inp = fy_get(textcost, "input", fy_invalid);
	outp = fy_get(textcost, "output", fy_invalid);
	have_in = refresh_number(fy_get(inp, "price", fy_invalid), &in_price);
	have_out = refresh_number(fy_get(outp, "price", fy_invalid),
				  &out_price);
	extra = fy_map_empty;
	have_extra = false;

	cache = fy_get(inp, "cache", fy_invalid);
	read = fy_get(cache, "read", fy_invalid);
	if (refresh_number(read, &value)) {
		extra = fy_assoc(gb, extra, "cache_read", value);
		if (!fy_is_valid(extra))
			return false;
		have_extra = true;
	}
	write = fy_get(cache, "write", fy_invalid);
	if (refresh_number(write, &value)) {
		extra = fy_assoc(gb, extra, "cache_write", value);
		if (!fy_is_valid(extra))
			return false;
		have_extra = true;
	} else if (fy_is_mapping(write)) {
		min = 0.0;
		any_write = false;
		fy_foreach_key_value(key, val, write) {
			if (!fy_is_string(key) ||
			    !refresh_number(val, &value))
				continue;
			k = fy_castp(&key, "");
			refresh_cache_write_key(k, keybuf, sizeof(keybuf));
			extra = fy_assoc(gb, extra, keybuf, value);
			if (!fy_is_valid(extra))
				return false;
			if (!any_write || value < min)
				min = value;
			any_write = true;
		}
		if (any_write) {
			extra = fy_assoc(gb, extra, "cache_write", min);
			if (!fy_is_valid(extra))
				return false;
			have_extra = true;
		}
	}

	if (!have_in && !have_out && !have_extra)
		return true;
	pricing = fy_mapping(gb, "currency", "USD",
			     "unit", "per_million_tokens");
	if (!fy_is_valid(pricing))
		return false;
	if (have_in) {
		pricing = fy_assoc(gb, pricing, "input", in_price);
		if (!fy_is_valid(pricing))
			return false;
	}
	if (have_out) {
		pricing = fy_assoc(gb, pricing, "output", out_price);
		if (!fy_is_valid(pricing))
			return false;
	}
	if (have_extra) {
		pricing = fy_assoc(gb, pricing, "extra", extra);
		if (!fy_is_valid(pricing))
			return false;
	}
	*pricingp = pricing;
	return true;
}

static fy_generic refresh_new_model(struct fy_generic_builder *gb,
				    fy_generic entry, const char *name)
{
	fy_generic model, limit, v, mods, caps;
	const char *text, *release;
	long long n;

	model = fy_mapping(gb, "name", fy_gb_intern_string(gb, name));
	if (!fy_is_valid(model))
		return fy_invalid;
	text = fy_get(entry, "name", "");
	if (text && *text) {
		model = fy_assoc(gb, model, "display_name",
				 fy_gb_intern_string(gb, text));
		if (!fy_is_valid(model))
			return fy_invalid;
	}
	limit = fy_get(entry, "limit", fy_invalid);
	v = fy_get(limit, "context", fy_invalid);
	if (fy_is_int(v) && (n = fy_cast(v, 0LL)) > 0) {
		model = fy_assoc(gb, model, "context_window", n);
		if (!fy_is_valid(model))
			return fy_invalid;
	}
	v = fy_get(limit, "output", fy_invalid);
	if (fy_is_int(v) && (n = fy_cast(v, 0LL)) > 0) {
		model = fy_assoc(gb, model, "max_output_tokens", n);
		if (!fy_is_valid(model))
			return fy_invalid;
	}
	if (!refresh_map_modalities(gb, entry, &mods, NULL))
		return fy_invalid;
	if (fy_len(mods)) {
		model = fy_assoc(gb, model, "modalities", mods);
		if (!fy_is_valid(model))
			return fy_invalid;
	}
	caps = refresh_map_capabilities(gb, entry);
	if (!fy_is_valid(caps))
		return fy_invalid;
	if (fy_len(caps)) {
		model = fy_assoc(gb, model, "capabilities", caps);
		if (!fy_is_valid(model))
			return fy_invalid;
	}
	v = fy_get(entry, "open_weights", fy_invalid);
	if (fy_is_bool(v)) {
		model = fy_assoc(gb, model, "open_source",
				 fy_cast(v, false));
		if (!fy_is_valid(model))
			return fy_invalid;
	}
	release = fy_get(entry, "release_date", "");
	if (refresh_is_date(release)) {
		model = fy_assoc(gb, model, "introduced",
				 fy_gb_intern_string(gb, release));
		if (!fy_is_valid(model))
			return fy_invalid;
	}
	text = fy_get(entry, "last_updated", "");
	if (refresh_is_date(text) &&
	    (!refresh_is_date(release) || strcmp(text, release))) {
		model = fy_assoc(gb, model, "updated",
				 fy_gb_intern_string(gb, text));
		if (!fy_is_valid(model))
			return fy_invalid;
	}
	return model;
}

static bool refresh_url_under_root(const char *root, const char *url)
{
	size_t n;

	if (!fyai_http_url_safe(root) || !fyai_http_url_safe(url))
		return false;
	n = strlen(root);
	while (n > 0 && root[n - 1] == '/')
		n--;
	if (strncmp(root, url, n))
		return false;
	return url[n] == '\0' || url[n] == '/';
}

static bool refresh_same_origin(const char *root, const char *url)
{
	const char *p;
	size_t n;

	if (!fyai_http_url_safe(url))
		return false;
	p = strstr(root, "://");
	if (!p)
		return false;
	n = (size_t)(p - root) + 3 + strcspn(p + 3, "/?");
	return !strncmp(root, url, n) &&
	       (url[n] == '\0' || url[n] == '/' || url[n] == '?');
}

static const char *refresh_api_suffix(const char *api)
{
	if (!strcmp(api, "chat-completions"))
		return "/chat/completions";
	if (!strcmp(api, "responses"))
		return "/responses";
	if (!strcmp(api, "messages"))
		return "/messages";
	return NULL;
}

static bool refresh_validate_apis(fy_generic prov, fy_generic entry,
				  const char *root, char *why, size_t why_size)
{
	fy_generic api, key, value, base;
	fy_generic ep;
	const struct fyai_grammar *grammar;
	const char *k, *u, *suffix;
	char actual[1024], expected[1024];
	int n;

	api = fy_get(entry, "api", fy_invalid);
	if (fy_is_invalid(api))
		return true;
	if (!fy_is_mapping(api)) {
		refresh_fail(why, why_size, "a model has a non-object api field");
		return false;
	}
	fy_foreach_key_value(key, value, api) {
		if (!fy_is_string(key))
			continue;
		k = fy_castp(&key, "");
		if (!fy_is_mapping(value)) {
			refresh_fail(why, why_size,
				     "api.%s is not an object", k);
			return false;
		}
		base = fy_get(value, "base_url", fy_invalid);
		if (fy_is_invalid(base))
			continue;
		if (!fy_is_string(base)) {
			refresh_fail(why, why_size,
				     "api.%s base_url is not a string", k);
			return false;
		}
		u = fy_castp(&base, "");
		if (!refresh_same_origin(root, u)) {
			refresh_fail(why, why_size,
				     "api.%s base_url is outside the provider root",
				     k);
			return false;
		}
		/* Another API of the same host has its own paths. */
		if (!refresh_url_under_root(root, u))
			continue;
		suffix = refresh_api_suffix(k);
		grammar = suffix ? fyai_grammar_find(k) : NULL;
		if (!suffix || !grammar)
			continue;
		ep = fyai_catalog_endpoint(prov, grammar->mode);
		if (fy_is_invalid(ep))
			continue;
		n = snprintf(actual, sizeof(actual), "%s%s", u, suffix);
		if (n < 0 || (size_t)n >= sizeof(actual)) {
			refresh_fail(why, why_size,
				     "api.%s base_url is too long", k);
			return false;
		}
		n = snprintf(expected, sizeof(expected), "%s%s", root,
			     fy_get(ep, "endpoint", ""));
		if (n < 0 || (size_t)n >= sizeof(expected)) {
			refresh_fail(why, why_size,
				     "the provider endpoint is too long");
			return false;
		}
		if (strcmp(actual, expected)) {
			refresh_fail(why, why_size,
				     "api.%s path does not match the provider endpoint",
				     k);
			return false;
		}
	}
	return true;
}

static fy_generic refresh_find_model_text(fy_generic models, const char *text,
					  bool key)
{
	fy_generic m, name;
	const char *nm;
	char *nk;
	bool match;

	fy_foreach(m, models) {
		name = fy_get(m, "name", fy_invalid);
		if (!fy_is_string(name))
			continue;
		nm = fy_castp(&name, "");
		if (!key) {
			if (!strcasecmp(nm, text))
				return m;
			continue;
		}
		nk = refresh_key_dup(nm, false);
		if (!nk)
			continue;
		match = !strcmp(nk, text);
		free(nk);
		if (match)
			return m;
	}
	return fy_invalid;
}

/*
 * Match in a fixed order: the vendor canonical model first, then the id,
 * then the separator-normalized forms, then the canonical key without a
 * trailing date stamp. The result never depends on the catalogue order.
 */
static fy_generic refresh_find_model(fy_generic models, const char *id,
				     const char *canon_suffix,
				     const char *id_key,
				     const char *canon_key,
				     const char *canon_date_key)
{
	fy_generic found;

	if (canon_suffix) {
		found = refresh_find_model_text(models, canon_suffix, false);
		if (fy_is_valid(found))
			return found;
	}
	found = refresh_find_model_text(models, id, false);
	if (fy_is_valid(found))
		return found;
	if (canon_key) {
		found = refresh_find_model_text(models, canon_key, true);
		if (fy_is_valid(found))
			return found;
	}
	if (id_key) {
		found = refresh_find_model_text(models, id_key, true);
		if (fy_is_valid(found))
			return found;
	}
	if (canon_date_key)
		return refresh_find_model_text(models, canon_date_key, true);
	return fy_invalid;
}

static fy_generic refresh_replace_provider(struct fy_generic_builder *gb,
					   fy_generic providers,
					   const char *name,
					   fy_generic new_provider)
{
	fy_generic out, p, pname;
	bool found;

	if (!fy_is_sequence(providers))
		return fy_invalid;
	out = fy_seq_empty;
	found = false;
	fy_foreach(p, providers) {
		pname = fy_get(p, "name", fy_invalid);
		if (!found && fy_is_string(pname) &&
		    !strcasecmp(fy_castp(&pname, ""), name)) {
			out = fy_append(gb, out, new_provider);
			found = true;
		} else {
			out = fy_append(gb, out, p);
		}
		if (!fy_is_valid(out))
			return fy_invalid;
	}
	return found ? out : fy_invalid;
}

/* The offering of @offerings whose provider_model_id is @pmid. */
static fy_generic refresh_offering_find(fy_generic offerings, const char *pmid)
{
	fy_generic o, v;

	fy_foreach(o, offerings) {
		v = fy_get(o, "provider_model_id", fy_invalid);
		if (fy_is_string(v) &&
		    !strcmp(fy_castp(&v, ""), pmid))
			return o;
	}
	return fy_invalid;
}

/*
 * The length of @id without a trailing snapshot date, -YYYYMMDD or
 * -YYYY-MM-DD, or zero when it has none.
 */
static size_t refresh_undated_len(const char *id)
{
	size_t n = strlen(id), i;

	if (n > 11 && id[n - 11] == '-' && refresh_is_date(id + n - 10))
		return n - 11;
	if (n <= 9 || id[n - 9] != '-')
		return 0;
	for (i = n - 8; i < n; i++)
		if (!isdigit((unsigned char)id[i]))
			return 0;
	return n - 9;
}

/* @old with what @fresh says about the same route. */
static fy_generic refresh_overlay(struct fy_generic_builder *gb,
				  fy_generic old, fy_generic fresh)
{
	fy_generic key, val;

	fy_foreach_key_value(key, val, fresh)
		old = fy_assoc(gb, old, key, val);
	return old;
}

/* The offering of the listed @entry, with @pmid, of the model @name. */
static fy_generic refresh_offering_build(struct fy_generic_builder *gb,
					 fy_generic entry, const char *name,
					 const char *pmid)
{
	fy_generic offering, pricing, mods, reported_mods, reported_caps, v;

	offering = fy_mapping(gb,
		"canonical_id", fy_gb_intern_string(gb, name),
		"provider_model_id", fy_gb_intern_string(gb, pmid));
	if (!refresh_map_pricing(gb, entry, &pricing))
		return fy_invalid;
	if (fy_is_valid(pricing))
		offering = fy_assoc(gb, offering, "pricing", pricing);
	if (!refresh_map_modalities(gb, entry, &mods, &reported_mods))
		return fy_invalid;
	if (fy_len(reported_mods))
		offering = fy_assoc(gb, offering, "reported_modalities",
				    reported_mods);
	/* A list may name its own vocabulary; else derive one. */
	v = fy_get(entry, "reported_capabilities", fy_invalid);
	reported_caps = fy_is_sequence(v) ? v :
			refresh_reported_capabilities(gb, entry);
	if (!fy_is_valid(reported_caps))
		return fy_invalid;
	if (fy_len(reported_caps))
		offering = fy_assoc(gb, offering, "reported_capabilities",
				    reported_caps);
	return offering;
}

/*
 * The canonical name of the listed @id, adding a model to @modelsp when the
 * catalogue has none and the format allows it. NULL with @unknownp set for a
 * model to leave out, or unset for a failure.
 */
static const char *refresh_canonical(struct fy_generic_builder *gb,
				     const struct fyai_model_list *list,
				     fy_generic entry, const char *id,
				     fy_generic *modelsp, bool *addedp,
				     bool *unknownp)
{
	fy_generic canon_val, found, new_model, models;
	const char *canonical, *canon_suffix, *name;
	char *id_key, *canon_key, *canon_date_key, *new_name;
	size_t n;

	*addedp = false;
	*unknownp = false;
	canon_val = fy_get(entry, "canonical_id", fy_invalid);
	if (fy_is_string(canon_val) && !fy_empty(canon_val)) {
		canonical = fy_castp(&canon_val, "");
		canon_suffix = strchr(canonical, '/');
		canon_suffix = canon_suffix && canon_suffix[1] ?
			       canon_suffix + 1 : canonical;
	} else {
		/* A resource path or a vendor prefix is not the model. */
		canon_suffix = strrchr(id, '/');
		canon_suffix = canon_suffix && canon_suffix[1] ?
			       canon_suffix + 1 : id;
	}
	id_key = refresh_key_dup(id, false);
	canon_key = refresh_key_dup(canon_suffix, false);
	canon_date_key = refresh_date_key_dup(canon_key);
	found = fy_invalid;
	if (id_key && canon_key)
		found = refresh_find_model(*modelsp, id, canon_suffix, id_key,
					   canon_key, canon_date_key);
	n = id_key && canon_key ? 1 : 0;
	free(id_key);
	free(canon_key);
	free(canon_date_key);
	if (!n)
		return NULL;
	if (fy_is_valid(found))
		return fy_gb_intern_string(gb, fy_get(found, "name", ""));
	if (!(list->flags & FYAI_ML_ADD_UNKNOWN)) {
		*unknownp = true;
		return NULL;
	}
	n = refresh_undated_len(canon_suffix);
	new_name = refresh_lower_dup(canon_suffix);
	if (!new_name)
		return NULL;
	if (n && !(list->flags & FYAI_ML_DESCRIBED))
		new_name[n] = '\0';
	/* A snapshot and its alias name one model. */
	found = refresh_find_model_text(*modelsp, new_name, false);
	if (fy_is_valid(found)) {
		free(new_name);
		return fy_gb_intern_string(gb, fy_get(found, "name", ""));
	}
	new_model = refresh_new_model(gb, entry, new_name);
	models = fy_append(gb, *modelsp, new_model);
	name = fy_is_valid(new_model) && fy_is_valid(models) ?
	       fy_gb_intern_string(gb, new_name) : NULL;
	free(new_name);
	if (!name)
		return NULL;
	*modelsp = models;
	*addedp = true;
	return name;
}

bool fyai_catalog_refresh_merge(struct fy_generic_builder *gb,
				fy_generic cat, const char *provider,
				fy_generic api_doc, fy_generic *outp,
				fy_generic *reportp,
				char *why, size_t why_size)
{
	fy_generic prov, root_val, data, models, offerings, entry, old_offers;
	fy_generic id_val, type_val, offering, old, o, v;
	fy_generic new_prov, providers, doc, skipped, removed, format;
	const struct fyai_model_list *list;
	const char *root, *id, *pmid, *name, *list_why;
	char *alias;
	size_t added, n;
	bool is_chat, is_new, unknown;

	if (outp)
		*outp = fy_invalid;
	if (reportp)
		*reportp = fy_invalid;
	if (!gb || !fy_is_mapping(cat) || !provider || !*provider) {
		refresh_fail(why, why_size, "no catalogue or provider");
		return false;
	}
	prov = fyai_catalog_provider(cat, provider);
	if (fy_is_invalid(prov)) {
		refresh_fail(why, why_size,
			     "provider '%s' is not in the catalogue", provider);
		return false;
	}
	root_val = fy_get(prov, "root_url", fy_invalid);
	if (!fy_is_string(root_val) || fy_empty(root_val)) {
		refresh_fail(why, why_size,
			     "provider '%s' has no root_url", provider);
		return false;
	}
	root = fy_castp(&root_val, "");
	if (!fyai_http_url_safe(root)) {
		refresh_fail(why, why_size,
			     "provider '%s' has an invalid root_url", provider);
		return false;
	}
	format = fy_get(prov, "models_format", fy_invalid);
	list = fyai_model_list_find(fy_castp(&format, ""));
	if (!list) {
		refresh_fail(why, why_size,
			     "provider '%s' has an unknown models_format",
			     provider);
		return false;
	}
	list_why = "the model list could not be used";
	data = list->entries(gb, api_doc, &list_why);
	if (!fy_is_valid(data)) {
		refresh_fail(why, why_size, "%s", list_why);
		return false;
	}
	models = fy_get(cat, "models", fy_seq_empty);
	if (!fy_is_sequence(models)) {
		refresh_fail(why, why_size,
			     "the catalogue has no models list");
		return false;
	}
	old_offers = fy_get(prov, "models", fy_seq_empty);
	offerings = fy_seq_empty;
	skipped = fy_seq_empty;
	removed = fy_seq_empty;
	added = 0;
	fy_foreach(entry, data) {
		if (!fy_is_mapping(entry)) {
			refresh_fail(why, why_size,
				     "a model entry is not an object");
			return false;
		}
		id_val = fy_get(entry, "id", fy_invalid);
		if (!fy_is_string(id_val) || fy_empty(id_val)) {
			refresh_fail(why, why_size,
				     "a model entry has no id");
			return false;
		}
		id = fy_castp(&id_val, "");
		pmid = id;
		old = refresh_offering_find(old_offers, id);
		alias = NULL;
		/* A dated snapshot stands for the alias that is offered. */
		n = refresh_undated_len(id);
		if (fy_is_invalid(old) && n &&
		    !(list->flags & FYAI_ML_DESCRIBED)) {
			alias = strndup(id, n);
			if (!alias) {
				refresh_fail(why, why_size, "out of memory");
				return false;
			}
			old = refresh_offering_find(old_offers, alias);
			if (fy_is_valid(old))
				pmid = fy_gb_intern_string(gb, alias);
			free(alias);
		}
		type_val = fy_get(entry, "type", fy_invalid);
		is_chat = fy_is_string(type_val) &&
			  !strcmp(fy_castp(&type_val, ""), "chat");
		if (!is_chat && !((list->flags & FYAI_ML_KEEP_OFFERED) &&
				  fy_is_valid(old)))
			continue;
		if (!refresh_validate_apis(prov, entry, root, why, why_size))
			return false;
		if (fy_is_valid(refresh_offering_find(offerings, pmid))) {
			/* The alias and its snapshot are both listed. */
			if (!(list->flags & FYAI_ML_DESCRIBED))
				continue;
			refresh_fail(why, why_size,
				     "the model list repeats id '%s'", id);
			return false;
		}
		/* An offered route keeps the canonical model it has. */
		v = fy_get(old, "canonical_id", fy_invalid);
		if (fy_is_string(v)) {
			name = fy_castp(&v, "");
		} else {
			name = refresh_canonical(gb, list, entry, id, &models,
						 &is_new, &unknown);
			if (!name && unknown) {
				skipped = fy_append(gb, skipped, id_val);
				continue;
			}
			if (!name) {
				refresh_fail(why, why_size,
					     "could not build model '%s'", id);
				return false;
			}
			added += is_new;
		}
		offering = refresh_offering_build(gb, entry, name, pmid);
		if (fy_is_valid(offering) && fy_is_valid(old) &&
		    !(list->flags & FYAI_ML_DESCRIBED))
			offering = refresh_overlay(gb, old, offering);
		offerings = fy_append(gb, offerings, offering);
		if (!fy_is_valid(offering) || !fy_is_valid(offerings)) {
			refresh_fail(why, why_size, "out of memory");
			return false;
		}
	}
	if (!fy_len(offerings)) {
		refresh_fail(why, why_size,
			     "the model list has no supported chat models");
		return false;
	}
	fy_foreach(o, old_offers) {
		v = fy_get(o, "provider_model_id", fy_invalid);
		if (fy_is_invalid(refresh_offering_find(offerings,
							fy_castp(&v, ""))))
			removed = fy_append(gb, removed, v);
	}
	new_prov = fy_assoc(gb, prov, "models", offerings);
	if (!fy_is_valid(new_prov)) {
		refresh_fail(why, why_size, "out of memory");
		return false;
	}
	providers = refresh_replace_provider(gb,
					     fy_get(cat, "providers",
						    fy_seq_empty),
					     fy_get(prov, "name", provider),
					     new_prov);
	if (!fy_is_valid(providers)) {
		refresh_fail(why, why_size,
			     "could not replace provider '%s'", provider);
		return false;
	}
	doc = fy_assoc(gb, cat, "models", models);
	if (fy_is_valid(doc))
		doc = fy_assoc(gb, doc, "providers", providers);
	if (!fy_is_valid(doc)) {
		refresh_fail(why, why_size, "out of memory");
		return false;
	}
	if (outp)
		*outp = doc;
	if (reportp)
		*reportp = fy_mapping(gb,
			"models", (long long)fy_len(offerings),
			"added", (long long)added,
			"removed", (long long)fy_len(removed),
			"skipped", (long long)fy_len(skipped),
			"removed_ids", removed,
			"skipped_ids", skipped);
	return true;
}

static size_t refresh_write(void *ptr, size_t size, size_t nmemb, void *ud)
{
	struct fyai_catalog_refresh_request *request = ud;
	size_t n;

	if (size && nmemb > (CATALOG_REFRESH_MAX_BODY / size))
		return 0;
	n = size * nmemb;
	if (n > CATALOG_REFRESH_MAX_BODY - fyai_buf_pending(&request->body))
		return 0;
	if (fyai_buf_append_data(&request->body, ptr, n))
		return 0;
	return n;
}

static void refresh_complete(struct fyai_catalog_refresh_request *request)
{
	if (request->done)
		return;
	request->done = true;
	if (request->complete)
		request->complete(request, request->userdata);
}

static void refresh_curl_complete(struct fyai_curl_transfer *transfer,
				  void *ud)
{
	struct fyai_catalog_refresh_request *request = ud;

	request->code = fyai_curl_collect(transfer);
	curl_easy_getinfo(request->curl, CURLINFO_RESPONSE_CODE,
			  &request->status);
	fyai_curl_transfer_destroy(transfer);
	request->xfer = NULL;
	refresh_complete(request);
}

static void refresh_tp_start(struct fyai_tcall *call,
			     const struct fyai_tcall_start *start, void *ud)
{
	struct fyai_catalog_refresh_request *request = ud;

	(void)call;
	request->status = start->status;
}

static size_t refresh_tp_body(const void *data, size_t len, void *ud)
{
	struct fyai_catalog_refresh_request *request = ud;

	if (request->cancelled)
		return 0;
	return refresh_write((void *)data, 1, len, request);
}

static void refresh_tp_end(struct fyai_tcall *call,
			   const struct fyai_tcall_result *result, void *ud)
{
	struct fyai_catalog_refresh_request *request = ud;

	(void)call;
	if (result->end != FYAI_TC_OK) {
		request->tp_why = result->end == FYAI_TC_LOST ?
				  "the credential transport is not available" :
				  "the request failed";
		snprintf(request->tp_message, sizeof(request->tp_message),
			 "%s", result->message);
	}
	refresh_complete(request);
}

/*
 * The credential source of @provider: what the configuration names for the
 * active provider, else its environment variable or its secret.
 */
static const char *refresh_credential(struct fyai_ctx *ctx,
				      const char *provider)
{
	const struct fyai_cfg *cfg = ctx->cfg;
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	const char *env;

	if (cfg->provider && !strcmp(cfg->provider, provider) &&
	    cfg->api_key_ref && *cfg->api_key_ref)
		return cfg->api_key_ref;
	env = fyai_config_provider_env_key(gb, provider);
	return fy_gb_intern_string(gb, env ?
		fy_sprintfa("env:%s|secret:api-key/%s", env, provider) :
		fy_sprintfa("secret:api-key/%s", provider));
}

/* Add the key of @provider to @headersp, in the header of @list. */
static int refresh_add_key(struct fyai_ctx *ctx, const char *provider,
			   const struct fyai_model_list *list,
			   struct curl_slist **headersp)
{
	const struct fyai_cfg *cfg = ctx->cfg;
	struct curl_slist *next;
	const char *src, *key;
	char *owned = NULL, *header = NULL;
	size_t size = 0, len;
	int rc = -1;

	src = refresh_credential(ctx, provider);
	if (!strcmp(src, "mem:cli")) {
		key = cfg->api_key;
	} else {
		(void)fyai_cred_get(ctx->cred, src, &owned, NULL);
		key = owned;
	}
	fyai_error_check(ctx, !fy_str_empty(key), out,
			 "refresh: no API key for provider '%s' (set its "
			 "environment variable or its api-key secret)",
			 provider);
	size = strlen(key) + 64;
	header = malloc(size);
	fyai_error_check(ctx, header, out, "refresh: out of memory");
	if (list->key_header)
		snprintf(header, size, "%s: %s", list->key_header, key);
	else
		snprintf(header, size, "Authorization: Bearer %s", key);
	next = curl_slist_append(*headersp, header);
	fyai_secret_clear(header, size);
	fyai_error_check(ctx, next, out, "refresh: out of memory");
	*headersp = next;
	rc = 0;
out:
	free(header);
	if (owned) {
		len = strlen(owned);
		fyai_secret_clear_and_free(&owned, &len);
	}
	return rc;
}

/* Send a keyed request through the transport, which holds the key. */
static int refresh_submit_transport(
		struct fyai_catalog_refresh_request *request,
		const struct fyai_model_list *list)
{
	struct fyai_ctx *ctx = fyai_catalog_refresh_request_ctx(request);
	struct fyai_transport_request rq = {
		.method = "GET",
		.accept = "application/json",
		.timeout_ms = CATALOG_REFRESH_TIMEOUT_S * 1000L,
	};
	struct fyai_tcall_callbacks cb = {
		.start = refresh_tp_start,
		.body = refresh_tp_body,
		.end = refresh_tp_end,
		.userdata = request,
	};
	char profile[FYAI_TPC_NAME_MAX];

	if (fyai_transport_ensure_url(ctx, request->url,
			refresh_credential(ctx, request->provider),
			list->key_header, list->headers, false,
			profile, sizeof(profile)))
		return -1;
	rq.profile = profile;
	request->call = fyai_tclient_submit(ctx->transport->client, &rq, &cb);
	fyai_error_check(ctx, request->call, err, "refresh: cannot submit the "
			 "request to the credential transport");
	return 0;
err:
	return -1;
}

struct fyai_catalog_refresh_request *
fyai_catalog_refresh_submit(struct fyai_ctx *ctx, const char *provider,
			    fyai_catalog_refresh_complete_fn complete,
			    void *userdata)
{
	struct fyai_catalog_refresh_request *request = NULL;
	struct curl_slist *headers = NULL;
	fy_generic cat, prov, url_val, format, root_val;
	const struct fyai_model_list *list;
	struct curl_slist *next;
	const char *pname, *url;
	bool keyed;
	size_t i;
	CURL *curl = NULL;

	if (!ctx || !provider || !*provider) {
		fyai_error(ctx, "refresh: no provider named");
		return NULL;
	}
	fyai_error_check(ctx, ctx->arena && ctx->arena->durable_gb, err,
			 "refresh: no arena; run fyai init");
	request = calloc(1, sizeof(*request));
	fyai_error_check(ctx, request, err, "refresh: out of memory");
	request->ctx = ctx;
	request->complete = complete;
	request->userdata = userdata;

	cat = fyai_catalog_effective(ctx->bstate->catalog, ctx->cfg->gb);
	prov = fyai_catalog_provider(cat, provider);
	if (fy_is_invalid(prov)) {
		fyai_error(ctx, "refresh: provider '%s' is not in the "
			   "catalogue", provider);
		goto err;
	}
	pname = fy_get(prov, "name", "");
	url_val = fy_get(prov, "models_url", fy_invalid);
	if (!fy_is_string(url_val) || fy_empty(url_val)) {
		fyai_error(ctx, "refresh: provider '%s' has no models_url "
			   "in the catalogue", pname && *pname ? pname : provider);
		goto err;
	}
	url = fy_castp(&url_val, "");
	if (!fyai_http_url_safe(url)) {
		fyai_error(ctx, "refresh: provider '%s' has an invalid "
			   "models_url", pname && *pname ? pname : provider);
		goto err;
	}
	format = fy_get(prov, "models_format", fy_invalid);
	list = fyai_model_list_find(fy_castp(&format, ""));
	if (!list) {
		fyai_error(ctx, "refresh: provider '%s' has an unknown "
			   "models_format", pname);
		goto err;
	}
	keyed = fy_get(prov, "models_key", false);
	root_val = fy_get(prov, "root_url", fy_invalid);
	/* The key goes to the provider that it belongs to, and no other. */
	if (keyed && !refresh_url_under_root(fy_castp(&root_val, ""), url)) {
		fyai_error(ctx, "refresh: the models_url of '%s' is outside "
			   "its root_url; the API key is not sent there", pname);
		goto err;
	}
	request->provider = strdup(pname && *pname ? pname : provider);
	request->url = strdup(url);
	if (!request->provider || !request->url) {
		fyai_error(ctx, "refresh: out of memory");
		goto err;
	}
	headers = curl_slist_append(NULL, "Accept: application/json");
	if (!headers) {
		fyai_error(ctx, "refresh: out of memory");
		goto err;
	}
	if (keyed && ctx->transport && ctx->transport->client) {
		if (refresh_submit_transport(request, list))
			goto err;
		curl_slist_free_all(headers);
		return request;
	}
	for (i = 0; list->headers && list->headers[i]; i++) {
		next = curl_slist_append(headers, list->headers[i]);
		if (!next) {
			fyai_error(ctx, "refresh: out of memory");
			goto err;
		}
		headers = next;
	}
	if (keyed && refresh_add_key(ctx, request->provider, list, &headers))
		goto err;
	curl = curl_easy_init();
	if (!curl) {
		fyai_error(ctx, "refresh: could not create a curl handle");
		goto err;
	}
	curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
	curl_easy_setopt(curl, CURLOPT_URL, request->url);
	curl_easy_setopt(curl, CURLOPT_HTTPGET, 1L);
	curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, refresh_write);
	curl_easy_setopt(curl, CURLOPT_WRITEDATA, request);
	curl_easy_setopt(curl, CURLOPT_TIMEOUT, CATALOG_REFRESH_TIMEOUT_S);
	curl_easy_setopt(curl, CURLOPT_USERAGENT, "fyai/" VERSION);
	curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
	curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
	curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR,
			 !strncmp(request->url, "http://", 7) ? "http" :
							      "https");
	curl_easy_setopt(curl, CURLOPT_PROXY, "");
	curl_easy_setopt(curl, CURLOPT_NOPROXY, "*");
	curl_easy_setopt(curl, CURLOPT_NETRC, (long)CURL_NETRC_IGNORED);
	curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
	curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
	request->headers = headers;
	request->curl = curl;
	request->xfer = fyai_curl_submit(ctx->link->pump, curl,
					 refresh_curl_complete, request);
	if (!request->xfer) {
		fyai_error(ctx, "refresh: could not submit the request");
		goto err;
	}
	return request;

err:
	if (curl)
		curl_easy_cleanup(curl);
	curl_slist_free_all(headers);
	if (request) {
		free(request->provider);
		free(request->url);
		free(request);
	}
	return NULL;
}

bool fyai_catalog_refresh_done(
		const struct fyai_catalog_refresh_request *request)
{
	return request && request->done;
}

int fyai_catalog_refresh_collect(struct fyai_catalog_refresh_request *request,
				 struct fy_generic_builder *gb,
				 fy_generic *resultp)
{
	struct fyai_ctx *ctx;
	struct fyai_provider_error perr;
	fy_generic current, doc, result, api_doc, report;
	const char *body;
	char text[512];
	char why[256];
	size_t len;
	long status;

	if (!request || !gb || !resultp)
		return -1;
	*resultp = fy_invalid;
	ctx = fyai_catalog_refresh_request_ctx(request);
	if (!request->done) {
		fyai_error(ctx, "refresh: the request has not finished");
		return -1;
	}
	if (request->cancelled) {
		fyai_error(ctx, "catalog refresh interrupted");
		return -1;
	}
	if (request->tp_why) {
		fyai_error(ctx, "refresh: %s: %s", request->tp_why,
			   request->tp_message);
		return -1;
	}
	if (request->code != CURLE_OK) {
		fyai_error(ctx, "refresh: model list request failed: %s",
			   curl_easy_strerror(request->code));
		return -1;
	}
	status = request->status;
	body = request->body.data ? request->body.data : "";
	len = fyai_buf_pending(&request->body);
	if (status < 200 || status >= 300) {
		(void)fyai_provider_error_parse(gb, status, body, len, &perr);
		fyai_provider_error_describe(&perr, FYAI_ACCESS_STANDARD,
					     text, sizeof(text));
		fyai_error(ctx, "refresh: %s", text);
		return -1;
	}
	api_doc = fyut_parse_json_string_size(ctx->arena->gb, body, len);
	if (!fy_is_valid(api_doc)) {
		parse_diag_report(ctx, api_doc, "not JSON",
				  "refresh: cannot read the model list");
		return -1;
	}
	current = fyai_catalog_effective(ctx->bstate->catalog, ctx->cfg->gb);
	current = fy_gb_internalize(ctx->arena->gb, current);
	if (!fy_is_valid(current)) {
		fyai_error(ctx, "refresh: cannot copy the catalogue");
		return -1;
	}
	why[0] = '\0';
	if (!fyai_catalog_refresh_merge(ctx->arena->gb, current,
					request->provider, api_doc, &doc,
					&report, why, sizeof(why))) {
		fyai_error(ctx, "refresh: %s",
			   why[0] ? why : "the model list could not be used");
		return -1;
	}
	if (fyai_catalog_commit(ctx, doc, request->url, fy_invalid))
		return -1;
	result = fy_assoc(gb, report,
			  "provider",
			  fy_gb_intern_string(gb, request->provider));
	result = fy_assoc(gb, result, "url",
			  fy_gb_intern_string(gb, request->url));
	if (!fy_is_valid(result)) {
		fyai_error(ctx, "refresh: out of memory");
		return -1;
	}
	*resultp = result;
	return 0;
}

void fyai_catalog_refresh_cancel(struct fyai_catalog_refresh_request *request)
{
	if (!request || request->done)
		return;
	request->cancelled = true;
	if (request->xfer)
		fyai_curl_cancel(request->xfer);
	if (request->call)
		fyai_tcall_cancel(request->call);
}

void fyai_catalog_refresh_destroy(struct fyai_catalog_refresh_request *request)
{
	if (!request)
		return;
	if (request->xfer)
		fyai_curl_transfer_destroy(request->xfer);
	if (request->call)
		fyai_tcall_destroy(request->call);
	if (request->curl)
		curl_easy_cleanup(request->curl);
	curl_slist_free_all(request->headers);
	fyai_buf_free(&request->body);
	free(request->provider);
	free(request->url);
	free(request);
}
