/*
 * fyai_mcp_ask_test.c - what a server asks of the host
 *
 * The server sends its requests on the event stream that answers a tool
 * call, and ends the call when it has the answers.
 *
 * Copyright (c) 2026 Pantelis Antoniou
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fyai_mcp_harness.h"
#include "fyai_test_registry.h"

FYAI_TEST_ENTRY(mcp_ask, serve, mcp_ask_serve)
FYAI_TEST_ENTRY(mcp_ask, form, mcp_ask_form)
FYAI_TEST_ENTRY(mcp_ask, form_types, mcp_ask_form_types)
FYAI_TEST_ENTRY(mcp_ask, form_refused, mcp_ask_form_refused)
FYAI_TEST_ENTRY(mcp_ask, batch, mcp_ask_batch)
FYAI_TEST_ENTRY(mcp_ask, url, mcp_ask_url)
FYAI_TEST_ENTRY(mcp_ask, url_addresses, mcp_ask_url_addresses)
FYAI_TEST_ENTRY(mcp_ask, declared, mcp_ask_declared)

struct ask_route {
	char events[4096];		/* what the server sends */
	unsigned int expect;		/* the answers that end the call */
	unsigned int got;
	char replies[4096];		/* one answer to a line */
	long long call_id;
	bool open;			/* the stream of the call is up */
};

static void finish_stream(struct mt *t, struct ask_route *q)
{
	char event[256];

	snprintf(event, sizeof(event), "data: {\"jsonrpc\":\"2.0\",\"id\":%lld,"
		 "\"result\":{\"content\":[{\"type\":\"text\","
		 "\"text\":\"done\"}]}}\n\n", q->call_id);
	fyai_http_mock_push(&t->web, event);
	fyai_http_mock_end(&t->web);
	q->open = false;
}

static bool ask_serve(struct mt *t, const struct mt_req *r,
		      struct fyai_http_answer *a)
{
	struct ask_route *q = t->route_data;
	size_t len;

	if (!strcmp(r->rpc, "tools/call")) {
		q->call_id = r->id;
		q->got = 0;
		q->replies[0] = '\0';
		q->open = true;
		a->status = 200;
		a->headers = MT_SSE_TYPE;
		a->body = q->events;
		a->stream = true;
		return true;
	}
	/* An answer to a request of the server has no method. */
	if (*r->rpc || !*r->http->body ||
	    (!strstr(t->log[t->nlog - 1].body, "\"result\"") &&
	     !strstr(t->log[t->nlog - 1].body, "\"error\"")))
		return false;
	len = strlen(q->replies);
	snprintf(q->replies + len, sizeof(q->replies) - len, "%s\n",
		 t->log[t->nlog - 1].body);
	q->got++;
	a->status = 202;
	return true;
}

static struct mt *start(struct ask_route *q)
{
	struct mt *t = mt_new();

	mt_serve(t);
	t->legacy = true;
	t->route = ask_serve;
	t->route_data = q;
	t->servers = mt_yaml(t, "{web: {endpoint: \"$URL\"}}");
	return t;
}

/* The server is to send these messages, each one a JSON object. */
static void events(struct ask_route *q, unsigned int expect,
		   const char *const *messages, size_t n)
{
	size_t i, len = 0;

	q->expect = expect;
	/* Of the call that comes, not of the one before. */
	q->got = 0;
	q->events[0] = '\0';
	for (i = 0; i < n; i++) {
		len += snprintf(q->events + len, sizeof(q->events) - len,
				"data: %s\n\n", messages[i]);
		FYAI_TCHECK(len < sizeof(q->events));
	}
}

static void elicit(struct ask_route *q, const char *params)
{
	char msg[2048];
	const char *const one[] = { msg };

	snprintf(msg, sizeof(msg), "{\"jsonrpc\":\"2.0\",\"id\":99,"
		 "\"method\":\"elicitation/create\",\"params\":%s}", params);
	events(q, 1, one, 1);
}

static struct fyai_mcp_call_request *call(struct mt *t)
{
	struct fyai_mcp_call_request *request;

	request = mt_submit(t, "mcp__web__echo", NULL);
	FYAI_TCHECK(request);
	return request;
}

/* End the call when the answers of the server's requests are in. */
static void end(struct mt *t, struct ask_route *q,
		struct fyai_mcp_call_request *request)
{
	const char *out;
	bool ok = false;

