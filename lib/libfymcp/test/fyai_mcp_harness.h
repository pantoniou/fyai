/*
 * fyai_mcp_harness.h - a scripted host and MCP server for the client tests
 *
 * The client runs against the mock HTTP server of libfynet, or against a
 * /bin/sh server over stdio. The host of the client records what it is asked
 * and answers from the settings of the test.
 *
 * Copyright (c) 2026 Pantelis Antoniou
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_MCP_HARNESS_H
#define FYAI_MCP_HARNESS_H

#include <stdbool.h>
#include <stddef.h>
#include <curl/curl.h>
#include <openssl/evp.h>

#include <libfyaml.h>
#include <libfyaml/libfyaml-generic.h>

#include "fyai_curl.h"
#include "fyai_event.h"
#include "fyai_http_mock.h"
#include "fyai_loop.h"
#include "fyai_mcp.h"
#include "fyai_mcp_host_ops.h"
#include "fyai_test.h"
#include "fyai_transient.h"
#include "libfydiag.h"

#define MT_BOUND_MS 15000
#define MT_LOG_MAX 160
#define MT_RECORD_MAX 4
#define MT_ASK_MAX 4

#define MT_SSE_TYPE "Content-Type: text/event-stream\r\n"
#define MT_JSON_TYPE "Content-Type: application/json\r\n"

/* A request that the server got. */
struct mt_seen {
	char method[8];
	char target[256];
	char rpc[64];			/* the JSON-RPC method, or "" */
	char body[2048];
	char headers[1024];
};

/* A request as the route of a test sees it. */
struct mt_req {
	const struct fyai_http_seen *http;
	const char *rpc;		/* "" for none */
	fy_generic frame;		/* the parsed body, or invalid */
	fy_generic params;
	long long id;			/* 0 for a notification */
	bool notification;
};

struct mt;

/* Answer @r into @a and return true, or false for the default server. */
typedef bool (*mt_route_fn)(struct mt *t, const struct mt_req *r,
			    struct fyai_http_answer *a);

struct mt_record {
	char name[96];
	char *json;
};

struct mt_ask {
	fyai_ask_done_fn done;
	void *user;
	char *questions;
	char *from;
};

/* The refresh that the client asked the host for. */
struct mt_refresh {
	struct fyai_mcp_oauth_refresh *handle;
	fyai_mcp_oauth_done_fn done;
	void *userdata;
	char server[64];
	char issuer[128];
	char token_endpoint[128];
	char client_id[96];
	char client_secret[96];
	char store_secret[96];
	char refresh_token[96];
	char access_token[96];
	char scopes[256];
	enum fyai_mcp_oauth_client_auth auth;
	bool has_client_key;
	bool has_dpop_key;
	bool dpop_token;
	unsigned int submits, cancels, destroys, aborts;
};

struct mt {
	/* the client and what it stands on */
	struct fyai_diag *diag;
	struct fyai_loop *loop;
	struct fyai_curl_pump *pump;
	struct fy_allocator *work_allocator;
	struct fy_generic_builder *gb;
	struct fyai_transient transient;
	struct fyai_mcp mcp;
	struct fyai_mcp_host host;
	struct fyai_mcp_feed_ops feed;
	struct fyai_http_mock web;

	/* the options */
	fy_generic servers;
	const char *protocol;
	const char *protocol_version;
	const char *endpoint;		/* the one server without @servers */
	const char *auth_token;
	int timeout;
	int probe_timeout;
	int mrtr_rounds;
	bool logging;
	fy_generic controller;

	/* the server */
	mt_route_fn route;
	void *route_data;
	bool legacy;			/* knows initialize only */
	const char *capabilities;	/* JSON; NULL: tools */
	const char *tools;		/* JSON array; NULL: echo */
	const char *instructions;
	const char *call_result;	/* JSON of tools/call; NULL: done */
	struct mt_seen *log;
	size_t nlog;
	char answer[16384];
	char headers[1024];

