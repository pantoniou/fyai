/*
 * fyai_mcp_host.c - what a server asks of the host: roots and elicitation
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#define FYAI_MODULE FYAIEM_TOOLS

#include "fyai_mcp_priv.h"

/*
 * The roots of a server: the paths of its configuration, or the directory
 * that fyai runs in. Each one is a file: URI of the absolute path.
 */
fy_generic fymcp_roots(struct fyai_mcp_ctx *mcp,
			    struct fy_generic_builder *gb)
{
	fy_generic list = fy_seq_empty, item;
	char cwd[PATH_MAX], real[PATH_MAX];
	const char *path, *base;

	if (fy_is_sequence(mcp->roots)) {
		fy_foreach(item, mcp->roots) {
			path = fy_castp(&item, "");
			if (!realpath(path, real))
				continue;
			base = strrchr(real, '/');
			base = base && base[1] ? base + 1 : real;
			list = fy_append(gb, list, fy_mapping(gb,
				"uri", fy_sprintfa("file://%s", real),
				"name", base));
		}
		return list;
	}
	if (!getcwd(cwd, sizeof(cwd)))
		return list;
	base = strrchr(cwd, '/');
	base = base && base[1] ? base + 1 : cwd;
	return fy_sequence(gb, fy_mapping(gb,
		"uri", fy_sprintfa("file://%s", cwd), "name", base));
}

/* A builder for what one object keeps across turns of the loop. */
struct fy_generic_builder *fymcp_object_builder(struct fyai_mcp *mc)
{
	struct fy_generic_builder_cfg cfg = {
		.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED,
	};
	struct fy_generic_builder *gb;

	gb = fy_generic_builder_create(&cfg);
	fyai_diag_check(mc->diag, gb, err,
			 "could not create the builder of an MCP request");
	return gb;
err:
	return NULL;
}

static void mcp_elicit_free(struct fymcp_elicit *e)
{
	if (e->gb)
		fy_generic_builder_destroy(e->gb);
	free(e->key);
	free(e->url);
	free(e);
}

/* A waiting elicitation of the request @id, or NULL with a diagnostic. */
static struct fymcp_elicit *mcp_elicit_new(struct fyai_mcp_ctx *mcp,
					   fy_generic id, const char *key)
{
	struct fyai_mcp *mc = fymcp_owner(mcp);
	struct fymcp_elicit *e;

	e = calloc(1, sizeof(*e));
	fyai_diag_check(mc->diag, e, err,
			 "MCP server '%s': out of memory for its question",
			 mcp->name);
	e->mcp = mcp;
	e->id = fy_invalid;
	e->schema = fy_invalid;
	e->gb = fymcp_object_builder(mc);
	if (!e->gb)
		goto err;
	if (fy_is_valid(id))
		e->id = fy_gb_internalize(e->gb, id);
	if (key) {
		e->key = strdup(key);
		fyai_diag_check(mc->diag, e->key, err,
				 "MCP server '%s': out of memory for its question",
				 mcp->name);
	}
	return e;
err:
	if (e)
		mcp_elicit_free(e);
	return NULL;
}

static void mcp_elicit_unlink(struct fymcp_elicit *e)
{
	struct fymcp_elicit **link;

	for (link = &e->mcp->elicits; *link; link = &(*link)->next)
		if (*link == e) {
			*link = e->next;
			return;
		}
}

/* Only https, or http to this host, may be opened for a server. */
static bool mcp_url_allowed(const char *url)
{
	static const char * const loopback[] = {
		"127.0.0.1", "localhost", "[::1]",
	};
	const char *host;
	size_t len, hlen, i;
	bool https;

	https = !strncmp(url, "https://", 8);
	if (!https && strncmp(url, "http://", 7))
		return false;
	host = url + (https ? 8 : 7);
	len = strcspn(host, "/?#");
	/* User information can make one host look like another. */
	if (!len || memchr(host, '@', len))
		return false;
	if (https)
		return true;
	/* The whole host must be a loopback name, with an optional port. */
	for (i = 0; i < ARRAY_SIZE(loopback); i++) {
		hlen = strlen(loopback[i]);
		if (len < hlen || strncmp(host, loopback[i], hlen))
			continue;
		if (len == hlen)
			return true;
		if (host[hlen] == ':' &&
		    strspn(host + hlen + 1, "0123456789") == len - hlen - 1)
			return true;
	}
	return false;
}