	MT_WAIT(t, q->got == q->expect);
	finish_stream(t, q);
	out = mt_finish(t, request, &ok);
	FYAI_TCHECK(ok && strstr(out, "done"));
}

/* ---- the unasked requests and notifications -------------------------------- */

int mcp_ask_serve(void)
{
	struct ask_route q = { 0 };
	struct mt *t = start(&q);
	const char *const messages[] = {
		"{\"jsonrpc\":\"2.0\",\"method\":\"notifications/progress\","
		"\"params\":{\"progress\":1,\"total\":3,"
		"\"message\":\"working\"}}",
		"{\"jsonrpc\":\"2.0\",\"method\":\"notifications/whatever\"}",
		"{\"jsonrpc\":\"2.0\",\"method\":"
		"\"notifications/tools/list_changed\"}",
		"{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"ping\"}",
		"{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"roots/list\"}",
		"{\"jsonrpc\":\"2.0\",\"id\":3,"
		"\"method\":\"sampling/createMessage\"}",
	};

	t->logging = true;
	FYAI_TCHECK(!mt_connect(t));
	events(&q, 3, messages, sizeof(messages) / sizeof(messages[0]));
	end(t, &q, call(t));
	FYAI_TCHECK(strstr(q.replies, "\"id\":1,\"result\":{}"));
	FYAI_TCHECK(strstr(q.replies, "\"roots\":[{\"uri\":\"file:///"));
	FYAI_TCHECK(strstr(q.replies, "\"code\":-32601"));
	FYAI_TCHECK(strstr(t->logged, "\"progress\""));
	FYAI_TCHECK(strstr(t->logged, "\"working\""));
	/* The list was asked again after list_changed. */
	MT_WAIT(t, mt_count(t, "tools/list") == 2);
	mt_free(t);
	return 0;
}

/* ---- forms ----------------------------------------------------------------- */

#define FORM \
	"{\"message\":\"Who\",\"requestedSchema\":{\"type\":\"object\"," \
	"\"required\":[\"name\"],\"properties\":{" \
	"\"name\":{\"type\":\"string\",\"title\":\"Name\"," \
	"\"description\":\"Your name\"}}}}"

int mcp_ask_form(void)
{
	struct ask_route q = { 0 };
	struct mt *t = start(&q);
	struct fyai_mcp_call_request *request;
	const unsigned int sel[] = { 0 }, unset[] = { 2 }, cancel[] = { 1 };
	const char *const other[] = { "Ada" };

	FYAI_TCHECK(!mt_connect(t));

	elicit(&q, FORM);
	request = call(t);
	MT_WAIT(t, mt_pending_asks(t) == 1);
	FYAI_TCHECK(strstr(t->asks[0].questions, "MCP server web asks: Who"));
	FYAI_TCHECK(strstr(t->asks[0].questions, "Name: Your name"));
	mt_answer(t, sel, other, 1);
	end(t, &q, request);
	FYAI_TCHECK(strstr(q.replies, "\"id\":99"));
	FYAI_TCHECK(strstr(q.replies, "\"action\":\"accept\",\"content\":"
				      "{\"name\":\"Ada\"}"));

	/* Nobody answers: decline. */
	elicit(&q, FORM);
	request = call(t);
	MT_WAIT(t, mt_pending_asks(t) == 1);
	mt_answer_none(t);
	end(t, &q, request);
	FYAI_TCHECK(strstr(q.replies, "\"action\":\"decline\""));

	/* A required value that is left out is not sent. */
	elicit(&q, FORM);
	request = call(t);
	MT_WAIT(t, mt_pending_asks(t) == 1);
	mt_answer(t, unset, NULL, 1);
	end(t, &q, request);
	FYAI_TCHECK(strstr(q.replies, "\"action\":\"decline\""));

	/* The first option of a free field cancels the form. */
	elicit(&q, FORM);
	request = call(t);
	MT_WAIT(t, mt_pending_asks(t) == 1);
	mt_answer(t, cancel, NULL, 1);
	end(t, &q, request);
	FYAI_TCHECK(strstr(q.replies, "\"action\":\"cancel\""));
	mt_free(t);
	return 0;
}

