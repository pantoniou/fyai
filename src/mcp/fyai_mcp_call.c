/*
 * fyai_mcp_call.c - tool calls, resource requests and tasks
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#define FYAI_MODULE FYAIEM_TOOLS

#include "fyai_mcp_priv.h"

#define MCP_OAUTH_STEPUPS_MAX	2
/* Poll interval while a call is parked waiting for its server to settle. */
#define FYAI_MCP_CALL_WAIT_TICK_MS 50

static int
fyai_mcp_call_submit_phase(struct fyai_mcp_call_request *request);
static void mcp_task_untrack(struct fyai_mcp_call_request *request);
static void fyai_mcp_call_req_done(struct jsonrpc_request *req, void *userdata);

/* The component that this request stands on. */
static inline struct fyai_mcp *fyai_mcp_call_request_owner(const struct fyai_mcp_call_request *o)
{
	return o->owner;
}

static bool
fyai_mcp_call_state_final(enum fyai_mcp_call_state state)
{
	return state == FYAIMCS_COMPLETED ||
	       state == FYAIMCS_CANCELLED ||
	       state == FYAIMCS_FAILED;
}

static struct fyai_mcp_ctx *
mcp_find_tool_server(struct fyai_mcp *mc, const char *name,
		     const char **tool_namep)
{
	struct fyai_mcp_ctx *mcp;
	const char *server_name;
	const char *sep;
	size_t server_len;

	server_name = name + sizeof(MCP_PREFIX) - 1;
	sep = strstr(server_name, "__");
	if (!sep)
		return NULL;
	server_len = (size_t)(sep - server_name);
	for (mcp = mc->conns; mcp; mcp = mcp->next)
		if (strlen(mcp->name) == server_len &&
		    !strncmp(mcp->name, server_name, server_len))
			break;
	if (mcp && tool_namep)
		*tool_namep = sep + 2;
	return mcp;
}

/* True when a content item is meant for the user only (audience). */
static bool mcp_item_user_only(fy_generic item)
{
	fy_generic aud = fy_get(fy_get(item, "annotations", fy_map_empty),
				"audience", fy_invalid), a;

	if (!fy_is_sequence(aud) || !fy_len(aud))
		return false;
	fy_foreach(a, aud)
		if (!strcmp(fy_castp(&a, ""), "assistant"))
			return false;
	return true;
}

/* The outputSchema of tool @name of @mcp, or invalid. */
static fy_generic mcp_tool_output_schema(struct fyai_mcp_ctx *mcp,
					 const char *name)
{
	fy_generic tool;

	if (!fy_is_sequence(mcp->tools_raw))
		return fy_invalid;
	fy_foreach(tool, mcp->tools_raw)
		if (!strcmp(fy_get(tool, "name", ""), name))
			return fy_get(tool, "outputSchema", fy_invalid);
	return fy_invalid;
}

/*
 * The text of a content item for the model, or NULL for none. Images, audio
 * and binary resources are not stored yet: the model gets a note of what
 * they are.
 */
static const char *mcp_item_text(struct fy_generic_builder *gb, fy_generic item)
{
	const char *type = fy_get(item, "type", ""), *mime, *uri;
	struct fyai_buf b = { 0 };
	const char *text, *out = NULL;

	if (!strcmp(type, "text"))
		return fy_get(item, "text", "");
	mime = fy_get(item, "mimeType", "");
	if (!strcmp(type, "image") || !strcmp(type, "audio"))
		return fy_gb_intern_string(gb, fy_sprintfa("[%s %s, %lld bytes, not shown]", type, mime,
				   (long long)fyai_base64_decoded_size(fy_get(item, "data", ""))));
	if (!strcmp(type, "resource_link"))
		return fy_gb_intern_string(gb, fy_sprintfa("[resource link: %s name=\"%s\" mime=\"%s\"]",
				   fy_get(item, "uri", ""),
				   fy_get(item, "name", ""),
				   fy_get(item, "mimeType", "")));
	if (!strcmp(type, "resource")) {
		item = fy_get(item, "resource", fy_map_empty);
		uri = fy_get(item, "uri", "");
		if (fy_is_valid(fy_get(item, "text", fy_invalid))) {
			text = fy_get(item, "text", "");
			if (!fyai_buf_appendf(&b, "<resource uri=\"%s\">",
					      uri) &&
			    !mcp_append_data_text(&b, text, strlen(text)) &&
			    !fyai_buf_append(&b, "</resource>"))
				out = fy_gb_intern_string(gb, b.data);
			free(b.data);
			return out;
		}
		return fy_gb_intern_string(gb, fy_sprintfa("[resource %s, %s, %lld bytes, not shown]",
				   uri, fy_get(item, "mimeType", ""),
				   (long long)fyai_base64_decoded_size(fy_get(item, "blob", ""))));
	}
	return NULL;
}

/*
 * An image item as parts for the model: its words and the image, which a
 * grammar carries in the way it has. fy_invalid when the model reads no
 * images, or the item is not a supported image or is too large: the note of
 * mcp_item_text() stands then.
 */
