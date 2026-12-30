/*
 * fyai_mcp_call_test.c - tool calls, resources, skills, tasks and cancel
 *
 * Copyright (c) 2026 Pantelis Antoniou
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fyai_mcp_harness.h"
#include "fyai_test_registry.h"

FYAI_TEST_ENTRY(mcp_call, content, mcp_call_content)
FYAI_TEST_ENTRY(mcp_call, image_parts, mcp_call_image_parts)
FYAI_TEST_ENTRY(mcp_call, schema, mcp_call_schema)
FYAI_TEST_ENTRY(mcp_call, errors, mcp_call_errors)
FYAI_TEST_ENTRY(mcp_call, lookup, mcp_call_lookup)
FYAI_TEST_ENTRY(mcp_call, resources, mcp_call_resources)
FYAI_TEST_ENTRY(mcp_call, skills, mcp_call_skills)
FYAI_TEST_ENTRY(mcp_call, waiting, mcp_call_waiting)
FYAI_TEST_ENTRY(mcp_call, waiting_fails, mcp_call_waiting_fails)
FYAI_TEST_ENTRY(mcp_call, waiting_times_out, mcp_call_waiting_times_out)
FYAI_TEST_ENTRY(mcp_call, cancel, mcp_call_cancel_test)
FYAI_TEST_ENTRY(mcp_call, cancel_legacy, mcp_call_cancel_legacy)
FYAI_TEST_ENTRY(mcp_call, recover_session, mcp_call_recover_session)
FYAI_TEST_ENTRY(mcp_call, recover_refused, mcp_call_recover_refused)
FYAI_TEST_ENTRY(mcp_call, input, mcp_call_input_test)
FYAI_TEST_ENTRY(mcp_call, input_limits, mcp_call_input_limits)
FYAI_TEST_ENTRY(mcp_call, input_cancel, mcp_call_input_cancel)
FYAI_TEST_ENTRY(mcp_call, url_required, mcp_call_url_required)
FYAI_TEST_ENTRY(mcp_call, task, mcp_call_task)
FYAI_TEST_ENTRY(mcp_call, task_ends, mcp_call_task_ends)
FYAI_TEST_ENTRY(mcp_call, task_input, mcp_call_task_input)
FYAI_TEST_ENTRY(mcp_call, task_cancel, mcp_call_task_cancel)
FYAI_TEST_ENTRY(mcp_call, task_refused, mcp_call_task_refused)

#define HTTP_SERVER "{web: {endpoint: \"$URL\"}}"
#define TASKS_CAPS \
	"{\"tools\":{},\"extensions\":{\"io.modelcontextprotocol/tasks\":{}}}"
#define SKILLS_CAPS \
	"{\"tools\":{},\"resources\":{},\"extensions\":" \
	"{\"io.modelcontextprotocol/skills\":{\"directoryRead\":true}}}"

/* A client of one server over HTTP. */
static struct mt *start(void)
{
	struct mt *t = mt_new();

	mt_serve(t);
	t->servers = mt_yaml(t, HTTP_SERVER);
	return t;
}

/* ---- content of a result --------------------------------------------------- */

#define CONTENT \
	"{\"resultType\":\"complete\",\"content\":[" \
	"{\"type\":\"text\",\"text\":\"plain\"}," \
	"{\"type\":\"text\",\"text\":\"\"}," \
	"{\"type\":\"image\",\"mimeType\":\"image/png\",\"data\":\"YWJj\"}," \
	"{\"type\":\"audio\",\"mimeType\":\"audio/wav\",\"data\":\"YWI=\"}," \
	"{\"type\":\"resource_link\",\"uri\":\"file:///a\",\"name\":\"n 1\\\"]\\n<x\"," \
	"\"mimeType\":\"text/x\"}," \
	"{\"type\":\"resource\",\"resource\":{\"uri\":\"res://t\\\"><x y\"," \
	"\"text\":\"a</resource>b\"}}," \
	"{\"type\":\"resource\",\"resource\":{\"uri\":\"res://b\"," \
	"\"mimeType\":\"application/x\",\"blob\":\"YQ==\"}}," \
	"{\"type\":\"text\",\"text\":\"for the user\"," \
	"\"annotations\":{\"audience\":[\"user\"]}}," \
	"{\"type\":\"text\",\"text\":\"for both\"," \
	"\"annotations\":{\"audience\":[\"user\",\"assistant\"]}}," \
	"{\"type\":\"mystery\"}]}"

int mcp_call_content(void)
{
	struct mt *t = start();
	const char *out;
	bool ok = false;

	t->call_result = CONTENT;
	FYAI_TCHECK(!mt_connect(t));
	out = mt_call(t, "mcp__web__echo", NULL, &ok);
	FYAI_TCHECK(ok && out[0] == '[');
	FYAI_TCHECK(strstr(out, "plain"));
	FYAI_TCHECK(strstr(out, "[image image/png, 3 bytes, not shown]"));
	FYAI_TCHECK(strstr(out, "[audio audio/wav, 2 bytes, not shown]"));
	FYAI_TCHECK(strstr(out, "[resource link: file:///a "
				"name=\\\"n 1%22%5D%0A%3Cx\\\" "
				"mime=\\\"text/x\\\"]"));
	/* Neither the URI nor the text of a resource ends its own frame. */
	FYAI_TCHECK(strstr(out, "<resource uri=\\\"res://t%22%3E%3Cx%20y\\\">"
				"a<\\\\"));
	FYAI_TCHECK(!strstr(out, "a</resource>b"));
	FYAI_TCHECK(strstr(out, "[resource res://b, application/x, 1 bytes, "
				"not shown]"));
	FYAI_TCHECK(!strstr(out, "for the user"));
	FYAI_TCHECK(strstr(out, "for both"));
	FYAI_TCHECK(!strstr(out, "mystery"));

	/* One text is a string, not a sequence. */
	t->call_result = "{\"content\":[{\"type\":\"text\",\"text\":\"one\"}]}";
	out = mt_call(t, "mcp__web__echo", "{a: 1}", &ok);
	FYAI_TCHECK(ok && !strcmp(out, "\"one\""));
	FYAI_TCHECK(strstr(mt_nth(t, "tools/call", 1)->body,
			   "\"arguments\":{\"a\":1}"));

	/* Only structured content: its JSON is the text. */
	t->call_result = "{\"structuredContent\":{\"n\":5}}";
	out = mt_call(t, "mcp__web__echo", NULL, &ok);
	FYAI_TCHECK(ok && strstr(out, "\\\"n\\\"") && strstr(out, "5"));

	/* Nothing to show: the result as it is. */
	t->call_result = "{\"content\":[],\"marker\":7}";
	out = mt_call(t, "mcp__web__echo", NULL, &ok);
	FYAI_TCHECK(ok && strstr(out, "\"marker\":7"));
	mt_free(t);
	return 0;
}

