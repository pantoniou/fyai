/*
 * fyai_mcp_harness.c - a scripted host and MCP server for the client tests
 *
 * Copyright (c) 2026 Pantelis Antoniou
 * SPDX-License-Identifier: MIT
 */

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "fyai_jose.h"
#include "fyai_json.h"
#include "fyai_mcp_harness.h"

/* ---- the host -------------------------------------------------------------- */

struct fyai_mcp_feed {
	int unused;
};

static struct fyai_mcp_feed *feed_create(void *data, struct fyai_mcp *mc,
					 struct fyai_mcp_ctx *server)
{
	(void)data; (void)mc; (void)server;
	return calloc(1, sizeof(struct fyai_mcp_feed));
}

static void feed_destroy(struct fyai_mcp_feed *feed)
{
	free(feed);
}

static void feed_nothing(struct fyai_mcp_feed *feed)
{
	(void)feed;
}

static int feed_policy(struct fyai_mcp_feed *feed, fy_generic config)
{
	(void)feed; (void)config;
	return 0;
}

static void feed_set_window(struct fyai_mcp_feed *feed, long long window)
{
	(void)feed; (void)window;
}

static unsigned int feed_count(struct fyai_mcp_feed *feed)
{
	(void)feed;
	return 0;
}

static void feed_set_per_kind(struct fyai_mcp_feed *feed, bool per_kind)
{
	(void)feed; (void)per_kind;
}

static const char *feed_cursor(struct fyai_mcp_feed *feed)
{
	(void)feed;
	return NULL;
}

static void feed_stats(struct fyai_mcp_feed *feed,
		       struct fyai_mcp_feed_stats *stats)
{
	(void)feed;
	memset(stats, 0, sizeof(*stats));
}

static void feed_load_cursor(struct fyai_mcp_feed *feed, const char *name)
{
	(void)feed; (void)name;
}

static void feed_set_kinds(struct fyai_mcp_feed *feed, fy_generic kinds,
			   bool listed)
{
	(void)feed; (void)kinds; (void)listed;
}

static fy_generic feed_kinds(struct fyai_mcp_feed *feed)
{
	(void)feed;
	return fy_invalid;
}

static bool feed_listed(struct fyai_mcp_feed *feed)
{
	(void)feed;
	return false;
}

static bool feed_record(struct fyai_mcp_feed *feed, unsigned int i,
			struct fyai_mcp_record *record)
{
	(void)feed; (void)i; (void)record;
	return false;
}

static void host_options(void *data, struct fyai_mcp_options *options)
{
	struct mt *t = data;

	options->gb = t->gb;
	options->arena = t->gb;
	options->pump = t->pump;
	options->user_agent = "mt-agent";
	options->servers = t->servers;
	options->controller = t->controller;
	options->endpoint = t->endpoint;
	options->auth_token = t->auth_token;
	options->protocol = t->protocol;
	options->protocol_version = t->protocol_version;
	options->timeout = t->timeout;
	options->probe_timeout = t->probe_timeout;
	options->mrtr_rounds = t->mrtr_rounds;
	options->enabled = true;
	options->logging = t->logging;
}

static struct fyrpc_cfg host_rpc_cfg(void *data)
{
	struct mt *t = data;
	struct fyrpc_cfg cfg = {
		.diag = t->diag,
		.loop = t->loop,
		.transient = &t->transient,
	};

	return cfg;
}

static void host_log(void *data, fy_generic record)
{
	struct mt *t = data;
	const char *json = fyut_emit_json_string(t->gb, record);
	size_t len = strlen(t->logged);

	if (json && len + strlen(json) + 2 < sizeof(t->logged))
		snprintf(t->logged + len, sizeof(t->logged) - len, "%s\n", json);
}

static void host_published(void *data)
{
	struct mt *t = data;

	t->published++;
}

static int host_apply(void *data)
{
	struct mt *t = data;

	t->applies++;
	return 0;
}

static bool host_can_elicit(void *data)
{
	return ((struct mt *)data)->can_elicit;
}

static bool host_may_ask(void *data)
{
	return ((struct mt *)data)->may_ask;
}