#define TYPES \
	"{\"message\":\"m\",\"requestedSchema\":{\"type\":\"object\"," \
	"\"properties\":{" \
	"\"a_rather_long_name\":{\"type\":\"string\"," \
	"\"enum\":[\"x\",\"y\"]}," \
	"\"pick\":{\"type\":\"string\",\"oneOf\":[" \
	"{\"const\":\"p1\",\"title\":\"First\"},{\"const\":\"p2\"}]}," \
	"\"flag\":{\"type\":\"boolean\"}," \
	"\"ratio\":{\"type\":\"number\"}," \
	"\"count\":{\"type\":\"integer\",\"default\":7}," \
	"\"mixed\":{\"type\":\"string\",\"enum\":[1,2]}," \
	"\"lone\":{\"type\":\"string\",\"oneOf\":[{\"const\":3}]}}}}"

/* The options and values of each kind of property. */
int mcp_ask_form_types(void)
{
	struct ask_route q = { 0 };
	struct mt *t = start(&q);
	struct fyai_mcp_call_request *request;
	const unsigned int first[] = { 2, 2, 0, 0, 1, 2, 2 };
	const char *const text1[7] = { NULL, NULL, "yes", "2.5", NULL };
	const unsigned int second[] = { 1, 1, 0, 2, 0, 2, 2 };
	const char *const text2[7] = { NULL, NULL, "No", NULL, "42" };
	const unsigned int bad[] = { 1, 1, 0, 0, 0, 2, 2 };
	const char *bad_text[7] = { NULL };
	const char *qs;

	FYAI_TCHECK(!mt_connect(t));
	elicit(&q, TYPES);
	request = call(t);
	MT_WAIT(t, mt_pending_asks(t) == 1);
	qs = t->asks[0].questions;
	/* A long name is cut to fit the header. */
	FYAI_TCHECK(strstr(qs, "\"header\":\"a_rather_lon\""));
	FYAI_TCHECK(strstr(qs, "\"label\":\"First\""));
	FYAI_TCHECK(strstr(qs, "\"label\":\"p2\""));
	FYAI_TCHECK(strstr(qs, "Use the default value"));
	FYAI_TCHECK(strstr(qs, "Leave it unset"));
	/* y, p2, yes, 2.5, the default, two unset. */
	mt_answer(t, first, text1, 7);
	end(t, &q, request);
	FYAI_TCHECK(strstr(q.replies, "\"a_rather_long_name\":\"y\""));
	FYAI_TCHECK(strstr(q.replies, "\"pick\":\"p2\""));
	FYAI_TCHECK(strstr(q.replies, "\"flag\":true"));
	FYAI_TCHECK(strstr(q.replies, "\"ratio\":2.5"));
	FYAI_TCHECK(strstr(q.replies, "\"count\":7"));
	FYAI_TCHECK(!strstr(q.replies, "mixed"));

	/* x, p1, no, unset, 42. */
	elicit(&q, TYPES);
	request = call(t);
	MT_WAIT(t, mt_pending_asks(t) == 1);
	mt_answer(t, second, text2, 7);
	end(t, &q, request);
	FYAI_TCHECK(strstr(q.replies, "\"a_rather_long_name\":\"x\""));
	FYAI_TCHECK(strstr(q.replies, "\"pick\":\"p1\""));
	FYAI_TCHECK(strstr(q.replies, "\"flag\":false"));
	FYAI_TCHECK(strstr(q.replies, "\"count\":42"));
	FYAI_TCHECK(!strstr(q.replies, "ratio"));

	/* Text that does not fit its type declines the form. */
	bad_text[2] = "perhaps";
	elicit(&q, TYPES);
	request = call(t);
	MT_WAIT(t, mt_pending_asks(t) == 1);
	mt_answer(t, bad, bad_text, 7);
	end(t, &q, request);
	FYAI_TCHECK(strstr(q.replies, "\"action\":\"decline\""));

	bad_text[2] = NULL;
	bad_text[3] = "much";
	elicit(&q, TYPES);
	request = call(t);
	MT_WAIT(t, mt_pending_asks(t) == 1);
	mt_answer(t, bad, bad_text, 7);
	end(t, &q, request);
	FYAI_TCHECK(strstr(q.replies, "\"action\":\"decline\""));

	bad_text[3] = NULL;
	bad_text[4] = "99999999999999999999999999";
	elicit(&q, TYPES);
	request = call(t);
	MT_WAIT(t, mt_pending_asks(t) == 1);
	mt_answer(t, bad, bad_text, 7);
	end(t, &q, request);
	FYAI_TCHECK(strstr(q.replies, "\"action\":\"decline\""));
	mt_free(t);
	return 0;
}