static fy_generic mcp_item_image(struct fyai_mcp *mc, fy_generic item)
{
	struct fy_generic_builder *gb = mc->transient->gb;
	struct fyai_media_image image = { 0 };
	fy_generic part, parts = fy_invalid;
	unsigned char *bytes = NULL;
	char label[32], *text = NULL;
	size_t len = 0;
	const char *data = fy_get(item, "data", "");
	int rc;

	if (strcmp(fy_get(item, "type", ""), "image") ||
	    !mc->cfg->image_input_supported || !*data)
		goto out;
	bytes = fyai_base64_decode(data, &len);
	if (!bytes)
		goto out;
	if (mc->cfg->media_max_bytes > 0 &&
	    len > (size_t)mc->cfg->media_max_bytes)
		goto out;
	rc = fyai_media_image_bytes(NULL, gb, bytes, len,
				    fy_get(item, "mimeType", (const char *)NULL),
				    "mcp", &image);
	if (rc)
		goto out;
	part = fyai_media_image_part(gb, &image);
	if (!fy_is_valid(part))
		goto out;
	fyai_size_label(label, sizeof(label), (long long)image.bytes);
	rc = asprintf(&text, "image: %s %ux%u, %s (%llu bytes)",
		      fyai_media_type_name(image.type), image.width,
		      image.height, label, (unsigned long long)image.bytes);
	if (rc < 0) {
		text = NULL;
		goto out;
	}
	parts = fy_sequence(gb, fy_mapping(gb, "type", FYAI_MEDIA_PART_TEXT,
					   "text", text), part);
out:
	fyai_media_image_release(&image);
	free(text);
	free(bytes);
	return parts;
}

/*
 * The output of a tools/call for the model. @failp is set when the result
 * breaks the outputSchema of its tool: the output is then the problems.
 */
static fy_generic
mcp_tool_output(struct fyai_mcp *mc, struct fyai_mcp_ctx *mcp,
		const char *tool, fy_generic result, bool *failp)
{
	struct fy_generic_builder *gb = mc->transient->gb;
	fy_generic content, item, output = fy_seq_empty;
	fy_generic structured, schema, report, image, part, old, t;
	const char *text;
	char *problems;
	bool parts = false;

	content = fy_get(result, "content", fy_seq_empty);
	structured = fy_get(result, "structuredContent", fy_invalid);
	schema = mcp_tool_output_schema(mcp, tool);
	if (fy_is_valid(structured) && fy_is_valid(schema)) {
		report = fyai_schema_validate(gb, schema, structured);
		if (!fyai_schema_valid(report)) {
			problems = fyai_schema_report_string(report);
			*failp = true;
			text = fy_sprintfa("tool error: MCP server '%s' sent a "
					   "result that breaks the output schema "
					   "of '%s': %s", mcp->name, tool,
					   problems ? problems : "invalid");
			free(problems);
			return fy_value(gb, text);
		}
	}
	fy_foreach(item, content) {
		if (mcp_item_user_only(item))
			continue;
		image = mcp_item_image(mc, item);
		if (fy_is_valid(image)) {
			/* From the first image on, the output is parts. */
			if (!parts) {
				old = output;
				output = fy_seq_empty;
				fy_foreach(t, old)
					output = fy_append(gb, output,
						fy_mapping(gb, "type",
							   FYAI_MEDIA_PART_TEXT,
							   "text", t));
				parts = true;
			}
			fy_foreach(part, image)
				output = fy_append(gb, output, part);
			continue;
		}
		text = mcp_item_text(gb, item);
		if (text && *text)
			output = fy_append(gb, output, parts ?
				fy_mapping(gb, "type", FYAI_MEDIA_PART_TEXT,
					   "text", text) : fy_value(gb, text));
	}
	if (!fy_len(output) && fy_is_valid(structured)) {
		text = emit_json_string(gb, structured);
		if (text)
			return fy_value(gb, text);
	}
	if (fy_len(output) == 1 && !parts)
		return fy_get(output, 0);
	if (fy_len(output))
		return output;
	return fy_gb_internalize(gb, result);
}

static void
fyai_mcp_call_finish(struct fyai_mcp_call_request *request,
		     enum fyai_mcp_call_state state,
		     fy_generic result, bool ok)
{
	request->state = state;
	request->result = result;
	request->result_ok = ok;
	mcp_task_untrack(request);
	if (state == FYAIMCS_COMPLETED && ok && request->event_id)
		mcp_event_answered(request->owner, request->mcp->name,
				   request->event_id);
	if (request->complete)
		request->complete(request, request->userdata);
}

/* All answers are in: send the request again, with a new id. */
static void mcp_call_input_resume(struct fyai_mcp_call_request *request)
{
	struct fyai_mcp *mc = fyai_mcp_call_request_owner(request);
	fy_generic key, answer;

	if (request->url_retry == MCP_URL_ASKING) {
		/* Every page must be accepted; the call has no answers. */
		fy_foreach_key_value(key, answer, request->input_responses)
			if (strcmp(fy_get(answer, "action", ""), "accept")) {
				fyai_mcp_call_finish(request, FYAIMCS_FAILED,
					fy_value(mc->transient->gb,
						 "tool error: MCP server needs "
						 "a page opened, and it was "
						 "declined"), false);
				return;
			}
		request->input_responses = fy_invalid;
		request->url_retry = MCP_URL_SENT;
	}

	if (request->task_id) {
		/* The answers of a task go by tasks/update, then it is polled. */
		request->state = FYAIMCS_TASK_UPDATE;
	} else {
		request->state = FYAIMCS_PRIMARY;
		request->id = jsonrpc_conn_next_id(request->mcp->conn);
	}
	if (fyai_mcp_call_submit_phase(request))
		fyai_mcp_call_finish(request, FYAIMCS_FAILED,
			fy_value(mc->transient->gb,
				 "tool error: MCP call could not be sent again"),
			false);
}

static void mcp_call_input_put(struct fyai_mcp_call_request *request,
			       const char *key, fy_generic result)
{
	struct fyai_mcp *mc = fyai_mcp_call_request_owner(request);
	struct fy_generic_builder *gb;

	if (!request->gb)
		request->gb = mcp_object_builder(mc);
	gb = request->gb;
	if (!gb)
		return;
	request->input_responses = fy_assoc(gb, request->input_responses,
		fy_gb_intern_string(gb, key), fy_gb_internalize(gb, result));
}

