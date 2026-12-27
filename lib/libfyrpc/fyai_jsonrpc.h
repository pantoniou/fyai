/*
 * fyai_jsonrpc.h - asynchronous JSON-RPC 2.0 client over stdio or HTTP
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 *
 * A transport-agnostic JSON-RPC client on an event loop. A connection
 * carries one transport - a child's stdin/stdout pipes (newline-framed JSON) or
 * an HTTP endpoint (POST, JSON or SSE response) - and issues requests that
 * complete through a callback with the parsed `result` generic.
 *
 * The core owns framing, id/response correlation, timeouts, cancellation and
 * generic result/error extraction. Transport policy the core cannot know -
 * per-request HTTP headers (auth, protocol, session) and response-header
 * observation (e.g. capturing a session id) - is supplied by the caller through
 * jsonrpc_http_hooks. Subprocess spawn and teardown stay with the caller; a
 * stdio connection borrows already-open descriptors.
 */
#ifndef FYAI_JSONRPC_H
#define FYAI_JSONRPC_H

#include <stdbool.h>
#include <stddef.h>

#include <curl/curl.h>
#include <libfyaml.h>
#include <libfyaml/libfyaml-generic.h>

struct jsonrpc_conn;
struct jsonrpc_request;
struct fyai_curl_pump;
struct fyai_diag;
struct fyai_loop;
struct fyai_transient;

/*
 * What a connection stands on. Each outlives the connection. It reports into
 * @diag, and hands it a record of each finished request of a connection with a
 * log channel. What the peer sends, and a handler may keep, is built in
 * @transient.
 */
struct jsonrpc_cfg {
	struct fyai_diag *diag;
	struct fyai_loop *loop;
	struct fyai_transient *transient;
	bool no_image;		/* refuse the image mode */
};

typedef void (*jsonrpc_complete_fn)(struct jsonrpc_request *req, void *userdata);

/* HTTP transport policy owned by the caller. */
struct jsonrpc_http_hooks {
	/* The User-Agent of a request, read as it is sent. NULL: none. */
	const char *(*user_agent)(void *userdata);
	void *userdata;
	/*
	 * Append per-request headers before the POST. @method and @params are
	 * those of the request; the listening GET has no method (NULL) and
	 * invalid params. Returns 0 on success.
	 */
	int (*add_headers)(void *userdata,
			   const char *method, fy_generic params,
			   struct curl_slist **headers);
	/* Observe one response header line (unterminated, @len bytes). */
	void (*response_header)(void *userdata, const char *line, size_t len);
	/*
	 * Optional: a request of @http_method was answered with @status and
	 * @challenge (WWW-Authenticate, or NULL). True sends it once more,
	 * with the credential headers that this adds to @headers in place of
	 * the old ones.
	 */
	bool (*retry)(void *userdata, long status, const char *challenge,
		      const char *http_method, struct curl_slist **headers);
};

/*
 * Send notifications/cancelled for a request that the owner cancels on a
 * framed (stdio, socket or tunnel) connection, as MCP asks. Off by default.
 */
void jsonrpc_conn_cancel_notify(struct jsonrpc_conn *conn, bool on);
/* On an HTTP connection: also POST notifications/cancelled (legacy era). */
void jsonrpc_conn_cancel_post(struct jsonrpc_conn *conn, bool on);
/*
 * On an HTTP connection: an answer whose stream closes before it is complete
 * is taken up with a GET and Last-Event-ID (legacy era).
 */
void jsonrpc_conn_resume(struct jsonrpc_conn *conn, bool on);

/* Create a connection. A nonpositive timeout disables request timeouts. */
struct jsonrpc_conn *
jsonrpc_conn_stdio(struct jsonrpc_cfg cfg, int stdin_fd, int stdout_fd,
		   int timeout_s, const char *name, const char *log_channel);
/* A full-duplex socket; the socket is borrowed. */
struct jsonrpc_conn *
jsonrpc_conn_socket(struct jsonrpc_cfg cfg, int fd, int timeout_s,
                    const char *name, const char *log_channel);
struct jsonrpc_conn *
jsonrpc_conn_http(struct jsonrpc_cfg cfg, struct fyai_curl_pump *pump,
		  const char *endpoint, int timeout_s,
		  const char *name, const char *log_channel,
		  const struct jsonrpc_http_hooks *hooks);
/*
 * A connection whose owner carries each frame to the peer: @send takes a
 * request, a notification or a reply as a generic that is valid during the
 * call, and returns 0 when it took it. The owner hands each frame of the peer
 * to jsonrpc_conn_tunnel_receive().
 */
typedef int (*jsonrpc_tunnel_send_fn)(void *userdata, fy_generic frame);