	/* the host */
	bool can_elicit;
	bool may_ask;
	bool batch;
	bool ask_refuse;
	bool batch_fail;
	bool image;			/* the host makes parts of images */
	const char *batch_text[FYAI_ASK_FORM_MAX];
	unsigned int batch_selected[FYAI_ASK_FORM_MAX];
	size_t nbatch, batch_next;
	unsigned int asked, asks_closed, replies_freed;
	unsigned int batch_answers;
	char notice[512];
	struct mt_ask asks[MT_ASK_MAX];
	char browser_url[1024];
	unsigned int browsers;
	char auth_url[2048];
	unsigned int auth_urls;
	bool auto_redirect;		/* the browser answers at once */
	const char *redirect_query;	/* NULL: code and state */
	long redirect_status;
	CURL *redirect_curl;
	struct fyai_curl_transfer *redirect_xfer;
	struct mt_record records[MT_RECORD_MAX];
	unsigned int saves, loads, deletes;
	int save_busy;			/* saves that answer "locked" */
	int save_fail;
	int delete_rc;
	int child_fail;			/* exit status of child_prepare */
	unsigned int published, applies, rows_shown, holds;
	char rows[2048];
	char logged[4096];
	EVP_PKEY *key;			/* of the secret "KEY" */
	struct mt_refresh refresh;
};

/* A new state with the defaults: a modern server and a host that can ask. */
struct mt *mt_new(void);
/* Start the mock server. */
void mt_serve(struct mt *t);
/* The YAML flow text @text, with each "$URL" replaced by the server. */
fy_generic mt_yaml(struct mt *t, const char *text);
/* Make the client of @t and connect to t->servers. */
int mt_connect(struct mt *t);
/* Make the client without a connection. */
void mt_client(struct mt *t);
void mt_free(struct mt *t);

struct fyai_event_loop *mt_loop(struct mt *t);
/* One turn of the loop; fails the test past @end. */
void mt_step(struct mt *t, fyai_event_ms_t end);
/* Run the loop for @ms. */
void mt_run(struct mt *t, int ms);

#define MT_WAIT(t, cond)						\
	do {								\
		fyai_event_ms_t mt_end = fyai_event_now_ms() +		\
					 MT_BOUND_MS;			\
		while (!(cond))						\
			mt_step((t), mt_end);				\
	} while (0)

/* The JSON of @v, kept in the builder of the test. */
const char *mt_json(struct mt *t, fy_generic v);
/* The status row of server @name, or invalid. */
fy_generic mt_status(struct mt *t, const char *name);
const char *mt_state(struct mt *t, const char *name);
const char *mt_error_text(struct mt *t, const char *name);

struct fyai_mcp_call_request *mt_submit(struct mt *t, const char *tool,
					const char *args);
/* Wait for @request, destroy it and return the JSON of its result. */
const char *mt_finish(struct mt *t, struct fyai_mcp_call_request *request,
		      bool *okp);
/* mt_submit() and mt_finish(). */
const char *mt_call(struct mt *t, const char *tool, const char *args,
		    bool *okp);

/* The requests whose JSON-RPC method is @rpc. */
unsigned int mt_count(const struct mt *t, const char *rpc);
/* The @n-th request (from 0) of method @rpc, or NULL. */
const struct mt_seen *mt_nth(const struct mt *t, const char *rpc,
			     unsigned int n);
/* The requests whose target holds @part. */
unsigned int mt_targets(const struct mt *t, const char *part);
const struct mt_seen *mt_target(const struct mt *t, const char *part,
				unsigned int n);
/* Whether the headers of @s have the line "NAME: VALUE". */
bool mt_header(const struct mt_seen *s, const char *line);

/* A JSON-RPC result or error as the answer of @r. */
bool mt_result(struct mt *t, const struct mt_req *r,
	       struct fyai_http_answer *a, const char *result);
bool mt_error(struct mt *t, const struct mt_req *r, struct fyai_http_answer *a,
	      long long code, const char *message, const char *data);
/* A status with a body and headers. */
bool mt_status_answer(struct mt *t, struct fyai_http_answer *a, int status,
		      const char *headers, const char *body);

/* Answer the oldest pending question with the given choices. */
void mt_answer(struct mt *t, const unsigned int *selected,
	       const char *const *other, size_t n);
/* Nobody answers the oldest pending question. */
void mt_answer_none(struct mt *t);
size_t mt_pending_asks(const struct mt *t);

/* The browser goes back to the client with @query, or code and state. */
void mt_redirect(struct mt *t, const char *query);
/* The query parameter @name of the authorization URL, decoded. */
bool mt_auth_param(struct mt *t, const char *name, char *out, size_t size);

/* The answer of the pending refresh. */
void mt_refresh_answer(struct mt *t, enum fyai_mcp_oauth_outcome outcome,
		       const char *access, const char *refresh,
		       time_t expires_at, const char *message);

/* The record of the store named after server @name, or NULL. */
const char *mt_record(struct mt *t, const char *name);
void mt_record_set(struct mt *t, const char *name, const char *json);

#endif