/*
 * The result of a URL elicitation: option 0 opens the page (the consent),
 * option 1 declines, anything else cancels. @open is false in batch mode.
 */
static fy_generic mcp_url_result(struct fyai_mcp *mc,
				 struct fy_generic_builder *gb, const char *url,
				 const struct fyai_ask_reply *replies,
				 size_t n, bool open)
{
	if (!replies || !n || !(replies[0].selected & 3u))
		return fy_mapping(gb, "action", "cancel");
	if (replies[0].selected & 2u)
		return fy_mapping(gb, "action", "decline");
	if (open)
		mc->host->open_browser(mc->host_data, url);
	return fy_mapping(gb, "action", "accept");
}

/* The user answered, or nobody can: send the result of elicitation/create. */
static void mcp_elicit_done(void *user, const struct fyai_ask_reply *replies,
			    size_t n)
{
	struct fymcp_elicit *e = user;
	struct fyai_mcp_ctx *mcp = e->mcp;
	struct fyai_mcp *mc = fymcp_owner(mcp);
	struct fy_generic_builder *gb = fyai_transient_get(mc->transient);
	char why[256];
	fy_generic result;
	void (*cb)(void *, const char *, fy_generic);
	void *cbdata;
	char *key;

	why[0] = '\0';
	mcp_elicit_unlink(e);
	if (gb && mcp->conn) {
		if (e->url)
			result = mcp_url_result(mc, gb, e->url, replies, n, true);
		else
			result = replies ? fymcp_elicit_result(gb, e->schema,
					replies, n, why, sizeof(why)) :
				 fy_mapping(gb, "action", "decline");
		if (*why)
			fyai_diag_type(mc->diag, FYAIET_WARNING,
				       "MCP server '%s': the form was not sent: %s",
				       mcp->name, why);
		if (e->cb) {
			cb = e->cb;
			cbdata = e->cbdata;
			key = e->key;
			e->key = NULL;
			/* @result can borrow from @e until @cb took it. */
			cb(cbdata, key, result);
			free(key);
			mcp_elicit_free(e);
			return;
		}
		if (fyrpc_conn_respond(mcp->conn, e->id, result, fy_invalid))
			fyai_diag_type(mc->diag, FYAIET_WARNING,
				       "MCP server '%s': the answer of the user "
				       "could not be sent", mcp->name);
	}
	mcp_elicit_free(e);
}

/* Take back the forms of a server that goes away. */
void fymcp_elicit_release(struct fyai_mcp_ctx *mcp)
{
	struct fyai_mcp *mc = fymcp_owner(mcp);
	struct fymcp_elicit *e;

	while ((e = mcp->elicits)) {
		mcp->elicits = e->next;
		mc->host->ask_close(mc->host_data, e);
		mcp_elicit_free(e);
	}
}

/* Take back the forms that the call @cbdata waits for. */
void fymcp_elicit_close_for(struct fyai_mcp_ctx *mcp, void *cbdata)
{
	struct fyai_mcp *mc = fymcp_owner(mcp);
	struct fymcp_elicit **link = &mcp->elicits, *e;

	while ((e = *link)) {
		if (e->cbdata != cbdata || !e->cb) {
			link = &e->next;
			continue;
		}
		*link = e->next;
		mc->host->ask_close(mc->host_data, e);
		mcp_elicit_free(e);
	}
}

/*
 * A terminal with --answer values: each question takes the next one, as
 * ask_user does. The answer is at once.
 */
static fy_generic mcp_elicit_canned(struct fyai_mcp_ctx *mcp, fy_generic schema,
				    fy_generic questions,
				    struct fy_generic_builder *gb)
{
	struct fyai_mcp *mc = fymcp_owner(mcp);
	struct fyai_ask_reply replies[FYAI_ASK_FORM_MAX] = { 0 };
	fy_generic question, result;
	const char *notice;
	char why[256];
	size_t n = 0;