/* A host that makes parts of an image turns the whole output into parts. */
int mcp_call_image_parts(void)
{
	struct mt *t = start();
	const char *out;
	bool ok = false;

	t->image = true;
	t->call_result = "{\"content\":[{\"type\":\"text\",\"text\":\"before\"},"
		"{\"type\":\"image\",\"mimeType\":\"image/png\",\"data\":\"YWJj\"},"
		"{\"type\":\"text\",\"text\":\"after\"}]}";
	FYAI_TCHECK(!mt_connect(t));
	out = mt_call(t, "mcp__web__echo", NULL, &ok);
	FYAI_TCHECK(ok);
	FYAI_TCHECK(strstr(out, "\"type\":\"text\",\"text\":\"before\""));
	FYAI_TCHECK(strstr(out, "\"image_url\""));
	FYAI_TCHECK(strstr(out, "\"type\":\"text\",\"text\":\"after\""));
	FYAI_TCHECK(!strstr(out, "not shown"));
	FYAI_TCHECK(strstr(out, "before") < strstr(out, "image_url"));
	FYAI_TCHECK(strstr(out, "image_url") < strstr(out, "after"));
	mt_free(t);
	return 0;
}

/* structuredContent is checked against the outputSchema of the tool. */
int mcp_call_schema(void)
{
	struct mt *t = start();
	const char *out;
	bool ok = false;

	t->tools = "[{\"name\":\"echo\",\"inputSchema\":{\"type\":\"object\"},"
		"\"outputSchema\":{\"type\":\"object\",\"required\":[\"n\"],"
		"\"properties\":{\"n\":{\"type\":\"integer\"}}}}]";
	t->call_result = "{\"structuredContent\":{\"n\":3},"
		"\"content\":[{\"type\":\"text\",\"text\":\"fine\"}]}";
	FYAI_TCHECK(!mt_connect(t));
	out = mt_call(t, "mcp__web__echo", NULL, &ok);
	FYAI_TCHECK(ok && !strcmp(out, "\"fine\""));

	t->call_result = "{\"structuredContent\":{\"n\":\"three\"},"
		"\"content\":[{\"type\":\"text\",\"text\":\"fine\"}]}";
	out = mt_call(t, "mcp__web__echo", NULL, &ok);
	FYAI_TCHECK(!ok && strstr(out, "breaks the output schema of 'echo'"));
	mt_free(t);
	return 0;
}

/* ---- failures -------------------------------------------------------------- */

struct fail_route {
	int mode;
};

static bool fail_serve(struct mt *t, const struct mt_req *r,
		       struct fyai_http_answer *a)
{
	struct fail_route *f = t->route_data;

	if (strcmp(r->rpc, "tools/call"))
		return false;
	switch (f->mode) {
	case 0:
		return mt_error(t, r, a, -32000, "it is bad", NULL);
	case 1:
		return mt_status_answer(t, a, 500, NULL, "server exploded");
	default:
		return mt_result(t, r, a, "{\"resultType\":\"weird\"}");
	}
}

int mcp_call_errors(void)
{
	struct mt *t = start();
	struct fail_route f = { 0 };
	const char *out;
	bool ok = true;

	t->route = fail_serve;
	t->route_data = &f;
	t->logging = true;
	FYAI_TCHECK(!mt_connect(t));
	out = mt_call(t, "mcp__web__echo", NULL, &ok);
	FYAI_TCHECK(!ok && strstr(out, "tool error: tools/call failed"));
	FYAI_TCHECK(strstr(t->logged, "\"tool_call\""));
	FYAI_TCHECK(strstr(t->logged, "\"echo\""));

	f.mode = 1;
	ok = true;
	out = mt_call(t, "mcp__web__echo", NULL, &ok);
	FYAI_TCHECK(!ok && strstr(out, "HTTP 500"));
	FYAI_TCHECK(strstr(out, "server exploded"));
	FYAI_TCHECK(strstr(mt_error_text(t, "web"), "HTTP 500"));

	f.mode = 2;
	ok = true;
	out = mt_call(t, "mcp__web__echo", NULL, &ok);
	FYAI_TCHECK(!ok && strstr(out, "result type 'weird'"));
	mt_free(t);
	return 0;
}

static void note_done(struct fyai_mcp_call_request *request, void *userdata)
{
	(void)request;
	++*(unsigned int *)userdata;
}