static bool host_batch(void *data)
{
	struct mt *t = data;

	return t->batch && (t->batch_next < t->nbatch || t->batch_fail);
}

static int host_batch_answer(void *data, const char *notice,
			     fy_generic question, struct fyai_ask_reply *reply)
{
	struct mt *t = data;
	const char *text;

	(void)question;
	snprintf(t->notice, sizeof(t->notice), "%s", notice);
	if (t->batch_fail)
		return -1;
	FYAI_TCHECK(t->batch_next < t->nbatch);
	text = t->batch_text[t->batch_next];
	reply->selected = t->batch_selected[t->batch_next];
	reply->other = text ? strdup(text) : NULL;
	t->batch_next++;
	t->batch_answers++;
	return 0;
}

static void host_replies_free(struct fyai_ask_reply *replies, size_t n)
{
	size_t i;

	for (i = 0; i < n; i++) {
		free(replies[i].other);
		replies[i].other = NULL;
	}
}

static int host_ask(void *data, fy_generic questions, const char *from,
		    fyai_ask_done_fn done, void *user)
{
	struct mt *t = data;
	const char *json;
	size_t i;

	if (t->ask_refuse)
		return -1;
	json = mt_json(t, questions);
	for (i = 0; i < MT_ASK_MAX; i++)
		if (!t->asks[i].done)
			break;
	FYAI_TCHECK(i < MT_ASK_MAX && json);
	t->asks[i].done = done;
	t->asks[i].user = user;
	t->asks[i].questions = strdup(json);
	t->asks[i].from = strdup(from);
	t->asked++;
	return 0;
}

static void mt_ask_drop(struct mt *t, size_t i)
{
	free(t->asks[i].questions);
	free(t->asks[i].from);
	memmove(&t->asks[i], &t->asks[i + 1],
		(MT_ASK_MAX - i - 1) * sizeof(t->asks[0]));
	memset(&t->asks[MT_ASK_MAX - 1], 0, sizeof(t->asks[0]));
}

static void host_ask_close(void *data, void *user)
{
	struct mt *t = data;
	size_t i;

	t->asks_closed++;
	for (i = 0; i < MT_ASK_MAX; i++)
		if (t->asks[i].done && t->asks[i].user == user) {
			mt_ask_drop(t, i);
			return;
		}
}

static void host_open_browser(void *data, const char *url)
{
	struct mt *t = data;

	t->browsers++;
	snprintf(t->browser_url, sizeof(t->browser_url), "%s", url);
}

static void host_open_url(void *data, const char *server, const char *url)
{
	struct mt *t = data;

	(void)server;
	t->auth_urls++;
	snprintf(t->auth_url, sizeof(t->auth_url), "%s", url);
	if (t->auto_redirect)
		mt_redirect(t, t->redirect_query);
}

static const char *host_env(void *data, const char *name)
{
	(void)data;
	return !strcmp(name, "TOKEN_VAR") ? "envtok" : NULL;
}

static struct fy_generic_builder *host_rows_begin(void *data)
{
	struct mt *t = data;

	return t->transient.gb;
}

static void host_rows_show(void *data, fy_generic rows)
{
	struct mt *t = data;
	const char *json = fyut_emit_json_string(t->gb, rows);

	t->rows_shown++;
	snprintf(t->rows, sizeof(t->rows), "%s", json ? json : "");
}

static void host_hold(void *data, bool hold)
{
	struct mt *t = data;

	t->holds += hold ? 1 : -1;
}

static fy_generic host_skills(void *data, struct fy_generic_builder *gb,
			      const char *server, fy_generic list,
			      fy_generic skills)
{
	fy_generic item;

	(void)data; (void)server;
	fy_foreach(item, skills)
		list = fy_append(gb, list, item);
	return list;
}

static char *host_record_load(void *data, const char *name)
{
	struct mt *t = data;
	const char *json = mt_record(t, name);

	t->loads++;
	return json ? strdup(json) : NULL;
}

static int host_record_save(void *data, const char *name, const char *json)
{
	struct mt *t = data;

	t->saves++;
	if (t->save_busy > 0) {
		t->save_busy--;
		return -2;
	}
	if (t->save_fail)
		return -1;
	mt_record_set(t, name, json);
	return 0;
}