/* A form of the call was answered by the user. */
static void mcp_call_input_answer(void *data, const char *key, fy_generic result)
{
	struct fyai_mcp_call_request *request = data;

	if (request->state != FYAIMCS_INPUT)
		return;
	mcp_call_input_put(request, key, result);
	if (!--request->pending)
		mcp_call_input_resume(request);
}

/*
 * The server wants input (resultType input_required). Answer each input
 * request: roots at once, a form through the user. When all are in, the
 * call goes again (section 5.2 of doc/mcp-modern-plan.md).
 */
static void mcp_call_input(struct fyai_mcp_call_request *request,
			   fy_generic result)
{
	struct fyai_mcp *mc = fyai_mcp_call_request_owner(request);
	struct fyai_mcp_ctx *mcp = request->mcp;
	struct fy_generic_builder *gb = mc->transient->gb;
	fy_generic inputs = fy_get(result, "inputRequests", fy_invalid);
	fy_generic key, ir, answer;
	const char *k, *method, *rs;

	if (++request->rounds > mc->cfg->mcp_mrtr_rounds || !fy_is_mapping(inputs)) {
		fyai_mcp_call_finish(request, FYAIMCS_FAILED,
			fy_value(gb, request->rounds > mc->cfg->mcp_mrtr_rounds ?
				 "tool error: MCP server asked for input too "
				 "many times" :
				 "tool error: MCP server sent input_required "
				 "without inputRequests"), false);
		return;
	}
	rs = fy_get(result, "requestState", (const char *)NULL);
	free(request->request_state);
	request->request_state = rs ? strdup(rs) : NULL;
	request->input_responses = fy_map_empty;
	request->state = FYAIMCS_INPUT;
	request->pending = 1;	/* held until the loop is done */
	fy_foreach_key_value(key, ir, inputs) {
		k = fy_gb_intern_string(gb, fy_castp(&key, ""));
		method = fy_get(ir, "method", "");
		if (!strcmp(method, "roots/list")) {
			answer = fy_mapping(gb, "roots", mcp_roots(mcp, gb));
		} else if (!strcmp(method, "elicitation/create")) {
			request->pending++;
			answer = mcp_elicit_create(mcp, fy_get(ir, "params",
					fy_map_empty), fy_invalid, gb,
					mcp_call_input_answer, request, k);
			if (fy_is_invalid(answer))
				continue;
			request->pending--;
		} else {
			answer = fy_mapping(gb, "error", fy_mapping(gb,
				"code", -32601LL, "message", "not supported"));
		}
		mcp_call_input_put(request, k, answer);
	}
	if (!--request->pending)
		mcp_call_input_resume(request);
}

/*
 * The server answered with -32042 (URLElicitationRequired): its pages go to
 * the user as URL elicitations, and the call is sent again, once, when each
 * was accepted.
 */
static void mcp_call_url_elicit(struct fyai_mcp_call_request *request)
{
	struct fyai_mcp *mc = fyai_mcp_call_request_owner(request);
	struct fy_generic_builder *gb = mc->transient->gb;
	fy_generic inputs = fy_map_empty, item, asked, input;
	int n = 0;

	fy_foreach(item, request->url_elicits) {
		if (!fy_is_mapping(item))
			continue;
		asked = fy_assoc(gb, item, "mode", "url");
		input = fy_mapping(gb, "method", "elicitation/create",
				   "params", asked);
		inputs = fy_assoc(gb, inputs, fy_sprintfa("u%d", n++), input);
	}
	request->url_elicits = fy_invalid;
	request->url_retry = MCP_URL_ASKING;
	mcp_call_input(request, fy_mapping(gb, "inputRequests", inputs));
}

/* Submit the request for the current call phase. */
static int
fyai_mcp_call_submit_phase(struct fyai_mcp_call_request *request)
{
	struct fyai_mcp *mc = fyai_mcp_call_request_owner(request);
	const char *method;
	fy_generic params;
	long long id;
	bool notification = false;

	switch (request->state) {
	case FYAIMCS_PRIMARY:
		method = request->method;
		id = request->id;
		params = parse_json_string(mc->transient->gb,
					   request->params_text);
		if (fy_is_valid(params) &&
		    fy_is_mapping(request->input_responses) &&
		    request->url_retry != MCP_URL_ASKING) {
			params = fy_assoc(mc->transient->gb, params,
					  "inputResponses",
					  request->input_responses);
			if (request->request_state)
				params = fy_assoc(mc->transient->gb, params,
						  "requestState",
						  request->request_state);
		}
		/* A server may report progress against the id of a call. */
		if (fy_is_valid(params))
			params = mcp_request_params_progress(request->mcp,
				mc->transient->gb, params,
				!strcmp(method, "tools/call") ? id : -1);
		break;
	case FYAIMCS_RECOVER_INITIALIZE:
		method = "initialize";
		id = jsonrpc_conn_next_id(request->mcp->conn);
		params = fy_mapping(mc->transient->gb,
			"protocolVersion", request->mcp->protocol_version,
			"capabilities", mcp_client_capabilities(request->mcp,
						mc->transient->gb),
			"clientInfo", fy_mapping("name", "fyai",
						 "version", VERSION));
		break;
	case FYAIMCS_RECOVER_NOTIFY:
		method = "notifications/initialized";
		id = 0;
		notification = true;
		params = fy_map_empty;
		break;
	case FYAIMCS_TASK_POLL:
		method = "tasks/get";
		id = jsonrpc_conn_next_id(request->mcp->conn);
		params = mcp_request_params(request->mcp, mc->transient->gb,
			fy_mapping(mc->transient->gb, "taskId", request->task_id));
		break;
	case FYAIMCS_TASK_UPDATE:
		method = "tasks/update";
		id = jsonrpc_conn_next_id(request->mcp->conn);
		params = mcp_request_params(request->mcp, mc->transient->gb,
			fy_mapping(mc->transient->gb, "taskId", request->task_id,
				   "inputResponses", request->input_responses));
		break;
	default:
		return -1;
	}
	fyai_diag_check(mc->diag, fy_is_valid(params), err_out,
			 "MCP call parameters are invalid");
	request->req = jsonrpc_request_submit(request->mcp->conn, method,
					      params, id, notification,
					      fyai_mcp_call_req_done, request);
	fyai_diag_check(mc->diag, request->req, err_out,
			 "MCP %s could not submit %s", request->mcp->name,
			 method);
	return 0;

err_out:
	return -1;
}