/* A form that is declined at once, without a question. */
static void declined(struct mt *t, struct ask_route *q, const char *params)
{
	unsigned int asked = t->asked;

	elicit(q, params);
	end(t, q, call(t));
	FYAI_TCHECK(strstr(q->replies, "\"result\":{\"action\":\"decline\"}"));
	FYAI_TCHECK(t->asked == asked && !mt_pending_asks(t));
}

int mcp_ask_form_refused(void)
{
	struct ask_route q = { 0 };
	struct mt *t = start(&q);

	FYAI_TCHECK(!mt_connect(t));
	declined(t, &q, "{\"mode\":\"telepathy\"}");
	declined(t, &q, "{\"message\":\"m\",\"requestedSchema\":"
		 "{\"type\":\"object\",\"properties\":{\"a\":"
		 "{\"type\":\"array\"}}}}");
	declined(t, &q, "{\"message\":\"m\"}");
	t->ask_refuse = true;
	declined(t, &q, FORM);
	declined(t, &q, "{\"mode\":\"url\",\"url\":\"https://example.com/\"}");
	t->ask_refuse = false;
	/* A delegated agent does not let a server ask. */
	t->may_ask = false;
	declined(t, &q, FORM);
	declined(t, &q, "{\"mode\":\"url\",\"url\":\"https://example.com/\"}");
	mt_free(t);
	return 0;
}

/* The values that the invocation gave answer without a question. */
int mcp_ask_batch(void)
{
	struct ask_route q = { 0 };
	struct mt *t = start(&q);
	const char *const two = "{\"message\":\"m\",\"requestedSchema\":"
		"{\"type\":\"object\",\"properties\":{"
		"\"a\":{\"type\":\"string\"},\"b\":{\"type\":\"integer\"}}}}";

	FYAI_TCHECK(!mt_connect(t));
	t->batch = true;
	t->nbatch = 2;
	t->batch_text[0] = "one";
	t->batch_text[1] = "2";
	elicit(&q, two);
	end(t, &q, call(t));
	FYAI_TCHECK(strstr(q.replies, "\"content\":{\"a\":\"one\",\"b\":2}"));
	FYAI_TCHECK(t->batch_answers == 2 && t->asked == 0);
	FYAI_TCHECK(strstr(t->notice, "MCP server web asks: b"));

	/* Too few values: decline. */
	t->batch_next = 0;
	t->nbatch = 1;
	elicit(&q, two);
	end(t, &q, call(t));
	FYAI_TCHECK(strstr(q.replies, "\"action\":\"decline\""));

	/* A value of the wrong type: decline. */
	t->batch_next = 0;
	t->nbatch = 2;
	t->batch_text[1] = "two";
	elicit(&q, two);
	end(t, &q, call(t));
	FYAI_TCHECK(strstr(q.replies, "\"action\":\"decline\""));

	/* A page: the value is the consent, and no page is opened. */
	t->batch_next = 0;
	t->nbatch = 1;
	t->batch_text[0] = NULL;
	t->batch_selected[0] = 1;
	elicit(&q, "{\"mode\":\"url\",\"url\":\"https://example.com/x\"}");
	end(t, &q, call(t));
	FYAI_TCHECK(strstr(q.replies, "\"action\":\"accept\""));
	FYAI_TCHECK(t->browsers == 0 && t->asked == 0);
	FYAI_TCHECK(strstr(t->notice, "asks you to open https://example.com/x"));

	t->batch_next = 0;
	t->batch_selected[0] = 4;
	elicit(&q, "{\"mode\":\"url\",\"url\":\"https://example.com/x\"}");
	end(t, &q, call(t));
	FYAI_TCHECK(strstr(q.replies, "\"action\":\"cancel\""));

	/* A value that cannot be kept declines. */
	t->batch_fail = true;
	elicit(&q, "{\"mode\":\"url\",\"url\":\"https://example.com/x\"}");
	end(t, &q, call(t));
	FYAI_TCHECK(strstr(q.replies, "\"action\":\"decline\""));
	elicit(&q, two);
	end(t, &q, call(t));
	FYAI_TCHECK(strstr(q.replies, "\"action\":\"decline\""));
	mt_free(t);
	return 0;
}

/* ---- pages ----------------------------------------------------------------- */