static int host_record_delete(void *data, const char *name)
{
	struct mt *t = data;

	t->deletes++;
	if (t->delete_rc)
		return t->delete_rc;
	mt_record_set(t, name, NULL);
	return 0;
}

static char *host_secret(void *data, fy_generic ref)
{
	struct mt *t = data;
	const char *value = fy_get(ref, "value", "");

	if (!strcmp(value, "SECRET"))
		return strdup("hush");
	if (!strcmp(value, "KEY"))
		return fyai_jose_key_pem(t->key);
	if (!strcmp(value, "ASSERT"))
		return strdup("workload-assertion");
	if (!strcmp(value, "IDTOKEN"))
		return strdup("id-token-1");
	if (!strcmp(value, "IDPSECRET"))
		return strdup("idp-secret");
	if (!strcmp(value, "BADKEY"))
		return strdup("not a key");
	return NULL;
}

static fy_generic host_image(void *data, struct fy_generic_builder *gb,
			     fy_generic item)
{
	struct mt *t = data;

	if (!t->image || strcmp(fy_get(item, "type", ""), "image"))
		return fy_invalid;
	return fy_sequence(gb, fy_mapping(gb, "type", "image_url",
					  "url", "data:x"));
}

static struct fyai_mcp_oauth_refresh *
host_refresh_submit(void *data, const struct fyai_mcp_oauth_spec *spec,
		    fyai_mcp_oauth_done_fn done, void *userdata)
{
	struct mt *t = data;
	struct mt_refresh *r = &t->refresh;

	FYAI_TCHECK(!r->handle);
	/* A handle of the heap: the state of the refresh is in the test. */
	r->handle = calloc(1, 1);
	r->done = done;
	r->userdata = userdata;
	r->submits++;
#define MT_KEEP(field) \
	snprintf(r->field, sizeof(r->field), "%s", spec->field ? spec->field : "")
	MT_KEEP(server);
	MT_KEEP(issuer);
	MT_KEEP(token_endpoint);
	MT_KEEP(client_id);
	MT_KEEP(client_secret);
	MT_KEEP(store_secret);
	MT_KEEP(refresh_token);
	MT_KEEP(access_token);
	MT_KEEP(scopes);
#undef MT_KEEP
	r->auth = spec->auth;
	r->has_client_key = spec->client_key != NULL;
	r->has_dpop_key = spec->dpop_key != NULL;
	r->dpop_token = spec->dpop_token;
	return (struct fyai_mcp_oauth_refresh *)r->handle;
}

static void host_refresh_cancel(struct fyai_mcp_oauth_refresh *request)
{
	(void)request;
}

static void host_refresh_destroy(struct fyai_mcp_oauth_refresh *request)
{
	free(request);
}

static int host_child_prepare(void *data, int in_fd, int out_fd,
			      const char *cwd, bool confine)
{
	struct mt *t = data;

	if (t->child_fail) {
		fyai_test_coverage_flush();
		return t->child_fail;
	}
	if (dup2(in_fd, STDIN_FILENO) < 0 || dup2(out_fd, STDOUT_FILENO) < 0)
		return 125;
	if (*cwd && chdir(cwd))
		return 125;
	if (setenv("MT_CONFINE", confine ? "yes" : "no", 1))
		return 125;
	fyai_test_coverage_flush();
	return 0;
}

/* ---- the server ------------------------------------------------------------ */

/* Drop the space after ':' and ',' of JSON, so that a test can match it. */
static void mt_compact(char *s)
{
	char *out = s, *start = s;
	bool quoted = false;

	for (; *s; s++) {
		if (quoted) {
			if (*s == '\\' && s[1])
				*out++ = *s++;
			else if (*s == '"')
				quoted = false;
		} else if (*s == '"') {
			quoted = true;
		} else if (*s == ' ' && out > start &&
			   (out[-1] == ':' || out[-1] == ',')) {
			continue;
		}
		*out++ = *s;
	}
	*out = '\0';
}