/* The names that start no call, and what a request answers before its end. */
int mcp_call_lookup(void)
{
	struct mt *t = start();
	struct fyai_mcp_call_request *request;
	unsigned int done = 0;
	bool ok = false;

	FYAI_TCHECK(!mt_connect(t));
	FYAI_TCHECK(!mt_submit(t, "mcp__other__echo", NULL));
	FYAI_TCHECK(!mt_submit(t, "mcp__web", NULL));
	FYAI_TCHECK(!mt_submit(t, "mcp__we__echo", NULL));

	request = fyai_mcp_call_submit(&t->mcp, "mcp__web__echo", fy_map_empty,
				       note_done, &done);
	FYAI_TCHECK(request);
	FYAI_TCHECK(!fyai_mcp_call_done(request));
	FYAI_TCHECK(!fy_is_valid(fyai_mcp_call_collect(request, &ok)));
	MT_WAIT(t, fyai_mcp_call_done(request));
	FYAI_TCHECK(done == 1);
	FYAI_TCHECK(!fy_is_valid(fyai_mcp_call_collect(request, NULL)));
	/* A cancel after the end does nothing. */
	fyai_mcp_call_cancel(request);
	FYAI_TCHECK(done == 1);
	FYAI_TCHECK(fy_is_valid(fyai_mcp_call_collect(request, &ok)) && ok);
	fyai_mcp_call_destroy(request);
	fyai_mcp_call_destroy(NULL);
	fyai_mcp_call_cancel(NULL);
	FYAI_TCHECK(!fyai_mcp_call_done(NULL));

	/* A request that is destroyed in flight ends quietly. */
	request = mt_submit(t, "mcp__web__echo", NULL);
	FYAI_TCHECK(request);
	fyai_mcp_call_destroy(request);
	mt_run(t, 100);
	mt_free(t);
	return 0;
}

/* ---- resources and skills -------------------------------------------------- */

struct res_route {
	char *big;
};

static bool res_serve(struct mt *t, const struct mt_req *r,
		      struct fyai_http_answer *a)
{
	struct res_route *res = t->route_data;
	size_t n;
	int len;

	if (!strcmp(r->rpc, "resources/list"))
		return mt_result(t, r, a, "{\"resources\":[{\"uri\":\"res://a\"}],"
				 "\"nextCursor\":\"c2\"}");
	if (!strcmp(r->rpc, "resources/templates/list"))
		return mt_result(t, r, a, "{\"resourceTemplates\":[]}");
	if (!strcmp(r->rpc, "resources/read")) {
		if (!strcmp(fy_get(r->params, "uri", ""), "res://big")) {
			n = 70000;

			res->big = malloc(n + 200);
			FYAI_TCHECK(res->big);
			len = sprintf(res->big, "{\"jsonrpc\":\"2.0\",\"id\":%lld,"
				      "\"result\":{\"x\":\"", r->id);
			memset(res->big + len, 'z', n);
			strcpy(res->big + len + n, "\"}}");
			a->status = 200;
			a->body = res->big;
			return true;
		}
		return mt_result(t, r, a,
				 "{\"contents\":[{\"text\":\"hello\"}]}");
	}
	if (!strcmp(r->rpc, "skills/list")) {
		if (!strcmp(fy_get(r->params, "cursor", ""), "s2"))
			return mt_result(t, r, a,
					 "{\"skills\":[{\"name\":\"two\"}]}");
		return mt_result(t, r, a, "{\"skills\":[{\"name\":\"one\"}],"
				 "\"nextCursor\":\"s2\"}");
	}
	if (!strcmp(r->rpc, "skills/get"))
		return mt_result(t, r, a, "{\"body\":\"the skill\"}");
	return false;
}

static struct fyai_mcp_call_request *resource(struct mt *t, const char *args)
{
	return fyai_mcp_resource_submit(&t->mcp, mt_yaml(t, args), NULL, NULL);
}

int mcp_call_resources(void)
{
	struct mt *t = start();
	struct res_route res = { 0 };
	const char *out;
	bool ok = false;

	t->route = res_serve;
	t->route_data = &res;
	t->capabilities = "{\"tools\":{},\"resources\":{}}";
	FYAI_TCHECK(!mt_connect(t));
	FYAI_TCHECK(fyai_mcp_has_resources(&t->mcp));

	out = mt_finish(t, resource(t, "{server: web, operation: list}"), &ok);
	FYAI_TCHECK(ok && strstr(out, "res://a") && strstr(out, "c2"));
	out = mt_finish(t, resource(t,
			"{server: web, operation: list, cursor: c2}"), &ok);
	FYAI_TCHECK(strstr(mt_nth(t, "resources/list", 1)->body,
			   "\"cursor\":\"c2\""));
	out = mt_finish(t, resource(t, "{server: web, operation: templates}"),
			&ok);
	FYAI_TCHECK(ok && strstr(out, "resourceTemplates"));
	out = mt_finish(t, resource(t,
			"{server: web, operation: read, uri: \"res://a\"}"), &ok);
	FYAI_TCHECK(ok && strstr(out, "hello"));
	/* The modern era names the target of a read in a header. */
	FYAI_TCHECK(mt_header(mt_nth(t, "resources/read", 0),
			      "Mcp-Name: res://a"));

	out = mt_finish(t, resource(t,
			"{server: web, operation: read, uri: \"res://big\"}"),
			&ok);
	FYAI_TCHECK(!ok && strstr(out, "exceeds 64 KiB"));

	FYAI_TCHECK(!resource(t, "{server: none, operation: list}"));
	FYAI_TCHECK(!resource(t, "{server: web, operation: write}"));
	FYAI_TCHECK(!resource(t, "{server: web, operation: read}"));
	/* This server has no skills. */
	FYAI_TCHECK(!fyai_mcp_request_submit(&t->mcp, "web", "skills/get",
			fy_map_empty, 0, NULL, NULL));
	FYAI_TCHECK(!fy_len(fyai_mcp_skill_servers(&t->mcp, t->gb)));
	mt_free(t);
	free(res.big);

	/* A server without resources. */
	t = start();
	FYAI_TCHECK(!mt_connect(t));
	FYAI_TCHECK(!resource(t, "{server: web, operation: list}"));
	mt_free(t);
	return 0;
}