static void fyai_mcp_call_wait_disarm(struct fyai_mcp_call_request *request)
{
	if (request->wait_timer) {
		fyai_event_source_remove(request->wait_timer);
		request->wait_timer = NULL;
	}
}

/*
 * Poll a parked call's target server. A terminally failed server fails the call
 * fast; a server that becomes READY admits it to the PRIMARY phase; a server
 * still connecting keeps the call parked until it settles or the budget runs
 * out. Runs off the poll timer, so completion never re-enters the submit path.
 */
static enum fyai_event_action
fyai_mcp_call_wait_tick(const struct fyai_event *ev)
{
	struct fyai_mcp_call_request *request = ev->userdata;
	struct fyai_mcp *mc = fyai_mcp_call_request_owner(request);
	char msg[160];

	if (request->state == FYAIMCS_CANCELLING) {
		fyai_mcp_call_wait_disarm(request);
		fyai_mcp_call_finish(request, FYAIMCS_CANCELLED,
			fy_value(mc->transient->gb, "tool error: interrupted"),
			false);
		return FYAIEA_CONTINUE;
	}
	/* The event loop reports binding errors after submission returns. */
	if (request->bind_error) {
		fyai_mcp_call_wait_disarm(request);
		fyai_mcp_call_finish(request, FYAIMCS_FAILED,
			fy_value(mc->transient->gb, request->bind_error),
			false);
		return FYAIEA_CONTINUE;
	}
	switch (request->mcp->state) {
	case MCP_SRV_READY:
		fyai_mcp_call_wait_disarm(request);
		request->state = FYAIMCS_PRIMARY;
		if (fyai_mcp_call_submit_phase(request))
			fyai_mcp_call_finish(request, FYAIMCS_FAILED,
				fy_value(mc->transient->gb,
					 "tool error: MCP call failed"),
				false);
		break;
	case MCP_SRV_FAILED:
		fyai_mcp_call_wait_disarm(request);
		snprintf(msg, sizeof(msg),
			 "tool error: MCP server '%s' is unavailable",
			 request->mcp->name);
		fyai_mcp_call_finish(request, FYAIMCS_FAILED,
				     fy_value(mc->transient->gb, msg), false);
		break;
	case MCP_SRV_CONNECTING:
		request->wait_remaining_ms -= FYAI_MCP_CALL_WAIT_TICK_MS;
		if (request->wait_remaining_ms <= 0) {
			fyai_mcp_call_wait_disarm(request);
			snprintf(msg, sizeof(msg), "tool error: MCP server '%s' "
				 "did not become ready", request->mcp->name);
			fyai_mcp_call_finish(request, FYAIMCS_FAILED,
					     fy_value(mc->transient->gb, msg),
					     false);
		}
		break;
	}
	return FYAIEA_CONTINUE;
}

/* Start a call when its server is ready. Poll all other server states. */
static int fyai_mcp_call_gate(struct fyai_mcp_call_request *request)
{
	struct fyai_mcp *mc = fyai_mcp_call_request_owner(request);
	struct fyai_event_loop *el;
	int rc;

	if (request->mcp->state == MCP_SRV_READY && !request->bind_error) {
		request->state = FYAIMCS_PRIMARY;
		return fyai_mcp_call_submit_phase(request);
	}
	el = fyai_loop_get(mc->loop);
	fyai_diag_check(mc->diag, el, err_out,
			 "could not acquire the application event loop");
	request->state = FYAIMCS_WAITING;
	request->wait_remaining_ms = request->mcp->timeout > 0 ?
		request->mcp->timeout * 1000 : 30000;
	rc = fyai_event_add_timer(el, 0, FYAI_MCP_CALL_WAIT_TICK_MS,
				  fyai_mcp_call_wait_tick, request,
				  &request->wait_timer);
	fyai_diag_check(mc->diag, !rc, err_out,
			 "could not park MCP call for '%s'", request->mcp->name);
	return 0;

err_out:
	return -1;
}

/*
 * One request phase completed. Advance the tool-call state machine: deliver the
 * tool output, walk the session-recovery handshake, or fail. HTTP 404 with a
 * live session triggers reinitialize-then-retry; stdio never 404s, so it only
 * ever runs the PRIMARY phase.
 */
/* The call has its result: give it to the model, or fail on isError. */
static void mcp_call_complete(struct fyai_mcp_call_request *request,
			      fy_generic result)
{
	struct fyai_mcp *mc = fyai_mcp_call_request_owner(request);
	bool result_error;
	const char *encoded;

	result_error = !request->raw_result && fy_get(result, "isError", false);
	if (!request->raw_result)
		result = mcp_tool_output(mc, request->mcp, request->tool_name,
					 result, &result_error);
	else {
		encoded = emit_json_string(mc->transient->gb, result);
		if (!encoded || strlen(encoded) > (request->raw_max ?
				request->raw_max : 65536)) {
			result_error = true;
			result = fy_value(mc->transient->gb, request->raw_max ?
				"tool error: MCP response is too large" :
				"tool error: MCP resource response exceeds "
				"64 KiB");
		}
	}
	fyai_mcp_call_finish(request, result_error ? FYAIMCS_FAILED :
			     FYAIMCS_COMPLETED, result, !result_error);
}