struct jsonrpc_conn *
jsonrpc_conn_tunnel(struct jsonrpc_cfg cfg, int timeout_s, const char *name,
		    const char *log_channel, jsonrpc_tunnel_send_fn send,
		    void *userdata);
void jsonrpc_conn_tunnel_receive(struct jsonrpc_conn *conn, fy_generic frame);
/* Fail the pending requests with @why: the peer is gone. */
void jsonrpc_conn_tunnel_close(struct jsonrpc_conn *conn, const char *why);
/*
 * Close a stdio connection whose peer goes away while the owner lives on:
 * stop watching its descriptors and fail the pending requests with @why.
 * The owner may then close the descriptors; the object stays valid until
 * jsonrpc_conn_destroy().
 */
void jsonrpc_conn_shutdown(struct jsonrpc_conn *conn, const char *why);
void jsonrpc_conn_destroy(struct jsonrpc_conn *conn);

/*
 * Serve inbound requests and notifications. Defer a request when its handler
 * cannot respond during event dispatch.
 */
typedef fy_generic (*jsonrpc_serve_fn)(struct jsonrpc_conn *conn,
				       const char *method, fy_generic params,
				       fy_generic id, void *userdata,
				       fy_generic *errorp);

int jsonrpc_conn_serve(struct jsonrpc_conn *conn, jsonrpc_serve_fn fn,
		       void *userdata);

/*
 * Listen to the stream of an HTTP server: a GET that it keeps open and sends
 * its own requests and notifications on, which the handler of
 * jsonrpc_conn_serve() serves. A stream that ends opens again, after a wait
 * that grows while it fails, and asks for the events after the last one it
 * delivered (Last-Event-ID). A server that refuses the stream (HTTP 405, 404,
 * 401 or 403) calls @refused (if not NULL) once with the status, and the connection stops
 * listening; its requests go on. Returns 0, or -1 with a diagnostic.
 */
typedef void (*jsonrpc_refused_fn)(void *data, long status);
int jsonrpc_conn_listen(struct jsonrpc_conn *conn, jsonrpc_refused_fn refused,
			void *data);
bool jsonrpc_conn_listening(const struct jsonrpc_conn *conn);

/*
 * Receive each JSON object of a stdio connection as one frame, for a protocol
 * that is framed as JSON-RPC is but is not JSON-RPC. The connection then
 * matches no response and serves no method. @frame is valid during the call.
 */
typedef void (*jsonrpc_frame_fn)(struct jsonrpc_conn *conn, fy_generic frame,
				 void *userdata);

int jsonrpc_conn_frames(struct jsonrpc_conn *conn, jsonrpc_frame_fn fn,
			void *userdata);

/* Queue @frame as one line of compact JSON. */
int jsonrpc_conn_send_frame(struct jsonrpc_conn *conn, fy_generic frame);

/*
 * Encode @frame as one line of compact JSON in @gb, and queue that line on
 * each connection that must send the same frame: the frame is encoded once.
 * The line lives as long as @gb.
 */
const char *jsonrpc_frame_encode(struct fy_generic_builder *gb, fy_generic frame);
int jsonrpc_conn_send_encoded(struct jsonrpc_conn *conn, const char *line);

/*
 * Image mode: both ends are fyai and send each frame as a length and the image
 * of its generic, in place of a line of JSON. Each side sets the mode after the
 * ends agree on it in JSON. Only a connection with a frame handler reads
 * images.
 */

/*
 * The hello feature of the image mode: "image-le64" or "image-be32" and so on,
 * the byte order and the word size of this process, which an image has. Two
 * ends speak images only when each offers the feature of the other.
 */
const char *jsonrpc_image_feature(void);
int jsonrpc_conn_set_image(struct jsonrpc_conn *conn);
bool jsonrpc_conn_image(const struct jsonrpc_conn *conn);
/*
 * The image of @frame, for each connection in image mode that must send it:
 * @conn only sizes it. Free it with jsonrpc_image_free(). NULL on failure.
 */
void *jsonrpc_image_encode(struct jsonrpc_conn *conn, fy_generic frame,
			   size_t *sizep);
void jsonrpc_image_free(void *image);
int jsonrpc_conn_send_image(struct jsonrpc_conn *conn, const void *image,
			    size_t size);

/* Enable JSON-RPC batch frames on a stdio server connection. */
void jsonrpc_conn_accept_batches(struct jsonrpc_conn *conn);
bool jsonrpc_conn_in_batch(const struct jsonrpc_conn *conn);

/* Return true while the connection has queued output it can still write. */
bool jsonrpc_conn_has_output(const struct jsonrpc_conn *conn);
/* Bytes queued for a stdio peer; zero for other transports. */
size_t jsonrpc_conn_output_size(const struct jsonrpc_conn *conn);
bool jsonrpc_conn_closed(const struct jsonrpc_conn *conn);
/* Whether a write found that the peer closed its end (EPIPE). */
bool jsonrpc_conn_peer_left(const struct jsonrpc_conn *conn);