int mcp_call_skills(void)
{
	struct mt *t = start();
	struct res_route res = { 0 };
	struct fyai_mcp_call_request *request;
	const char *out;
	bool ok = false;

	t->route = res_serve;
	t->route_data = &res;
	t->capabilities = SKILLS_CAPS;
	FYAI_TCHECK(!mt_connect(t));
	FYAI_TCHECK(mt_count(t, "skills/list") == 2);
	out = mt_json(t, fyai_mcp_skill_servers(&t->mcp, t->gb));
	FYAI_TCHECK(strstr(out, "\"server\":\"web\""));
	FYAI_TCHECK(strstr(out, "\"directory_read\":true"));
	FYAI_TCHECK(strstr(out, "one") && strstr(out, "two"));

	request = fyai_mcp_request_submit(&t->mcp, "web", "skills/get",
			mt_yaml(t, "{name: one}"), 0, NULL, NULL);
	out = mt_finish(t, request, &ok);
	FYAI_TCHECK(ok && strstr(out, "the skill"));

	/* The result is longer than the caller takes. */
	request = fyai_mcp_request_submit(&t->mcp, "web", "skills/get",
			mt_yaml(t, "{name: one}"), 8, NULL, NULL);
	out = mt_finish(t, request, &ok);
	FYAI_TCHECK(!ok && strstr(out, "response is too large"));
	FYAI_TCHECK(!fyai_mcp_request_submit(&t->mcp, "none", "skills/get",
			fy_map_empty, 0, NULL, NULL));
	mt_free(t);

	/* `skills: false` keeps a server from offering them. */
	t = mt_new();
	mt_serve(t);
	t->capabilities = SKILLS_CAPS;
	t->servers = mt_yaml(t, "{web: {endpoint: \"$URL\", skills: false}}");
	FYAI_TCHECK(!mt_connect(t));
	FYAI_TCHECK(mt_count(t, "skills/list") == 0);
	FYAI_TCHECK(!fy_len(fyai_mcp_skill_servers(&t->mcp, t->gb)));
	mt_free(t);
	return 0;
}

/* ---- a call of a server that is not ready ---------------------------------- */

struct gate_route {
	bool hold_list;
	bool keep_holding;	/* hold each retry too */
	int fail_status;
};

static bool gate_serve(struct mt *t, const struct mt_req *r,
		       struct fyai_http_answer *a)
{
	struct gate_route *g = t->route_data;

	if (strcmp(r->rpc, "tools/list"))
		return false;
	if (g->fail_status)
		return mt_status_answer(t, a, g->fail_status, NULL, "no");
	if (!g->hold_list)
		return false;
	g->hold_list = g->keep_holding;
	a->hold = true;
	mt_result(t, r, a, "{\"tools\":[{\"name\":\"echo\","
		  "\"inputSchema\":{\"type\":\"object\"}}]}");
	return true;
}

static void start_servers(struct mt *t)
{
	mt_client(t);
	FYAI_TCHECK(!fyai_mcp_start(&t->mcp));
	FYAI_TCHECK(!fyai_mcp_settled(&t->mcp));
}

int mcp_call_waiting(void)
{
	struct mt *t = start();
	struct gate_route g = { .hold_list = true };
	struct fyai_mcp_call_request *request;
	struct fyai_mcp_call_request *second;
	const char *out;
	bool ok = false;

	t->route = gate_serve;
	t->route_data = &g;
	start_servers(t);
	request = mt_submit(t, "mcp__web__echo", NULL);
	second = mt_submit(t, "mcp__web__echo", NULL);
	FYAI_TCHECK(request && second);
	MT_WAIT(t, t->web.nheld == 1);
	mt_run(t, 120);
	FYAI_TCHECK(!fyai_mcp_call_done(request));
	FYAI_TCHECK(mt_count(t, "tools/call") == 0);
	/* A parked call is cancelled without a request. */
	fyai_mcp_call_cancel(second);
	out = mt_finish(t, second, &ok);
	FYAI_TCHECK(!ok && strstr(out, "interrupted"));
	fyai_http_mock_release(&t->web);
	out = mt_finish(t, request, &ok);
	FYAI_TCHECK(ok && strstr(out, "done"));
	FYAI_TCHECK(mt_count(t, "tools/call") == 1);
	mt_free(t);
	return 0;
}

int mcp_call_waiting_fails(void)
{
	struct mt *t = start();
	struct gate_route g = { .fail_status = 400 };
	const char *out;
	bool ok = true;

	t->route = gate_serve;
	t->route_data = &g;
	start_servers(t);
	out = mt_call(t, "mcp__web__echo", NULL, &ok);
	FYAI_TCHECK(!ok && strstr(out, "'web' is unavailable"));
	FYAI_TCHECK(!strcmp(mt_state(t, "web"), "failed"));
	/* A failed server serves no resources or requests. */
	FYAI_TCHECK(!resource(t, "{server: web, operation: list}"));
	mt_free(t);
	return 0;
}

int mcp_call_waiting_times_out(void)
{
	struct mt *t = mt_new();
	struct gate_route g = { .hold_list = true, .keep_holding = true };
	const char *out;
	bool ok = true;

	mt_serve(t);
	t->servers = mt_yaml(t, "{web: {endpoint: \"$URL\", timeout: 1}}");
	t->route = gate_serve;
	t->route_data = &g;
	start_servers(t);
	out = mt_call(t, "mcp__web__echo", NULL, &ok);
	FYAI_TCHECK(!ok && strstr(out, "did not become ready"));
	mt_free(t);
	return 0;
}