bool mt_status_answer(struct mt *t, struct fyai_http_answer *a, int status,
		      const char *headers, const char *body)
{
	a->status = status;
	if (headers) {
		snprintf(t->headers, sizeof(t->headers), "%s", headers);
		a->headers = t->headers;
	}
	snprintf(t->answer, sizeof(t->answer), "%s", body ? body : "");
	a->body = t->answer;
	return true;
}

bool mt_result(struct mt *t, const struct mt_req *r,
	       struct fyai_http_answer *a, const char *result)
{
	a->status = 200;
	snprintf(t->answer, sizeof(t->answer),
		 "{\"jsonrpc\":\"2.0\",\"id\":%lld,\"result\":%s}", r->id,
		 result);
	a->body = t->answer;
	return true;
}

bool mt_error(struct mt *t, const struct mt_req *r, struct fyai_http_answer *a,
	      long long code, const char *message, const char *data)
{
	a->status = 200;
	snprintf(t->answer, sizeof(t->answer),
		 "{\"jsonrpc\":\"2.0\",\"id\":%lld,\"error\":{\"code\":%lld,"
		 "\"message\":\"%s\"%s%s}}", r->id, code, message,
		 data ? ",\"data\":" : "", data ? data : "");
	a->body = t->answer;
	return true;
}

static bool mt_default(struct mt *t, const struct mt_req *r,
		       struct fyai_http_answer *a)
{
	const char *caps = t->capabilities ? t->capabilities : "{\"tools\":{}}";
	char *result = NULL;
	int rc;

	a->status = 200;
	if (strcmp(r->http->method, "POST")) {
		a->status = strcmp(r->http->method, "DELETE") ? 405 : 200;
		return true;
	}
	if (r->notification) {
		a->status = 202;
		return true;
	}
	if (!strcmp(r->rpc, "server/discover") && !t->legacy) {
		rc = asprintf(&result, "{\"resultType\":\"complete\","
			"\"supportedVersions\":[\"2026-07-28\"],"
			"\"capabilities\":%s%s%s%s}", caps,
			t->instructions ? ",\"instructions\":\"" : "",
			t->instructions ? t->instructions : "",
			t->instructions ? "\"" : "");
	} else if (!strcmp(r->rpc, "initialize")) {
		rc = asprintf(&result, "{\"protocolVersion\":\"2025-06-18\","
			"\"capabilities\":%s,"
			"\"serverInfo\":{\"name\":\"mock\",\"version\":\"1\"}}",
			caps);
		a->headers = "Content-Type: application/json\r\n"
			     "Mcp-Session-Id: S1\r\n";
	} else if (!strcmp(r->rpc, "tools/list")) {
		rc = asprintf(&result,
			"{\"resultType\":\"complete\",\"tools\":%s}",
			t->tools ? t->tools : "[{\"name\":\"echo\","
			"\"inputSchema\":{\"type\":\"object\"}}]");
	} else if (!strcmp(r->rpc, "tools/call")) {
		rc = asprintf(&result, "%s", t->call_result ? t->call_result :
			"{\"resultType\":\"complete\",\"content\":"
			"[{\"type\":\"text\",\"text\":\"done\"}]}");
	} else {
		return mt_error(t, r, a, -32601, "no", NULL);
	}
	FYAI_TCHECK(rc >= 0);
	mt_result(t, r, a, result);
	free(result);
	return true;
}

static bool mt_serve_request(void *data, const struct fyai_http_seen *req,
			     struct fyai_http_answer *a)
{
	struct mt *t = data;
	struct mt_req r = { .http = req, .rpc = "" };
	struct mt_seen *s;
	fy_generic id;