/* Poll the task again after @ms, between 50 ms and 30 s. */
static enum fyai_event_action mcp_task_tick(const struct fyai_event *ev)
{
	struct fyai_mcp_call_request *request = ev->userdata;
	struct fyai_mcp *mc = fyai_mcp_call_request_owner(request);

	request->task_timer = NULL;
	if (request->state != FYAIMCS_TASK)
		return FYAIEA_CONTINUE;
	request->state = FYAIMCS_TASK_POLL;
	if (fyai_mcp_call_submit_phase(request))
		fyai_mcp_call_finish(request, FYAIMCS_FAILED,
			fy_value(mc->transient->gb,
				 "tool error: the task could not be polled"),
			false);
	return FYAIEA_CONTINUE;
}

static void mcp_task_wait(struct fyai_mcp_call_request *request, long long ms)
{
	struct fyai_mcp *mc = fyai_mcp_call_request_owner(request);
	struct fyai_event_loop *el = fyai_loop_get(mc->loop);

	if (ms < 50)
		ms = 50;
	if (ms > 30000)
		ms = 30000;
	request->state = FYAIMCS_TASK;
	if (!el || fyai_event_add_timer(el, (int)ms, 0, mcp_task_tick, request,
					&request->task_timer))
		fyai_mcp_call_finish(request, FYAIMCS_FAILED,
			fy_value(mc->transient->gb,
				 "tool error: the task could not be timed"),
			false);
}

/* The listen stream is sent again with the tasks that calls wait on. */
static void mcp_listen_restart(struct fyai_mcp_ctx *mcp)
{
	mcp_listen_release(mcp);
	mcp_subscribe(mcp);
}

fy_generic mcp_task_ids(struct fyai_mcp_ctx *mcp,
			       struct fy_generic_builder *gb)
{
	struct fyai_mcp_call_request *r;
	fy_generic ids = fy_seq_empty;

	for (r = mcp->task_calls; r; r = r->task_next)
		if (r->task_id)
			ids = fy_append(gb, ids, fy_value(gb, r->task_id));
	return ids;
}

static void mcp_task_track(struct fyai_mcp_call_request *request)
{
	struct fyai_mcp_ctx *mcp = request->mcp;

	if (request->task_tracked || mcp->era != MCP_ERA_MODERN)
		return;
	request->task_tracked = true;
	request->task_next = mcp->task_calls;
	mcp->task_calls = request;
	mcp_listen_restart(mcp);
}

static void mcp_task_untrack(struct fyai_mcp_call_request *request)
{
	struct fyai_mcp_ctx *mcp = request->mcp;
	struct fyai_mcp_call_request **link;

	if (!request->task_tracked)
		return;
	for (link = &mcp->task_calls; *link; link = &(*link)->task_next)
		if (*link == request) {
			*link = request->task_next;
			break;
		}
	request->task_tracked = false;
	request->task_next = NULL;
	mcp_listen_restart(mcp);
}

/* A task of the server changed: poll it now, not at the next interval. */
void mcp_task_notified(struct fyai_mcp_ctx *mcp, const char *task_id)
{
	struct fyai_mcp_call_request *r;

	for (r = mcp->task_calls; r; r = r->task_next) {
		if (!r->task_id || strcmp(r->task_id, task_id) ||
		    r->state != FYAIMCS_TASK)
			continue;
		if (r->task_timer) {
			fyai_event_source_remove(r->task_timer);
			r->task_timer = NULL;
		}
		r->state = FYAIMCS_TASK_POLL;
		if (fyai_mcp_call_submit_phase(r))
			fyai_mcp_call_finish(r, FYAIMCS_FAILED,
				fy_value(mcp_owner(mcp)->transient->gb,
					 "tool error: the task could not be "
					 "polled"), false);
		return;
	}
}

/* The server made a task of the call: remember it and poll. */
static void mcp_task_begin(struct fyai_mcp_call_request *request,
			   fy_generic result)
{
	struct fyai_mcp *mc = fyai_mcp_call_request_owner(request);
	struct fyai_mcp_ctx *mcp = request->mcp;
	const char *id = fy_get(result, "taskId", "");

	/* No tasks/ request goes to a server without the extension. */
	if (!*id || !mcp->tasks_enabled || mcp->era != MCP_ERA_MODERN ||
	    !mcp->tasks_offered) {
		fyai_mcp_call_finish(request, FYAIMCS_FAILED,
			fy_value(mc->transient->gb,
				 "tool error: MCP server made a task that "
				 "fyai did not ask for"), false);
		return;
	}
	free(request->task_id);
	request->task_id = strdup(id);
	mcp_task_track(request);
	mcp_task_wait(request, fy_get(result, "pollIntervalMs", 1000LL));
}

/* The answer to tasks/get: act on the status of the task. */
static void mcp_task_status(struct fyai_mcp_call_request *request,
			    fy_generic result)
{
	struct fyai_mcp *mc = fyai_mcp_call_request_owner(request);
	const char *status = fy_get(result, "status", "");
	fy_generic err;

	if (!strcmp(status, "completed")) {
		mcp_call_complete(request, fy_get(result, "result", fy_map_empty));
	} else if (!strcmp(status, "input_required")) {
		mcp_call_input(request, result);
	} else if (!strcmp(status, "failed") || !strcmp(status, "cancelled")) {
		err = fy_get(result, "error", fy_invalid);
		fyai_mcp_call_finish(request, FYAIMCS_FAILED,
			fy_value(mc->transient->gb, fy_sprintfa(
				"tool error: the task %s: %s", status,
				fy_get(err, "message",
				       fy_get(result, "statusMessage", "")))),
			false);
	} else {
		mcp_task_wait(request, fy_get(result, "pollIntervalMs", 1000LL));
	}
}