/* ---- cancel ---------------------------------------------------------------- */

static bool hold_call(struct mt *t, const struct mt_req *r,
		      struct fyai_http_answer *a)
{
	if (strcmp(r->rpc, "tools/call"))
		return false;
	a->hold = true;
	mt_result(t, r, a, "{\"content\":[]}");
	return true;
}

static void cancel_check(struct mt *t, unsigned int notes)
{
	struct fyai_mcp_call_request *request;
	const char *out;
	bool ok = true;

	t->route = hold_call;
	FYAI_TCHECK(!mt_connect(t));
	request = mt_submit(t, "mcp__web__echo", NULL);
	FYAI_TCHECK(request);
	MT_WAIT(t, t->web.nheld == 1);
	fyai_mcp_call_cancel(request);
	fyai_mcp_call_cancel(request);
	out = mt_finish(t, request, &ok);
	FYAI_TCHECK(!ok && strstr(out, "interrupted"));
	/* The server sees the connection dropped. */
	MT_WAIT(t, t->web.dropped == 1);
	if (notes)
		MT_WAIT(t, mt_count(t, "notifications/cancelled") == notes);
	else
		mt_run(t, 100);
	FYAI_TCHECK(mt_count(t, "notifications/cancelled") == notes);
}

int mcp_call_cancel_test(void)
{
	struct mt *t = start();

	cancel_check(t, 0);
	mt_free(t);
	return 0;
}

/* The legacy era is told of a cancelled request. */
int mcp_call_cancel_legacy(void)
{
	struct mt *t = start();

	t->legacy = true;
	cancel_check(t, 1);
	mt_free(t);
	return 0;
}

/* ---- a session that the server forgot -------------------------------------- */

struct lost_route {
	unsigned int calls, inits;
	const char *version;
};

static bool lost_serve(struct mt *t, const struct mt_req *r,
		       struct fyai_http_answer *a)
{
	struct lost_route *l = t->route_data;
	char result[160];

	if (!strcmp(r->rpc, "tools/call") && !l->calls++)
		return mt_status_answer(t, a, 404, NULL, "gone");
	if (!strcmp(r->rpc, "initialize") && l->inits++ && l->version) {
		snprintf(result, sizeof(result),
			 "{\"protocolVersion\":\"%s\",\"capabilities\":{}}",
			 l->version);
		return mt_result(t, r, a, result);
	}
	return false;
}

int mcp_call_recover_session(void)
{
	struct mt *t = start();
	struct lost_route l = { 0 };
	const struct mt_seen *s;
	const char *out;
	bool ok = false;

	t->legacy = true;
	t->route = lost_serve;
	t->route_data = &l;
	FYAI_TCHECK(!mt_connect(t));
	out = mt_call(t, "mcp__web__echo", NULL, &ok);
	FYAI_TCHECK(ok && strstr(out, "done"));
	FYAI_TCHECK(mt_count(t, "initialize") == 2);
	FYAI_TCHECK(mt_count(t, "notifications/initialized") == 2);
	FYAI_TCHECK(mt_count(t, "tools/call") == 2);
	/* The new session starts without the old id. */
	s = mt_nth(t, "initialize", 1);
	FYAI_TCHECK(!mt_header(s, "Mcp-Session-Id: S1"));
	FYAI_TCHECK(mt_header(mt_nth(t, "tools/call", 1), "Mcp-Session-Id: S1"));
	mt_free(t);
	return 0;
}

int mcp_call_recover_refused(void)
{
	struct mt *t = start();
	struct lost_route l = { .version = "1999-01-01" };
	const char *out;
	bool ok = true;

	t->legacy = true;
	t->route = lost_serve;
	t->route_data = &l;
	FYAI_TCHECK(!mt_connect(t));
	out = mt_call(t, "mcp__web__echo", NULL, &ok);
	FYAI_TCHECK(!ok && strstr(out, "tool error"));
	FYAI_TCHECK(mt_count(t, "tools/call") == 1);
	FYAI_TCHECK(mt_count(t, "notifications/initialized") == 1);
	mt_free(t);
	return 0;
}

/* ---- input requests (MRTR) ------------------------------------------------- */

#define INPUTS \
	"{\"resultType\":\"input_required\",\"requestState\":\"st-1\"," \
	"\"inputRequests\":{" \
	"\"r\":{\"method\":\"roots/list\"}," \
	"\"f\":{\"method\":\"elicitation/create\",\"params\":{" \
	"\"message\":\"Who\",\"requestedSchema\":{\"type\":\"object\"," \
	"\"properties\":{\"name\":{\"type\":\"string\"}}}}}," \
	"\"x\":{\"method\":\"sampling/createMessage\"}}}"

struct input_route {
	const char *first;		/* the answer of the first calls */
	unsigned int times;		/* how many calls get it */
	unsigned int calls;
};

static bool input_serve(struct mt *t, const struct mt_req *r,
			struct fyai_http_answer *a)
{
	struct input_route *in = t->route_data;

	if (strcmp(r->rpc, "tools/call") || in->calls++ >= in->times)
		return false;
	return mt_result(t, r, a, in->first);
}