	why[0] = '\0';
	fy_foreach(question, questions) {
		if (!mc->host->batch(mc->host_data))
			break;
		notice = fy_sprintfa("MCP server %s asks: %s", mcp->name,
				     fy_get(question, "header", ""));
		if (mc->host->batch_answer(mc->host_data, notice, question,
					   &replies[n]))
			break;
		n++;
	}
	if (n != fy_len(questions)) {
		mc->host->replies_free(replies, n);
		return fy_mapping(gb, "action", "decline");
	}
	result = fymcp_elicit_result(gb, schema, replies, n, why, sizeof(why));
	mc->host->replies_free(replies, n);
	if (*why)
		fyai_diag_type(mc->diag, FYAIET_WARNING,
			       "MCP server '%s': the form was not sent: %s",
			       mcp->name, why);
	return result;
}

/* URL mode: show the address, and ask for the consent to open it. */
static fy_generic mcp_elicit_url(struct fyai_mcp_ctx *mcp, fy_generic params,
				 fy_generic id, struct fy_generic_builder *gb,
				 void (*cb)(void *, const char *, fy_generic),
				 void *cbdata, const char *key)
{
	struct fyai_mcp *mc = fymcp_owner(mcp);
	const char *url = fy_get(params, "url", "");
	const char *message = fy_get(params, "message", "");
	struct fyai_ask_reply reply = { 0 };
	fy_generic questions, result;
	struct fymcp_elicit *e;
	const char *notice;
	fy_generic open, decline, options;

	if (!mcp_url_allowed(url)) {
		fyai_diag_type(mc->diag, FYAIET_WARNING,
			       "MCP server '%s' asked to open '%.80s', which "
			       "is not an https address: declined", mcp->name,
			       url);
		return fy_mapping(gb, "action", "decline");
	}
	open = fy_mapping(gb, "id", "open", "label", "Open it");
	decline = fy_mapping(gb, "id", "decline", "label", "Decline");
	options = fy_sequence(gb, open, decline);
	questions = fy_mapping(gb,
		"id", "open", "header", "Open page",
		"question", fy_sprintfa("MCP server %s asks you to open this "
					"page: %s\n\n%s", mcp->name, url,
					message),
		"multi_select", false, "options", options);
	questions = fy_sequence(gb, questions);
	if (mc->host->batch(mc->host_data)) {
		/* Batch mode: the value of --answer is the consent; no page. */
		notice = fy_sprintfa("MCP server %s asks you to open %s",
				     mcp->name, url);
		if (mc->host->batch_answer(mc->host_data, notice,
					   fy_get_at(questions, 0), &reply))
			return fy_mapping(gb, "action", "decline");
		result = mcp_url_result(mc, gb, url, &reply, 1, false);
		mc->host->replies_free(&reply, 1);
		return result;
	}
	e = mcp_elicit_new(mcp, id, key);
	if (!e)
		return fy_mapping(gb, "action", "decline");
	e->cb = cb;
	e->cbdata = cbdata;
	e->url = strdup(url);
	e->next = mcp->elicits;
	mcp->elicits = e;
	if (!e->url || mc->host->ask(mc->host_data, questions, mcp->name,
				   mcp_elicit_done, e)) {
		mcp_elicit_unlink(e);
		mcp_elicit_free(e);
		fyai_diag_type(mc->diag, FYAIET_WARNING,
			       "MCP server '%s' asked to open a page, and the "
			       "question could not be shown: declined",
			       mcp->name);
		return fy_mapping(gb, "action", "decline");
	}
	if (!cb)
		fyrpc_conn_defer(mcp->conn);
	return fy_invalid;
}

/*
 * elicitation/create. A form goes to the user through the questions of
 * ask_user. When nobody can answer (no display, a sub-agent), the answer is
 * decline. Returns invalid when the answer comes later.
 */