static void mcp_task_cancel_done(struct jsonrpc_request *req, void *userdata)
{
	(void)userdata;
	jsonrpc_request_destroy(req);
}

/* Tell the server that the call is cancelled: cooperative. */
static void mcp_task_cancel(struct fyai_mcp_call_request *request)
{
	struct fyai_mcp *mc = fyai_mcp_call_request_owner(request);
	struct jsonrpc_request *r;
	fy_generic params;

	if (!request->task_id || !request->mcp->conn)
		return;
	params = mcp_request_params(request->mcp, mc->transient->gb,
		fy_mapping(mc->transient->gb, "taskId", request->task_id));
	r = jsonrpc_request_submit(request->mcp->conn, "tasks/cancel", params,
		jsonrpc_conn_next_id(request->mcp->conn), false,
		mcp_task_cancel_done, NULL);
	if (r)
		jsonrpc_request_quiet(r);
}

static void fyai_mcp_call_req_done(struct jsonrpc_request *req, void *userdata)
{
	struct fyai_mcp_call_request *request = userdata;
	struct fyai_mcp *mc = fyai_mcp_call_request_owner(request);
	fy_generic result = jsonrpc_request_result(req);
	bool ok = jsonrpc_request_ok(req);
	long status = jsonrpc_request_http_status(req);
	CURLcode code = jsonrpc_request_curl_code(req);
	const char *protocol;
	const char *challenge;
	const char *response_body;
	const char *tool_error;
	const char *kind;

	challenge = jsonrpc_request_response_header(req, "WWW-Authenticate");
	response_body = jsonrpc_request_response_body(req);
	free(request->stepup_scope);
	request->stepup_scope = NULL;
	if (status == 403 && challenge) {
		char *err = mcp_auth_param(challenge, "error");

		if (err && !strcmp(err, "insufficient_scope"))
			request->stepup_scope = mcp_auth_param(challenge, "scope");
		free(err);
	}
	request->url_elicits = fy_invalid;
	if (!ok && request->state == FYAIMCS_PRIMARY && request->url_retry == MCP_URL_NONE &&
	    jsonrpc_request_error_code(req) == MCP_ERR_URL_ELICITATION) {
		if (!request->gb)
			request->gb = mcp_object_builder(mc);
		if (request->gb)
			request->url_elicits = fy_gb_internalize(request->gb,
				fy_get(jsonrpc_request_error_data(req),
				       "elicitations", fy_invalid));
	}
	if (status == 401 && challenge) {
		free(request->mcp->oauth_resource_metadata);
		request->mcp->oauth_resource_metadata = mcp_auth_param(
			challenge, "resource_metadata");
		mcp_oauth_hint_set(request->mcp,
				   mcp_auth_param(challenge, "scope"));
	}
	if (!ok) {
		if (response_body && *response_body)
			mcp_set_error(request->mcp,
				      "%s failed (HTTP %ld): %.512s",
				      request->method, status, response_body);
		else if (status || code != CURLE_OK)
			mcp_set_error(request->mcp,
				      "%s failed: %s (HTTP %ld)",
				      request->method, curl_easy_strerror(code),
				      status);
		else
			mcp_set_error(request->mcp,
				      "%s failed: %s transport error",
				      request->method,
				      mcp_transport_name(request->mcp->transport));
	}
	/* The answer goes with the request: copy what is read after it. */
	result = fy_gb_internalize(mc->transient->gb, result);
	jsonrpc_request_destroy(req);
	request->req = NULL;

	if (request->state == FYAIMCS_CANCELLING) {
		fyai_mcp_call_finish(request, FYAIMCS_CANCELLED,
			fy_value(mc->transient->gb, "tool error: interrupted"),
			false);
		return;
	}
	if (!ok && fy_is_sequence(request->url_elicits) &&
	    fy_len(request->url_elicits)) {
		mcp_call_url_elicit(request);
		return;
	}
	if (ok) {
		switch (request->state) {
		case FYAIMCS_PRIMARY:
			kind = fy_get(result, "resultType", "complete");
			if (!strcmp(kind, "input_required")) {
				mcp_call_input(request, result);
				return;
			}
			if (!strcmp(kind, "task")) {
				mcp_task_begin(request, result);
				return;
			}
			if (strcmp(kind, "complete")) {
				fyai_mcp_call_finish(request, FYAIMCS_FAILED,
					fy_value(mc->transient->gb,
						 fy_sprintfa("tool error: MCP server "
							     "answered with the result "
							     "type '%s', which fyai does "
							     "not handle", kind)),
					false);
				return;
			}
			mcp_call_complete(request, result);
			return;
		case FYAIMCS_TASK_POLL:
			mcp_task_status(request, result);
			return;
		case FYAIMCS_TASK_UPDATE:
			mcp_task_wait(request, 0);
			return;
		case FYAIMCS_RECOVER_INITIALIZE:
			protocol = fy_get(result, "protocolVersion", "");
			if (!fy_str_empty(protocol) && !mcp_legacy_version_supported(protocol)) {
				fyai_error(fyai_mcp_state_ctx(mc),
					   "MCP server '%s' answered with the "
					   "unsupported protocol version '%s'",
					   request->mcp->name, protocol);
				goto failed;
			}
			if (!fy_str_empty(protocol)) {
				protocol = fy_gb_intern_string(mc->cfg->gb,
							       protocol);
				if (!protocol)
					goto failed;
				request->mcp->protocol_version = protocol;
			}
			request->state = FYAIMCS_RECOVER_NOTIFY;
			if (!fyai_mcp_call_submit_phase(request))
				return;
			goto failed;
		case FYAIMCS_RECOVER_NOTIFY:
			request->state = FYAIMCS_PRIMARY;
			if (!fyai_mcp_call_submit_phase(request))
				return;
			goto failed;
		default:
			goto failed;
		}
	}
	if (request->state == FYAIMCS_PRIMARY && status == 401 &&
	    request->mcp->auth_mode == MCP_AUTH_OAUTH &&
	    !request->auth_retry_done) {
		request->auth_retry_done = true;
		fyai_diag_reset(mc->diag);
		request->mcp->oauth_force_refresh = true;
		if (request->mcp->oauth_refresh_timer) {
			fyai_event_source_remove(
				request->mcp->oauth_refresh_timer);
			request->mcp->oauth_refresh_timer = NULL;
		}
		mcp_oauth_refresh_release(request->mcp);
		if (!request->mcp->startup) {
			code = mcp_oauth_recovery_begin(request->mcp);
			if (code)
				goto failed;
		}
		if (!fyai_mcp_call_gate(request))
			return;
	}
	if (request->state == FYAIMCS_PRIMARY && status == 403 &&
	    request->mcp->auth_mode == MCP_AUTH_OAUTH && request->stepup_scope &&
	    request->stepups < MCP_OAUTH_STEPUPS_MAX) {
		if (request->mcp->oauth_allow_browser && !request->mcp->startup) {
			/* Ask for the scopes that we had and the ones it names. */
			mcp_oauth_hint_union(request->mcp, request->stepup_scope);
			request->stepups++;
			fyai_diag_reset(mc->diag);
			request->mcp->oauth_force_login = true;
			mcp_oauth_refresh_release(request->mcp);
			code = mcp_oauth_recovery_begin(request->mcp);
			if (code)
				goto failed;
			if (!fyai_mcp_call_gate(request))
				return;
		} else {
			mcp_set_error(request->mcp, "%s needs scope %s: run "
				      "/mcp login %s", request->mcp->name,
				      request->stepup_scope, request->mcp->name);
			goto failed;
		}
	}
	if (request->state == FYAIMCS_PRIMARY && status == 404 &&
	    request->mcp->session_id) {
		request->mcp->session_id = NULL;
		request->state = FYAIMCS_RECOVER_INITIALIZE;
		if (!fyai_mcp_call_submit_phase(request))
			return;
	}
	if (request->mcp->transport == MCP_TRANSPORT_HTTP)
		fyai_diag_type(mc->diag, FYAIET_ERROR, "MCP %s failed: %s",
			   request->mcp->name,
			   request->mcp->last_error ?
			   request->mcp->last_error : "unknown error");
failed:
	tool_error = request->mcp->last_error ?
		fy_sprintfa("tool error: %s", request->mcp->last_error) :
		"tool error: MCP call failed";
	fyai_mcp_call_finish(request, FYAIMCS_FAILED,
		fy_value(mc->transient->gb, tool_error),
		false);
}