void jsonrpc_conn_defer(struct jsonrpc_conn *conn);

/* Send a response for @id. Use for a deferred reply; @error wins when valid. */
int jsonrpc_conn_respond(struct jsonrpc_conn *conn, fy_generic id,
			 fy_generic result, fy_generic error);


/* Suppress the close diagnostic when the caller stops the peer. */
void jsonrpc_conn_expect_close(struct jsonrpc_conn *conn);

/*
 * Call @fn once when the connection closes: the peer ended, or the channel
 * failed. It runs from the event loop, so a holder that waits on something
 * else than the connection learns that nobody can answer.
 */
typedef void (*jsonrpc_close_fn)(void *data);
void jsonrpc_conn_on_close(struct jsonrpc_conn *conn, jsonrpc_close_fn fn,
			   void *data);

/*
 * A stream request has no timeout, and the notifications that belong to it
 * go to @on_message, not to the serve function: on HTTP, every message of
 * the event stream that answers it; on stdio and tunnels, every notification
 * whose _meta["io.modelcontextprotocol/subscriptionId"] or progressToken is
 * the id of the request. @on_message gets @userdata, as @done does.
 * @message is borrowed: on HTTP it lives in a builder that the next message
 * resets, so @on_message copies what it keeps.
 */
typedef void (*jsonrpc_stream_fn)(struct jsonrpc_request *req,
				  fy_generic message, void *userdata);

/* Allocate the next request ID on this connection. */
long long jsonrpc_conn_next_id(struct jsonrpc_conn *conn);

/*
 * Submit a request (or, when @notification, a notification with no reply).
 * @id is caller-chosen so a retry can reuse an id; ignored for notifications.
 * Completion is deferred through the loop and fires once. The caller keeps
 * @conn alive until the request is destroyed.
 */
struct jsonrpc_request *
jsonrpc_request_submit(struct jsonrpc_conn *conn, const char *method,
		       fy_generic params, long long id, bool notification,
		       jsonrpc_complete_fn complete, void *userdata);
/* Submit a stream request; see jsonrpc_stream_fn. */
struct jsonrpc_request *
jsonrpc_request_submit_stream(struct jsonrpc_conn *conn, const char *method,
			      fy_generic params, long long id,
			      jsonrpc_stream_fn on_message,
			      jsonrpc_complete_fn done, void *userdata);
/* Submit a notification that releases itself after writing or disconnect. */
int jsonrpc_notify(struct jsonrpc_conn *conn, const char *method,
		   fy_generic params);
void jsonrpc_request_cancel(struct jsonrpc_request *req);
bool jsonrpc_request_done(const struct jsonrpc_request *req);
bool jsonrpc_request_ok(const struct jsonrpc_request *req);
/* The name of the state of @req; for tests. */
const char *jsonrpc_request_state(const struct jsonrpc_request *req);
/*
 * The parsed JSON-RPC `result` (fy_null for a notification), else fy_invalid.
 * It lasts until jsonrpc_request_destroy(): copy what is kept longer.
 */
fy_generic jsonrpc_request_result(const struct jsonrpc_request *req);
/*
 * HTTP status and curl code of the last transfer (0/CURLE_OK for stdio).
 *
 * A transfer that fails, or that ends with a status outside 2xx, raises no
 * diagnostic: the request is only not ok. Only the owner knows if that is a
 * failure (it can retry, fall back or authorize), so it reads these two and
 * reports the cause itself.
 */
long jsonrpc_request_http_status(const struct jsonrpc_request *req);
CURLcode jsonrpc_request_curl_code(const struct jsonrpc_request *req);
/*
 * Make a submitted request report no diagnostic for an error answer: the
 * owner decides what a failure means (a probe that falls back, for one).
 */
void jsonrpc_request_quiet(struct jsonrpc_request *req);
/*
 * The JSON-RPC error of a failed request: its code (0 when there was none)
 * and its data. The data lasts as long as the result does.
 */
long long jsonrpc_request_error_code(const struct jsonrpc_request *req);
fy_generic jsonrpc_request_error_data(const struct jsonrpc_request *req);
const char *jsonrpc_request_response_body(
		const struct jsonrpc_request *req);
/*
 * Return the value of a response header retained by this HTTP request.
 * The pointer remains valid until jsonrpc_request_destroy(). Header names are
 * matched case-insensitively. NULL is returned for stdio requests and absent
 * headers.
 */
const char *
jsonrpc_request_response_header(const struct jsonrpc_request *req,
				const char *name);
void jsonrpc_request_destroy(struct jsonrpc_request *req);

#endif