	r.frame = fy_invalid;
	r.params = fy_invalid;
	r.notification = true;
	if (*req->body) {
		r.frame = fyut_parse_json_string(t->gb, req->body);
		if (fy_is_mapping(r.frame)) {
			r.rpc = fy_gb_intern_string(t->gb,
					fy_get(r.frame, "method", ""));
			r.params = fy_get(r.frame, "params", fy_invalid);
			id = fy_get(r.frame, "id", fy_invalid);
			r.notification = !fy_is_valid(id);
			r.id = fy_is_valid(id) ? fy_cast(id, 0LL) : 0;
		}
	}
	FYAI_TCHECK(t->nlog < MT_LOG_MAX);
	s = &t->log[t->nlog++];
	snprintf(s->method, sizeof(s->method), "%s", req->method);
	snprintf(s->target, sizeof(s->target), "%s", req->target);
	snprintf(s->rpc, sizeof(s->rpc), "%s", r.rpc);
	snprintf(s->body, sizeof(s->body), "%s", req->body);
	mt_compact(s->body);
	snprintf(s->headers, sizeof(s->headers), "%s", req->headers);
	/* The log of the mock holds a few requests only: keep it empty. */
	t->web.nseen = 0;
	if (t->route && t->route(t, &r, a))
		return true;
	return mt_default(t, &r, a);
}

/* ---- the test state -------------------------------------------------------- */

struct mt *mt_new(void)
{
	struct fy_auto_allocator_cfg acfg = {
		.scenario = FYAST_PER_TAG_FREE_DEDUP,
	};
	struct fy_generic_builder_cfg gbc = {
		.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED |
			 FYGBCF_CREATE_TAG,
	};
	struct mt *t = calloc(1, sizeof(*t));

	FYAI_TCHECK(t);
	FYAI_TCHECK(curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK);
	t->log = calloc(MT_LOG_MAX, sizeof(*t->log));
	t->diag = fyai_diag_create();
	t->loop = fyai_loop_create(t->diag);
	FYAI_TCHECK(t->log && t->diag && t->loop);
	t->pump = fyai_curl_pump_create(t->loop, t->diag);
	FYAI_TCHECK(t->pump);
	fyai_transient_init(&t->transient);
	t->transient.parent_gb = &t->gb;
	t->work_allocator = fy_allocator_create("auto", &acfg);
	gbc.allocator = t->work_allocator;
	t->gb = fy_generic_builder_create(&gbc);
	FYAI_TCHECK(t->gb);
	FYAI_TCHECK(!fyai_transient_setup(&t->transient));
	t->servers = fy_invalid;
	t->controller = fy_invalid;
	t->protocol = "auto";
	t->protocol_version = "2026-07-28";
	t->timeout = 5;
	t->probe_timeout = 5;
	t->mrtr_rounds = 4;
	t->may_ask = true;
	t->can_elicit = true;
	return t;
}

void mt_serve(struct mt *t)
{
	fyai_http_mock_start(&t->web, mt_loop(t), t->diag, NULL, 0);
	t->web.handler = mt_serve_request;
	t->web.data = t;
}

fy_generic mt_yaml(struct mt *t, const char *text)
{
	char *buf = NULL;
	size_t len = 0;
	const char *at;
	FILE *fp;
	fy_generic v;

	fp = open_memstream(&buf, &len);
	FYAI_TCHECK(fp);
	while ((at = strstr(text, "$URL"))) {
		fwrite(text, 1, (size_t)(at - text), fp);
		/* The URL ends in a slash. */
		fputs(t->web.url, fp);
		text = at + 4;
	}
	fputs(text, fp);
	FYAI_TCHECK(!fclose(fp));
	v = fy_parse(t->gb, buf, FYOPPF_DISABLE_DIRECTORY | FYOPPF_MODE_YAML_1_2 |
		     FYOPPF_INPUT_TYPE_STRING, NULL);
	FYAI_TCHECK(fy_is_valid(v));
	v = fy_gb_internalize(t->gb, v);
	free(buf);
	return v;
}