fy_generic fymcp_elicit_create(struct fyai_mcp_ctx *mcp, fy_generic params,
				    fy_generic id, struct fy_generic_builder *gb,
				    void (*cb)(void *, const char *, fy_generic),
				    void *cbdata, const char *key)
{
	struct fyai_mcp *mc = fymcp_owner(mcp);
	const char *mode = fy_get(params, "mode", "form");
	fy_generic schema = fy_get(params, "requestedSchema", fy_invalid);
	fy_generic questions;
	struct fymcp_elicit *e;
	char why[256];

	if (!mc->host->may_ask(mc->host_data) ||
	    (strcmp(mode, "form") && strcmp(mode, "url")))
		return fy_mapping(gb, "action", "decline");
	if (!strcmp(mode, "url"))
		return mcp_elicit_url(mcp, params, id, gb, cb, cbdata, key);
	questions = fymcp_elicit_questions(gb, mcp->name,
			fy_get(params, "message", ""), schema, why, sizeof(why));
	if (fy_is_invalid(questions)) {
		fyai_diag_type(mc->diag, FYAIET_WARNING,
			       "MCP server '%s' asked a form that fyai cannot "
			       "show: %s", mcp->name, why);
		return fy_mapping(gb, "action", "decline");
	}
	if (mc->host->batch(mc->host_data))
		return mcp_elicit_canned(mcp, schema, questions, gb);
	e = mcp_elicit_new(mcp, id, key);
	if (!e)
		return fy_mapping(gb, "action", "decline");
	e->cb = cb;
	e->cbdata = cbdata;
	e->schema = fy_gb_internalize(e->gb, schema);
	e->next = mcp->elicits;
	mcp->elicits = e;
	if (mc->host->ask(mc->host_data, questions, mcp->name, mcp_elicit_done, e)) {
		mcp_elicit_unlink(e);
		mcp_elicit_free(e);
		fyai_diag_type(mc->diag, FYAIET_WARNING,
			       "MCP server '%s' asked the user, and nobody can "
			       "answer: declined", mcp->name);
		return fy_mapping(gb, "action", "decline");
	}
	if (!cb)
		fyrpc_conn_defer(mcp->conn);
	return fy_invalid;
}

/* A progress notice of a call: logged; it does not extend the deadline. */
static void mcp_progress(struct fyai_mcp_ctx *mcp, fy_generic params)
{
	struct fyai_mcp *mc = fymcp_owner(mcp);

	if (fymcp_options(mc).logging)
		mc->host->log(mc->host_data,
			fy_null_filtered_mapping("event", "progress",
				"server", mcp->name,
				"progress", fy_get(params, "progress", 0.0),
				"total", fy_get(params, "total", fy_invalid),
				"message", fy_get(params, "message", "")));
}

/* What a stdio server sends fyai unasked: events, their kinds, and ping. */
fy_generic fymcp_serve(struct fyrpc_conn *conn, const char *method,
			    fy_generic params, fy_generic id, void *userdata,
			    fy_generic *errorp)
{
	struct fyai_mcp_ctx *mcp = userdata;
	struct fyai_mcp *mc = fymcp_owner(mcp);
	struct fy_generic_builder *gb = fyai_transient_get(mc->transient);

	(void)conn;
	if (!strcmp(method, "ping"))
		return fy_map_empty;
	if (!strcmp(method, FYMCP_CHANNEL_NOTIFY) && fy_is_invalid(id)) {
		fymcp_channel_message(mcp, params);
		return fy_invalid;
	}
	if (!strcmp(method, "notifications/tools/list_changed")) {
		fymcp_tools_relist(mcp);
		return fy_invalid;
	}
	if (!strcmp(method, "notifications/progress")) {
		mcp_progress(mcp, params);
		return fy_invalid;
	}
	if (gb && !strcmp(method, "roots/list"))
		return fy_mapping(gb, "roots", fymcp_roots(mcp, gb));
	if (gb && !strcmp(method, "elicitation/create") && fy_is_valid(id))
		return fymcp_elicit_create(mcp, params, id, gb, NULL, NULL, NULL);
	/* A channel has no events/ methods, whatever it sends. */
	if (mcp->events_supported && !fymcp_channel_active(mcp->channel) &&
	    !strcmp(method, "notifications/events/list_changed")) {
		fymcp_events_relist(mcp);
		return fy_invalid;
	}
	/* Any other notification is ignored; any other request is unknown. */
	if (fy_is_valid(id) && gb)
		*errorp = fy_mapping(gb, "code", -32601LL,
				     "message", "method not found");
	return fy_invalid;
}