int mcp_ask_url(void)
{
	struct ask_route q = { 0 };
	struct mt *t = start(&q);
	struct fyai_mcp_call_request *request;
	const unsigned int open[] = { 1 }, no[] = { 2 }, none[] = { 0 };
	const char *const page =
		"{\"mode\":\"url\",\"url\":\"https://example.com/p\","
		"\"message\":\"Sign here\"}";

	FYAI_TCHECK(!mt_connect(t));
	elicit(&q, page);
	request = call(t);
	MT_WAIT(t, mt_pending_asks(t) == 1);
	FYAI_TCHECK(strstr(t->asks[0].questions, "https://example.com/p"));
	FYAI_TCHECK(strstr(t->asks[0].questions, "Sign here"));
	FYAI_TCHECK(t->browsers == 0);
	mt_answer(t, open, NULL, 1);
	end(t, &q, request);
	FYAI_TCHECK(strstr(q.replies, "\"action\":\"accept\""));
	FYAI_TCHECK(t->browsers == 1 &&
		    !strcmp(t->browser_url, "https://example.com/p"));

	elicit(&q, page);
	request = call(t);
	MT_WAIT(t, mt_pending_asks(t) == 1);
	mt_answer(t, no, NULL, 1);
	end(t, &q, request);
	FYAI_TCHECK(strstr(q.replies, "\"action\":\"decline\""));

	elicit(&q, page);
	request = call(t);
	MT_WAIT(t, mt_pending_asks(t) == 1);
	mt_answer(t, none, NULL, 1);
	end(t, &q, request);
	FYAI_TCHECK(strstr(q.replies, "\"action\":\"cancel\""));

	elicit(&q, page);
	request = call(t);
	MT_WAIT(t, mt_pending_asks(t) == 1);
	mt_answer_none(t);
	end(t, &q, request);
	FYAI_TCHECK(strstr(q.replies, "\"action\":\"cancel\""));
	FYAI_TCHECK(t->browsers == 1);
	mt_free(t);
	return 0;
}

/* Only https, or http to this host, is offered to the user. */
int mcp_ask_url_addresses(void)
{
	const struct {
		const char *url;
		bool allowed;
	} cases[] = {
		{ "http://127.0.0.1/a", true },
		{ "http://127.0.0.1:8080/a", true },
		{ "http://localhost?x", true },
		{ "http://[::1]:5", true },
		{ "https://host.example/", true },
		{ "http://example.com/", false },
		{ "http://localhost.example.com/", false },
		{ "http://127.0.0.1:8x/", false },
		{ "http://127.0.0.10/", false },
		{ "https://user@example.com/", false },
		{ "https:///nohost", false },
		{ "ftp://localhost/", false },
		{ "javascript:alert(1)", false },
		{ "", false },
	};
	struct ask_route q = { 0 };
	struct mt *t = start(&q);
	struct fyai_mcp_call_request *request;
	const unsigned int no[] = { 2 };
	char params[256];
	size_t i;

	FYAI_TCHECK(!mt_connect(t));
	for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		snprintf(params, sizeof(params),
			 "{\"mode\":\"url\",\"url\":\"%s\"}", cases[i].url);
		if (!cases[i].allowed) {
			declined(t, &q, params);
			continue;
		}
		elicit(&q, params);
		request = call(t);
		MT_WAIT(t, mt_pending_asks(t) == 1);
		mt_answer(t, no, NULL, 1);
		end(t, &q, request);
		/* The log of the requests has a bound. */
		t->nlog = 0;
	}
	mt_free(t);
	return 0;
}

/* elicitation is declared only when a user can answer. */
int mcp_ask_declared(void)
{
	struct mt *t = mt_new();

	mt_serve(t);
	t->servers = mt_yaml(t, "{web: {endpoint: \"$URL\"}}");
	FYAI_TCHECK(!mt_connect(t));
	FYAI_TCHECK(strstr(mt_nth(t, "tools/list", 0)->body,
			   "\"elicitation\":{\"form\":{},\"url\":{}}"));
	FYAI_TCHECK(strstr(mt_nth(t, "tools/list", 0)->body, "\"roots\":{}"));
	mt_free(t);

	t = mt_new();
	mt_serve(t);
	t->can_elicit = false;
	t->servers = mt_yaml(t, "{web: {endpoint: \"$URL\"}}");
	FYAI_TCHECK(!mt_connect(t));
	FYAI_TCHECK(!strstr(mt_nth(t, "tools/list", 0)->body, "elicitation"));
	FYAI_TCHECK(strstr(mt_nth(t, "tools/list", 0)->body, "\"roots\":{}"));
	mt_free(t);
	return 0;
}