void mt_client(struct mt *t)
{
	const struct fyai_mcp_feed_ops feed = {
		.create = feed_create,
		.destroy = feed_destroy,
		.drop_waiting = feed_nothing,
		.release = feed_nothing,
		.policy = feed_policy,
		.distrust = feed_nothing,
		.set_window = feed_set_window,
		.window = feed_count,
		.credits = feed_count,
		.refill = feed_nothing,
		.paused = feed_nothing,
		.set_per_kind = feed_set_per_kind,
		.load_cursor = feed_load_cursor,
		.cursor = feed_cursor,
		.stats = feed_stats,
		.set_kinds = feed_set_kinds,
		.kinds = feed_kinds,
		.listed = feed_listed,
		.record = feed_record,
	};
	const struct fyai_mcp_host host = {
		.options = host_options,
		.record_load = host_record_load,
		.record_save = host_record_save,
		.record_delete = host_record_delete,
		.secret = host_secret,
		.open_url = host_open_url,
		.refresh_submit = host_refresh_submit,
		.refresh_cancel = host_refresh_cancel,
		.refresh_destroy = host_refresh_destroy,
		.refresh_abort = host_refresh_destroy,
		.can_elicit = host_can_elicit,
		.may_ask = host_may_ask,
		.batch = host_batch,
		.batch_answer = host_batch_answer,
		.replies_free = host_replies_free,
		.ask = host_ask,
		.ask_close = host_ask_close,
		.open_browser = host_open_browser,
		.child_prepare = host_child_prepare,
		.rpc_cfg = host_rpc_cfg,
		.log = host_log,
		.tools_published = host_published,
		.tools_apply = host_apply,
		.rows_begin = host_rows_begin,
		.rows_show = host_rows_show,
		.hold = host_hold,
		.image = host_image,
		.skills_collect = host_skills,
		.env = host_env,
	};

	t->feed = feed;
	t->host = host;
	t->host.feed = &t->feed;
	fyai_mcp_state_init(&t->mcp, t->loop, &t->transient, t->diag);
	fyai_mcp_set_host(&t->mcp, &t->host, t);
}

int mt_connect(struct mt *t)
{
	mt_client(t);
	return fyai_mcp_refresh(&t->mcp);
}

void mt_free(struct mt *t)
{
	size_t i;

	if (t->mcp.host)
		fyai_mcp_cleanup(&t->mcp);
	if (t->redirect_xfer)
		fyai_curl_transfer_destroy(t->redirect_xfer);
	if (t->redirect_curl)
		curl_easy_cleanup(t->redirect_curl);
	if (t->web.h) {
		FYAI_TCHECK(!t->web.extra);
		fyai_http_mock_stop(&t->web);
	}
	/* Nothing may be left to answer. */
	for (i = 0; i < MT_ASK_MAX; i++)
		FYAI_TCHECK(!t->asks[i].done);
	fyai_diag_drain(t->diag);
	fyai_curl_pump_destroy(t->pump);
	fyai_loop_destroy(t->loop);
	fyai_diag_destroy(t->diag);
	fyai_transient_cleanup(&t->transient);
	fy_generic_builder_destroy(t->gb);
	fy_allocator_destroy(t->work_allocator);
	curl_global_cleanup();
	for (i = 0; i < MT_RECORD_MAX; i++)
		free(t->records[i].json);
	EVP_PKEY_free(t->key);
	free(t->log);
	free(t);
}

struct fyai_event_loop *mt_loop(struct mt *t)
{
	struct fyai_event_loop *el = fyai_loop_get(t->loop);

	FYAI_TCHECK(el);
	return el;
}

void mt_step(struct mt *t, fyai_event_ms_t end)
{
	FYAI_TCHECK(fyai_event_now_ms() < end);
	FYAI_TCHECK(fyai_event_loop_step(mt_loop(t), 20) >= 0);
}

void mt_run(struct mt *t, int ms)
{
	fyai_event_ms_t end = fyai_event_now_ms() + ms;

	while (fyai_event_now_ms() < end)
		FYAI_TCHECK(fyai_event_loop_step(mt_loop(t), 10) >= 0);
}

const char *mt_json(struct mt *t, fy_generic v)
{
	const char *json = fyut_emit_json_string(t->gb, v);
	char *copy;

	FYAI_TCHECK(json);
	copy = strdup(json);
	FYAI_TCHECK(copy);
	mt_compact(copy);
	json = fy_gb_intern_string(t->gb, copy);
	free(copy);
	return json;
}

fy_generic mt_status(struct mt *t, const char *name)
{
	fy_generic rows = fyai_mcp_status_data(&t->mcp, t->gb), row;

	fy_foreach(row, rows)
		if (!strcmp(fy_get(row, "server", ""), name))
			return row;
	return fy_invalid;
}