int mcp_call_input_test(void)
{
	struct mt *t = mt_new();
	struct input_route in = { .first = INPUTS, .times = 1 };
	struct fyai_mcp_call_request *request;
	const unsigned int sel[] = { 0 };
	const char *const other[] = { "Ada" };
	const char *body, *out;
	char real[PATH_MAX], root[PATH_MAX + 64];
	bool ok = false;

	mt_serve(t);
	/* The root is sent as its real path: /private/tmp on macOS. */
	FYAI_TCHECK(realpath("/tmp", real));
	fyai_test_path(root, sizeof(root),
		       "\"uri\":\"file://%s\",\"name\":\"tmp\"", real);
	/* A root that does not exist is left out. */
	t->servers = mt_yaml(t, "{web: {endpoint: \"$URL\", "
			     "roots: [/tmp, /nonexistent-root]}}");
	t->route = input_serve;
	t->route_data = &in;
	FYAI_TCHECK(!mt_connect(t));
	request = mt_submit(t, "mcp__web__echo", NULL);
	MT_WAIT(t, mt_pending_asks(t) == 1);
	FYAI_TCHECK(!strcmp(t->asks[0].from, "web"));
	FYAI_TCHECK(strstr(t->asks[0].questions,
			   "MCP server web asks: Who"));
	mt_run(t, 50);
	FYAI_TCHECK(mt_count(t, "tools/call") == 1);
	mt_answer(t, sel, other, 1);
	out = mt_finish(t, request, &ok);
	FYAI_TCHECK(ok && strstr(out, "done"));
	FYAI_TCHECK(mt_count(t, "tools/call") == 2);
	body = mt_nth(t, "tools/call", 1)->body;
	FYAI_TCHECK(strstr(body, "\"requestState\":\"st-1\""));
	FYAI_TCHECK(strstr(body, "\"inputResponses\""));
	FYAI_TCHECK(strstr(body, root));
	FYAI_TCHECK(!strstr(body, "nonexistent"));
	FYAI_TCHECK(strstr(body, "\"action\":\"accept\""));
	FYAI_TCHECK(strstr(body, "\"name\":\"Ada\""));
	FYAI_TCHECK(strstr(body, "-32601"));
	/* The answers go to the same call: a new id. */
	FYAI_TCHECK(strcmp(body, mt_nth(t, "tools/call", 0)->body));
	mt_free(t);

	/* A host that can ask nobody declines at once. */
	t = start();
	in.calls = 0;
	t->route = input_serve;
	t->route_data = &in;
	t->ask_refuse = true;
	FYAI_TCHECK(!mt_connect(t));
	out = mt_call(t, "mcp__web__echo", NULL, &ok);
	FYAI_TCHECK(ok);
	body = mt_nth(t, "tools/call", 1)->body;
	FYAI_TCHECK(strstr(body, "\"action\":\"decline\""));
	/* With no roots configured, the directory of the process is one. */
	FYAI_TCHECK(strstr(body, "\"uri\":\"file:///"));
	mt_free(t);
	return 0;
}

int mcp_call_input_limits(void)
{
	struct mt *t = start();
	struct input_route in = {
		.first = "{\"resultType\":\"input_required\"}", .times = 100,
	};
	const char *out;
	bool ok = true;

	t->route = input_serve;
	t->route_data = &in;
	t->mrtr_rounds = 2;
	FYAI_TCHECK(!mt_connect(t));
	out = mt_call(t, "mcp__web__echo", NULL, &ok);
	FYAI_TCHECK(!ok && strstr(out, "without inputRequests"));

	in.first = "{\"resultType\":\"input_required\",\"inputRequests\":"
		"{\"r\":{\"method\":\"roots/list\"}}}";
	in.calls = 0;
	ok = true;
	out = mt_call(t, "mcp__web__echo", NULL, &ok);
	FYAI_TCHECK(!ok && strstr(out, "too many times"));
	/* The first call, and one for each of the two rounds. */
	FYAI_TCHECK(in.calls == 3);
	mt_free(t);
	return 0;
}

int mcp_call_input_cancel(void)
{
	struct mt *t = start();
	struct input_route in = { .first = INPUTS, .times = 100 };
	struct fyai_mcp_call_request *request;
	const char *out;
	bool ok = true;

	t->route = input_serve;
	t->route_data = &in;
	FYAI_TCHECK(!mt_connect(t));
	request = mt_submit(t, "mcp__web__echo", NULL);
	MT_WAIT(t, mt_pending_asks(t) == 1);
	fyai_mcp_call_cancel(request);
	/* The form is taken back and nothing is sent. */
	FYAI_TCHECK(t->asks_closed == 1 && !mt_pending_asks(t));
	out = mt_finish(t, request, &ok);
	FYAI_TCHECK(!ok && strstr(out, "interrupted"));
	FYAI_TCHECK(mt_count(t, "tools/call") == 1);

	/* Destroying the request takes its forms back too. */
	request = mt_submit(t, "mcp__web__echo", NULL);
	MT_WAIT(t, mt_pending_asks(t) == 1);
	fyai_mcp_call_destroy(request);
	FYAI_TCHECK(t->asks_closed == 2 && !mt_pending_asks(t));
	mt_free(t);
	return 0;
}

/* The legacy -32042: pages that the user must open, then one retry. */
struct url_route {
	unsigned int calls, times;
};

static bool url_serve(struct mt *t, const struct mt_req *r,
		      struct fyai_http_answer *a)
{
	struct url_route *u = t->route_data;

	if (strcmp(r->rpc, "tools/call") || u->calls++ >= u->times)
		return false;
	return mt_error(t, r, a, -32042, "open it", "{\"elicitations\":["
		"{\"url\":\"https://example.com/pay\",\"message\":\"pay\","
		"\"elicitationId\":\"1\"},\"junk\"]}");
}