struct fyai_mcp_call_request *
fyai_mcp_call_submit(struct fyai_mcp *mc, const char *name,
		     fy_generic args, fyai_mcp_call_complete_fn complete,
		     void *userdata)
{
	struct fyai_mcp_call_request *request;
	struct fyai_mcp_ctx *mcp;
	fy_generic params, bound;
	const char *params_text;
	const char *tool_name;
	const char *event_id = NULL;
	char *bind_error = NULL;
	int rc;

	tool_name = NULL;
	mcp = mcp_find_tool_server(mc, name, &tool_name);
	if (!mcp)
		return NULL;
	if (fyai_mcp_deferred(mc) && !fyai_mcp_tool_active(mc, name))
		return NULL;
	if (mcp_action_bound(mcp, tool_name)) {
		bound = mcp_action_args(mcp, mc->transient->gb, tool_name,
					args, &event_id, &bind_error);
		if (fy_is_valid(bound))
			args = bound;
	}
	params = fy_mapping(mc->transient->gb,
			    "name", tool_name, "arguments", args);
	params_text = emit_json_string(mc->transient->gb, params);
	fyai_diag_check(mc->diag, params_text, err_out,
			 "could not encode MCP call parameters");
	request = calloc(1, sizeof(*request));
	fyai_diag_check(mc->diag, request, err_out, "out of memory");
	request->owner = mc;
	request->mcp = mcp;
	request->complete = complete;
	request->userdata = userdata;
	request->tool_name = strdup(tool_name);
	request->method = "tools/call";
	request->params_text = strdup(params_text);
	request->id = jsonrpc_conn_next_id(mcp->conn);
	request->result = fy_invalid;
	request->input_responses = fy_invalid;
	request->url_elicits = fy_invalid;
	request->state = FYAIMCS_PRIMARY;
	request->event_id = event_id ? strdup(event_id) : NULL;
	request->bind_error = bind_error;
	bind_error = NULL;
	fyai_diag_check(mc->diag, request->tool_name && request->params_text &&
			 (!event_id || request->event_id),
			 err_free, "out of memory");
	if (mc->cfg->mcp_logging)
		(void)fyai_log_generic(fyai_mcp_state_ctx(mc), "mcp", fy_mapping(
			"event", "tool_call", "server", mcp->name,
			"tool", tool_name));
	rc = fyai_mcp_call_gate(request);
	fyai_diag_check(mc->diag, !rc, err_free,
			 "could not submit MCP call");
	return request;

err_free:
	fyai_mcp_call_destroy(request);
err_out:
	free(bind_error);
	return NULL;
}