const char *mt_state(struct mt *t, const char *name)
{
	fy_generic row = mt_status(t, name);

	return fy_is_valid(row) ?
		fy_gb_intern_string(t->gb, fy_get(row, "state", "")) : "";
}

const char *mt_error_text(struct mt *t, const char *name)
{
	fy_generic row = mt_status(t, name);

	return fy_is_valid(row) ?
		fy_gb_intern_string(t->gb, fy_get(row, "error", "")) : "";
}

struct fyai_mcp_call_request *mt_submit(struct mt *t, const char *tool,
					const char *args)
{
	fy_generic v = args ? mt_yaml(t, args) : fy_map_empty;

	return fyai_mcp_call_submit(&t->mcp, tool, v, NULL, NULL);
}

const char *mt_finish(struct mt *t, struct fyai_mcp_call_request *request,
		      bool *okp)
{
	fy_generic result;
	const char *json;

	FYAI_TCHECK(request);
	MT_WAIT(t, fyai_mcp_call_done(request));
	result = fyai_mcp_call_collect(request, okp);
	FYAI_TCHECK(fy_is_valid(result));
	json = mt_json(t, fy_gb_internalize(t->gb, result));
	fyai_mcp_call_destroy(request);
	return json;
}

const char *mt_call(struct mt *t, const char *tool, const char *args,
		    bool *okp)
{
	return mt_finish(t, mt_submit(t, tool, args), okp);
}

unsigned int mt_count(const struct mt *t, const char *rpc)
{
	unsigned int n = 0;
	size_t i;

	for (i = 0; i < t->nlog; i++)
		if (!strcmp(t->log[i].rpc, rpc))
			n++;
	return n;
}

const struct mt_seen *mt_nth(const struct mt *t, const char *rpc,
			     unsigned int n)
{
	size_t i;

	for (i = 0; i < t->nlog; i++)
		if (!strcmp(t->log[i].rpc, rpc) && !n--)
			return &t->log[i];
	return NULL;
}

unsigned int mt_targets(const struct mt *t, const char *part)
{
	unsigned int n = 0;
	size_t i;

	for (i = 0; i < t->nlog; i++)
		if (strstr(t->log[i].target, part))
			n++;
	return n;
}

const struct mt_seen *mt_target(const struct mt *t, const char *part,
				unsigned int n)
{
	size_t i;

	for (i = 0; i < t->nlog; i++)
		if (strstr(t->log[i].target, part) && !n--)
			return &t->log[i];
	return NULL;
}

bool mt_header(const struct mt_seen *s, const char *line)
{
	const char *at = s->headers;
	size_t len = strlen(line);

	while (at && *at) {
		if (!strncasecmp(at, line, len) &&
		    (at[len] == '\n' || !at[len]))
			return true;
		at = strchr(at, '\n');
		at = at ? at + 1 : NULL;
	}
	return false;
}

static void mt_answer_done(struct mt *t, const struct fyai_ask_reply *replies,
			   size_t n)
{
	fyai_ask_done_fn done = t->asks[0].done;
	void *user = t->asks[0].user;

	FYAI_TCHECK(done);
	mt_ask_drop(t, 0);
	done(user, replies, n);
}

void mt_answer(struct mt *t, const unsigned int *selected,
	       const char *const *other, size_t n)
{
	struct fyai_ask_reply replies[FYAI_ASK_FORM_MAX] = { 0 };
	size_t i;

	FYAI_TCHECK(n <= FYAI_ASK_FORM_MAX);
	for (i = 0; i < n; i++) {
		replies[i].selected = selected[i];
		replies[i].other = other && other[i] ? strdup(other[i]) : NULL;
	}
	mt_answer_done(t, replies, n);
	for (i = 0; i < n; i++)
		free(replies[i].other);
}

void mt_answer_none(struct mt *t)
{
	mt_answer_done(t, NULL, 0);
}

size_t mt_pending_asks(const struct mt *t)
{
	size_t i, n = 0;

	for (i = 0; i < MT_ASK_MAX; i++)
		if (t->asks[i].done)
			n++;
	return n;
}