int mcp_call_url_required(void)
{
	struct mt *t = start();
	struct url_route u = { .times = 1 };
	struct fyai_mcp_call_request *request;
	const unsigned int accept[] = { 1 }, decline[] = { 2 };
	const char *out;
	bool ok = false;

	t->route = url_serve;
	t->route_data = &u;
	FYAI_TCHECK(!mt_connect(t));
	request = mt_submit(t, "mcp__web__echo", NULL);
	MT_WAIT(t, mt_pending_asks(t) == 1);
	FYAI_TCHECK(strstr(t->asks[0].questions, "https://example.com/pay"));
	FYAI_TCHECK(t->browsers == 0);
	mt_answer(t, accept, NULL, 1);
	out = mt_finish(t, request, &ok);
	FYAI_TCHECK(ok && strstr(out, "done"));
	FYAI_TCHECK(t->browsers == 1);
	FYAI_TCHECK(!strcmp(t->browser_url, "https://example.com/pay"));
	/* The retry carries no answers: the page was the answer. */
	FYAI_TCHECK(!strstr(mt_nth(t, "tools/call", 1)->body,
			    "inputResponses"));

	u.calls = 0;
	request = mt_submit(t, "mcp__web__echo", NULL);
	MT_WAIT(t, mt_pending_asks(t) == 1);
	mt_answer(t, decline, NULL, 1);
	out = mt_finish(t, request, &ok);
	FYAI_TCHECK(!ok && strstr(out, "it was declined"));
	FYAI_TCHECK(t->browsers == 1);

	/* Asked again after the retry: the call fails. */
	u.calls = 0;
	u.times = 2;
	request = mt_submit(t, "mcp__web__echo", NULL);
	MT_WAIT(t, mt_pending_asks(t) == 1);
	mt_answer(t, accept, NULL, 1);
	out = mt_finish(t, request, &ok);
	FYAI_TCHECK(!ok && strstr(out, "tool error"));
	FYAI_TCHECK(u.calls == 2 && !mt_pending_asks(t));
	mt_free(t);
	return 0;
}

/* ---- tasks ----------------------------------------------------------------- */

struct task_route {
	const char *const *polls;	/* the answers to tasks/get */
	unsigned int npolls, poll;
	const char *poll_ms;
	bool hold_get;
};

static bool task_serve(struct mt *t, const struct mt_req *r,
		       struct fyai_http_answer *a)
{
	struct task_route *task = t->route_data;
	char result[200];
	const char *answer;

	if (!strcmp(r->rpc, "tools/call")) {
		snprintf(result, sizeof(result),
			 "{\"resultType\":\"task\",\"taskId\":\"T1\","
			 "\"pollIntervalMs\":%s}", task->poll_ms);
		return mt_result(t, r, a, result);
	}
	if (!strcmp(r->rpc, "tasks/get")) {
		answer = task->polls[task->poll < task->npolls ?
			task->poll : task->npolls - 1];

		task->poll++;
		mt_result(t, r, a, answer);
		a->hold = task->hold_get;
		return true;
	}
	if (!strcmp(r->rpc, "tasks/update") || !strcmp(r->rpc, "tasks/cancel"))
		return mt_result(t, r, a, "{}");
	if (!strcmp(r->rpc, "subscriptions/listen")) {
		a->status = 200;
		a->headers = MT_SSE_TYPE;
		a->body = "";
		a->stream = true;
		return true;
	}
	return false;
}

static struct mt *task_start(struct task_route *task)
{
	struct mt *t = start();

	t->capabilities = TASKS_CAPS;
	t->route = task_serve;
	t->route_data = task;
	FYAI_TCHECK(!mt_connect(t));
	return t;
}

int mcp_call_task(void)
{
	const char *const polls[] = {
		"{\"status\":\"working\",\"pollIntervalMs\":10}",
		"{\"status\":\"completed\",\"result\":{\"content\":"
		"[{\"type\":\"text\",\"text\":\"task done\"}]}}",
	};
	struct task_route task = {
		.polls = polls, .npolls = 2, .poll_ms = "1",
	};
	struct mt *t = task_start(&task);
	struct fyai_mcp_call_request *request;
	const char *out;
	bool ok = false;

	out = mt_call(t, "mcp__web__echo", NULL, &ok);
	FYAI_TCHECK(ok && !strcmp(out, "\"task done\""));
	FYAI_TCHECK(task.poll == 2);
	FYAI_TCHECK(mt_header(mt_nth(t, "tasks/get", 0), "Mcp-Name: T1"));
	FYAI_TCHECK(strstr(mt_nth(t, "tasks/get", 0)->body,
			   "\"taskId\":\"T1\""));
	/* A call that waits on a task listens for its status. */
	FYAI_TCHECK(mt_count(t, "subscriptions/listen") >= 1);
	FYAI_TCHECK(strstr(mt_nth(t, "subscriptions/listen", 0)->body,
			   "\"taskIds\":[\"T1\"]"));

	/* A notification of the task is a poll now, not after 30 s. */
	task.poll_ms = "30000";
	task.poll = 1;
	t->web.stream = NULL;
	request = mt_submit(t, "mcp__web__echo", NULL);
	MT_WAIT(t, t->web.stream);
	mt_run(t, 100);
	FYAI_TCHECK(!fyai_mcp_call_done(request));
	fyai_http_mock_push(&t->web, "data: {\"jsonrpc\":\"2.0\",\"method\":"
			    "\"notifications/tasks/updated\",\"params\":"
			    "{\"taskId\":\"nope\"}}\n\n");
	fyai_http_mock_push(&t->web, "data: {\"jsonrpc\":\"2.0\",\"method\":"
			    "\"notifications/tasks/updated\",\"params\":"
			    "{\"taskId\":\"T1\"}}\n\n");
	out = mt_finish(t, request, &ok);
	FYAI_TCHECK(ok && !strcmp(out, "\"task done\""));
	mt_free(t);
	return 0;
}