void fyai_mcp_call_cancel(struct fyai_mcp_call_request *request)
{
	if (!request || fyai_mcp_call_state_final(request->state))
		return;
	if (request->state == FYAIMCS_INPUT) {
		/* Nothing is in flight: take the forms back and end. */
		mcp_elicit_close_for(request->mcp, request);
		mcp_task_cancel(request);
		fyai_mcp_call_finish(request, FYAIMCS_CANCELLED,
			fy_value(request->owner->transient->gb,
				 "tool error: interrupted"), false);
		return;
	}
	mcp_task_cancel(request);
	if (request->state == FYAIMCS_TASK) {
		/* No request is in flight: end the call now. */
		if (request->task_timer) {
			fyai_event_source_remove(request->task_timer);
			request->task_timer = NULL;
		}
		fyai_mcp_call_finish(request, FYAIMCS_CANCELLED,
			fy_value(request->owner->transient->gb,
				 "tool error: interrupted"), false);
		return;
	}
	request->state = FYAIMCS_CANCELLING;
	if (request->req)
		jsonrpc_request_cancel(request->req);
}

bool fyai_mcp_call_done(const struct fyai_mcp_call_request *request)
{
	return request && fyai_mcp_call_state_final(request->state);
}

fy_generic fyai_mcp_call_collect(struct fyai_mcp_call_request *request,
				 bool *okp)
{
	if (!fyai_mcp_call_done(request) || !okp)
		return fy_invalid;
	*okp = request->result_ok;
	return request->result;
}

void fyai_mcp_call_destroy(struct fyai_mcp_call_request *request)
{
	if (!request)
		return;
	fyai_mcp_call_wait_disarm(request);
	if (request->state == FYAIMCS_INPUT)
		mcp_elicit_close_for(request->mcp, request);
	if (request->task_timer)
		fyai_event_source_remove(request->task_timer);
	free(request->task_id);
	jsonrpc_request_destroy(request->req);
	free(request->request_state);
	free(request->tool_name);
	free(request->params_text);
	free(request->bind_error);
	free(request->stepup_scope);
	free(request->event_id);
	if (request->gb)
		fy_generic_builder_destroy(request->gb);
	free(request);
}

/* A request whose result the caller reads as it is. @method is static. */
static struct fyai_mcp_call_request *
mcp_raw_submit(struct fyai_mcp *mc, struct fyai_mcp_ctx *mcp,
	       const char *method, fy_generic params, size_t max,
	       fyai_mcp_call_complete_fn complete, void *userdata)
{
	struct fyai_mcp_call_request *request;
	const char *json;

	json = emit_json_string(mc->transient->gb, params);
	if (!json)
		return NULL;
	request = calloc(1, sizeof(*request));
	if (!request)
		return NULL;
	request->owner = mc;
	request->mcp = mcp;
	request->method = method;
	request->raw_result = true;
	request->raw_max = max;
	request->params_text = strdup(json);
	request->id = jsonrpc_conn_next_id(mcp->conn);
	request->result = fy_invalid;
	request->input_responses = fy_invalid;
	request->url_elicits = fy_invalid;
	request->complete = complete;
	request->userdata = userdata;
	if (!request->params_text || fyai_mcp_call_gate(request)) {
		fyai_mcp_call_destroy(request);
		return NULL;
	}
	return request;
}

struct fyai_mcp_call_request *
fyai_mcp_request_submit(struct fyai_mcp *mc, const char *server,
			const char *method, fy_generic params, size_t max,
			fyai_mcp_call_complete_fn complete, void *userdata)
{
	struct fyai_mcp_ctx *mcp;

	mcp = mcp_find_server(mc, server);
	if (!mcp || mcp->state == MCP_SRV_FAILED || !mcp->skills_supported)
		return NULL;
	return mcp_raw_submit(mc, mcp, method, params, max, complete, userdata);
}

fy_generic fyai_mcp_skill_servers(struct fyai_mcp *mc,
				  struct fy_generic_builder *gb)
{
	struct fyai_mcp_ctx *mcp;
	fy_generic out = fy_seq_empty;

	for (mcp = mc->conns; mcp; mcp = mcp->next) {
		if (mcp->removed || mcp->state != MCP_SRV_READY ||
		    !mcp->skills_supported || fy_empty(mcp->skills))
			continue;
		out = fy_append(gb, out, fy_mapping(gb,
			"server", mcp->name,
			"config", fy_is_mapping(mcp->skills_config) ?
				mcp->skills_config : fy_map_empty,
			"directory_read", (bool)mcp->skills_dir_read,
			"entries", mcp->skills));
	}
	return out;
}

struct fyai_mcp_call_request *
fyai_mcp_resource_submit(struct fyai_mcp *mc, fy_generic args,
			 fyai_mcp_call_complete_fn complete, void *userdata)
{
	struct fyai_mcp_ctx *mcp;
	fy_generic params;
	const char *server = fy_get(args, "server", "");
	const char *operation = fy_get(args, "operation", "");
	const char *uri = fy_get(args, "uri", "");
	const char *cursor = fy_get(args, "cursor", "");
	const char *method;

	mcp = mcp_find_server(mc, server);
	if (!mcp || mcp->state == MCP_SRV_FAILED ||
	    !mcp->resources_supported)
		return NULL;
	if (!strcmp(operation, "list"))
		method = "resources/list";
	else if (!strcmp(operation, "templates"))
		method = "resources/templates/list";
	else if (!strcmp(operation, "read") && *uri)
		method = "resources/read";
	else
		return NULL;
	params = !strcmp(operation, "read") ?
		fy_mapping(mc->transient->gb, "uri", uri) :
		*cursor ? fy_mapping(mc->transient->gb, "cursor", cursor) :
		fy_map_empty;
	return mcp_raw_submit(mc, mcp, method, params, 0, complete, userdata);
}