bool mt_auth_param(struct mt *t, const char *name, char *out, size_t size)
{
	const char *p = strchr(t->auth_url, '?');
	size_t len = strlen(name), vlen;
	char *plain;

	while (p) {
		p++;
		if (!strncmp(p, name, len) && p[len] == '=') {
			p += len + 1;
			vlen = strcspn(p, "&");
			plain = curl_easy_unescape(NULL, p, (int)vlen, NULL);
			FYAI_TCHECK(plain);
			snprintf(out, size, "%s", plain);
			curl_free(plain);
			return true;
		}
		p = strchr(p, '&');
	}
	return false;
}

static size_t mt_sink(char *ptr, size_t size, size_t n, void *data)
{
	(void)ptr; (void)data;
	return size * n;
}

static void mt_redirect_done(struct fyai_curl_transfer *xfer, void *data)
{
	struct mt *t = data;
	CURLcode code = fyai_curl_collect(xfer);

	if (code == CURLE_OK)
		curl_easy_getinfo(t->redirect_curl, CURLINFO_RESPONSE_CODE,
				  &t->redirect_status);
	else
		t->redirect_status = -1;
	fyai_curl_transfer_destroy(xfer);
	t->redirect_xfer = NULL;
}

void mt_redirect(struct mt *t, const char *query)
{
	char uri[256], state[256], url[1024];

	FYAI_TCHECK(mt_auth_param(t, "redirect_uri", uri, sizeof(uri)));
	FYAI_TCHECK(mt_auth_param(t, "state", state, sizeof(state)));
	snprintf(url, sizeof(url), "%s?%s&state=%s", uri,
		 query ? query : "code=abc", state);
	FYAI_TCHECK(!t->redirect_xfer);
	if (t->redirect_curl)
		curl_easy_cleanup(t->redirect_curl);
	t->redirect_status = 0;
	t->redirect_curl = curl_easy_init();
	FYAI_TCHECK(t->redirect_curl);
	curl_easy_setopt(t->redirect_curl, CURLOPT_URL, url);
	curl_easy_setopt(t->redirect_curl, CURLOPT_WRITEFUNCTION, mt_sink);
	curl_easy_setopt(t->redirect_curl, CURLOPT_TIMEOUT, 10L);
	t->redirect_xfer = fyai_curl_submit(t->pump, t->redirect_curl,
					    mt_redirect_done, t);
	FYAI_TCHECK(t->redirect_xfer);
}

void mt_refresh_answer(struct mt *t, enum fyai_mcp_oauth_outcome outcome,
		       const char *access, const char *refresh,
		       time_t expires_at, const char *message)
{
	struct mt_refresh *r = &t->refresh;
	struct fyai_mcp_oauth_result res = {
		.outcome = outcome,
		.access_token = access,
		.refresh_token = refresh,
		.expires_at = expires_at,
		.message = message,
	};
	struct fyai_mcp_oauth_refresh *h;

	FYAI_TCHECK(r->handle);
	h = (struct fyai_mcp_oauth_refresh *)r->handle;
	r->handle = NULL;
	r->done(h, &res, r->userdata);
}

const char *mt_record(struct mt *t, const char *name)
{
	size_t i;

	for (i = 0; i < MT_RECORD_MAX; i++)
		if (t->records[i].json && !strcmp(t->records[i].name, name))
			return t->records[i].json;
	return NULL;
}

void mt_record_set(struct mt *t, const char *name, const char *json)
{
	size_t i, slot = MT_RECORD_MAX;

	for (i = 0; i < MT_RECORD_MAX; i++) {
		if (t->records[i].json && !strcmp(t->records[i].name, name)) {
			slot = i;
			break;
		}
		if (!t->records[i].json && slot == MT_RECORD_MAX)
			slot = i;
	}
	FYAI_TCHECK(slot < MT_RECORD_MAX);
	free(t->records[slot].json);
	t->records[slot].json = json ? strdup(json) : NULL;
	snprintf(t->records[slot].name, sizeof(t->records[slot].name), "%s",
		 name);
}