int mcp_call_task_ends(void)
{
	const char *const failed[] = {
		"{\"status\":\"failed\",\"error\":{\"message\":\"boom\"}}",
	};
	const char *const cancelled[] = {
		"{\"status\":\"cancelled\",\"statusMessage\":\"by someone\"}",
	};
	struct task_route task = {
		.polls = failed, .npolls = 1, .poll_ms = "50",
	};
	struct mt *t = task_start(&task);
	const char *out;
	bool ok = true;

	out = mt_call(t, "mcp__web__echo", NULL, &ok);
	FYAI_TCHECK(!ok && strstr(out, "the task failed: boom"));
	task.polls = cancelled;
	task.poll = 0;
	ok = true;
	out = mt_call(t, "mcp__web__echo", NULL, &ok);
	FYAI_TCHECK(!ok && strstr(out, "the task cancelled: by someone"));
	mt_free(t);
	return 0;
}

int mcp_call_task_input(void)
{
	const char *const polls[] = {
		"{\"status\":\"input_required\",\"inputRequests\":{"
		"\"r\":{\"method\":\"roots/list\"}}}",
		"{\"status\":\"completed\",\"result\":{\"content\":"
		"[{\"type\":\"text\",\"text\":\"after input\"}]}}",
	};
	struct task_route task = {
		.polls = polls, .npolls = 2, .poll_ms = "50",
	};
	struct mt *t = task_start(&task);
	const struct mt_seen *s;
	const char *out;
	bool ok = false;

	out = mt_call(t, "mcp__web__echo", NULL, &ok);
	FYAI_TCHECK(ok && !strcmp(out, "\"after input\""));
	s = mt_nth(t, "tasks/update", 0);
	FYAI_TCHECK(s && strstr(s->body, "\"taskId\":\"T1\""));
	FYAI_TCHECK(strstr(s->body, "\"inputResponses\":{\"r\":{\"roots\""));
	FYAI_TCHECK(mt_count(t, "tools/call") == 1);
	mt_free(t);
	return 0;
}

int mcp_call_task_cancel(void)
{
	const char *const working[] = { "{\"status\":\"working\"}" };
	const char *const inputs[] = {
		"{\"status\":\"input_required\",\"inputRequests\":{"
		"\"f\":{\"method\":\"elicitation/create\",\"params\":{"
		"\"message\":\"m\",\"requestedSchema\":{\"type\":\"object\","
		"\"properties\":{\"a\":{\"type\":\"string\"}}}}}}}",
	};
	struct task_route task = {
		.polls = working, .npolls = 1, .poll_ms = "30000",
	};
	struct mt *t = task_start(&task);
	struct fyai_mcp_call_request *request;
	const char *out;
	bool ok = true;

	/* While the next poll waits. */
	request = mt_submit(t, "mcp__web__echo", NULL);
	MT_WAIT(t, mt_count(t, "subscriptions/listen") == 1);
	fyai_mcp_call_cancel(request);
	FYAI_TCHECK(fyai_mcp_call_done(request));
	out = mt_finish(t, request, &ok);
	FYAI_TCHECK(!ok && strstr(out, "interrupted"));
	MT_WAIT(t, mt_count(t, "tasks/cancel") == 1);
	FYAI_TCHECK(mt_count(t, "tasks/get") == 0);

	/* While a poll is out. */
	task.poll_ms = "50";
	task.hold_get = true;
	request = mt_submit(t, "mcp__web__echo", NULL);
	MT_WAIT(t, t->web.nheld == 1);
	fyai_mcp_call_cancel(request);
	out = mt_finish(t, request, &ok);
	FYAI_TCHECK(!ok && strstr(out, "interrupted"));
	MT_WAIT(t, mt_count(t, "tasks/cancel") == 2);

	/* While the user is asked for the task. */
	task.hold_get = false;
	task.polls = inputs;
	request = mt_submit(t, "mcp__web__echo", NULL);
	MT_WAIT(t, mt_pending_asks(t) == 1);
	fyai_mcp_call_cancel(request);
	FYAI_TCHECK(!mt_pending_asks(t) && t->asks_closed == 1);
	out = mt_finish(t, request, &ok);
	FYAI_TCHECK(!ok && strstr(out, "interrupted"));
	MT_WAIT(t, mt_count(t, "tasks/cancel") == 3);
	FYAI_TCHECK(mt_count(t, "tasks/update") == 0);

	/* A destroyed request leaves no timer. */
	task.polls = working;
	task.poll_ms = "30000";
	request = mt_submit(t, "mcp__web__echo", NULL);
	MT_WAIT(t, mt_count(t, "tools/call") == 4);
	mt_run(t, 100);
	fyai_mcp_call_destroy(request);
	mt_free(t);
	return 0;
}

/* A task that fyai did not ask for is refused. */
int mcp_call_task_refused(void)
{
	struct mt *t = start();
	struct task_route task = { .poll_ms = "50" };
	const char *out;
	bool ok = true;

	t->route = task_serve;
	t->route_data = &task;
	FYAI_TCHECK(!mt_connect(t));
	out = mt_call(t, "mcp__web__echo", NULL, &ok);
	FYAI_TCHECK(!ok && strstr(out, "did not ask for"));
	FYAI_TCHECK(mt_count(t, "tasks/get") == 0);
	mt_free(t);

	/* Nor one of a server that declares tasks, when they are off. */
	t = mt_new();
	mt_serve(t);
	t->capabilities = TASKS_CAPS;
	t->servers = mt_yaml(t, "{web: {endpoint: \"$URL\", tasks: false}}");
	t->route = task_serve;
	t->route_data = &task;
	FYAI_TCHECK(!mt_connect(t));
	ok = true;
	out = mt_call(t, "mcp__web__echo", NULL, &ok);
	FYAI_TCHECK(!ok && strstr(out, "did not ask for"));
	mt_free(t);
	return 0;
}
