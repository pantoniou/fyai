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
 * fyrpc_http_hooks. Subprocess spawn and teardown stay with the caller; a
 * stdio connection borrows already-open descriptors.
 */
#ifndef FYAI_JSONRPC_H
#define FYAI_JSONRPC_H

#include <stdbool.h>
#include <stddef.h>

#include <curl/curl.h>
#include <libfyaml.h>
#include <libfyaml/libfyaml-generic.h>
#include <libfyaml/libfyaml-util.h>

struct fyrpc_conn;
struct fyrpc_request;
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
struct fyrpc_cfg {
	struct fyai_diag *diag;
	struct fyai_loop *loop;
	struct fyai_transient *transient;
	bool no_image;		/* refuse the image mode */
};

typedef void (*fyrpc_complete_fn)(struct fyrpc_request *req, void *userdata);

/* HTTP transport policy owned by the caller. */
struct fyrpc_http_hooks {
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
void fyrpc_conn_cancel_notify(struct fyrpc_conn *conn, bool on)
	FY_EXPORT;
/* On an HTTP connection: also POST notifications/cancelled (legacy era). */
void fyrpc_conn_cancel_post(struct fyrpc_conn *conn, bool on)
	FY_EXPORT;
/*
 * On an HTTP connection: an answer whose stream closes before it is complete
 * is taken up with a GET and Last-Event-ID (legacy era).
 */
void fyrpc_conn_resume(struct fyrpc_conn *conn, bool on)
	FY_EXPORT;

/* Create a connection. A nonpositive timeout disables request timeouts. */
struct fyrpc_conn *
fyrpc_conn_stdio(struct fyrpc_cfg cfg, int stdin_fd, int stdout_fd,
		 int timeout_s, const char *name, const char *log_channel)
	FY_EXPORT;
/* A full-duplex socket; the socket is borrowed. */
struct fyrpc_conn *
fyrpc_conn_socket(struct fyrpc_cfg cfg, int fd, int timeout_s,
		  const char *name, const char *log_channel)
	FY_EXPORT;
struct fyrpc_conn *
fyrpc_conn_http(struct fyrpc_cfg cfg, struct fyai_curl_pump *pump,
		const char *endpoint, int timeout_s,
		const char *name, const char *log_channel,
		const struct fyrpc_http_hooks *hooks)
	FY_EXPORT;
/*
 * A connection whose owner carries each frame to the peer: @send takes a
 * request, a notification or a reply as a generic that is valid during the
 * call, and returns 0 when it took it. The owner hands each frame of the peer
 * to fyrpc_conn_tunnel_receive().
 */
typedef int (*fyrpc_tunnel_send_fn)(void *userdata, fy_generic frame);

struct fyrpc_conn *
fyrpc_conn_tunnel(struct fyrpc_cfg cfg, int timeout_s, const char *name,
		  const char *log_channel, fyrpc_tunnel_send_fn send,
		  void *userdata)
	FY_EXPORT;
void fyrpc_conn_tunnel_receive(struct fyrpc_conn *conn, fy_generic frame)
	FY_EXPORT;
/* Fail the pending requests with @why: the peer is gone. */
void fyrpc_conn_tunnel_close(struct fyrpc_conn *conn, const char *why)
	FY_EXPORT;
/*
 * Close a stdio connection whose peer goes away while the owner lives on:
 * stop watching its descriptors and fail the pending requests with @why.
 * The owner may then close the descriptors; the object stays valid until
 * fyrpc_conn_destroy().
 */
void fyrpc_conn_shutdown(struct fyrpc_conn *conn, const char *why)
	FY_EXPORT;
void fyrpc_conn_destroy(struct fyrpc_conn *conn)
	FY_EXPORT;

/*
 * Serve inbound requests and notifications. Defer a request when its handler
 * cannot respond during event dispatch.
 */
typedef fy_generic (*fyrpc_serve_fn)(struct fyrpc_conn *conn,
				     const char *method, fy_generic params,
				     fy_generic id, void *userdata,
				     fy_generic *errorp);

int fyrpc_conn_serve(struct fyrpc_conn *conn, fyrpc_serve_fn fn,
		     void *userdata)
	FY_EXPORT;

/*
 * Listen to the stream of an HTTP server: a GET that it keeps open and sends
 * its own requests and notifications on, which the handler of
 * fyrpc_conn_serve() serves. A stream that ends opens again, after a wait
 * that grows while it fails, and asks for the events after the last one it
 * delivered (Last-Event-ID). A server that refuses the stream (HTTP 405, 404,
 * 401 or 403) calls @refused (if not NULL) once with the status, and the connection stops
 * listening; its requests go on. Returns 0, or -1 with a diagnostic.
 */
typedef void (*fyrpc_refused_fn)(void *data, long status);
int fyrpc_conn_listen(struct fyrpc_conn *conn, fyrpc_refused_fn refused,
		      void *data)
	FY_EXPORT;
bool fyrpc_conn_listening(const struct fyrpc_conn *conn)
	FY_EXPORT;

/*
 * Receive each JSON object of a stdio connection as one frame, for a protocol
 * that is framed as JSON-RPC is but is not JSON-RPC. The connection then
 * matches no response and serves no method. @frame is valid during the call.
 */
typedef void (*fyrpc_frame_fn)(struct fyrpc_conn *conn, fy_generic frame,
			       void *userdata);

int fyrpc_conn_frames(struct fyrpc_conn *conn, fyrpc_frame_fn fn,
		      void *userdata)
	FY_EXPORT;

/* Queue @frame as one line of compact JSON. */
int fyrpc_conn_send_frame(struct fyrpc_conn *conn, fy_generic frame)
	FY_EXPORT;

/*
 * Encode @frame as one line of compact JSON in @gb, and queue that line on
 * each connection that must send the same frame: the frame is encoded once.
 * The line lives as long as @gb.
 */
const char *fyrpc_frame_encode(struct fy_generic_builder *gb, fy_generic frame)
	FY_EXPORT;
int fyrpc_conn_send_encoded(struct fyrpc_conn *conn, const char *line)
	FY_EXPORT;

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
const char *fyrpc_image_feature(void)
	FY_EXPORT;
int fyrpc_conn_set_image(struct fyrpc_conn *conn)
	FY_EXPORT;
bool fyrpc_conn_image(const struct fyrpc_conn *conn)
	FY_EXPORT;
/*
 * The image of @frame, for each connection in image mode that must send it:
 * @conn only sizes it. Free it with fyrpc_image_free(). NULL on failure.
 */
void *fyrpc_image_encode(struct fyrpc_conn *conn, fy_generic frame,
			 size_t *sizep)
	FY_EXPORT;
void fyrpc_image_free(void *image)
	FY_EXPORT;
int fyrpc_conn_send_image(struct fyrpc_conn *conn, const void *image,
			  size_t size)
	FY_EXPORT;

/* Enable JSON-RPC batch frames on a stdio server connection. */
void fyrpc_conn_accept_batches(struct fyrpc_conn *conn)
	FY_EXPORT;
bool fyrpc_conn_in_batch(const struct fyrpc_conn *conn)
	FY_EXPORT;

/* Return true while the connection has queued output it can still write. */
bool fyrpc_conn_has_output(const struct fyrpc_conn *conn)
	FY_EXPORT;
/* Bytes queued for a stdio peer; zero for other transports. */
size_t fyrpc_conn_output_size(const struct fyrpc_conn *conn)
	FY_EXPORT;
bool fyrpc_conn_closed(const struct fyrpc_conn *conn)
	FY_EXPORT;
/* Whether a write found that the peer closed its end (EPIPE). */
bool fyrpc_conn_peer_left(const struct fyrpc_conn *conn)
	FY_EXPORT;

void fyrpc_conn_defer(struct fyrpc_conn *conn)
	FY_EXPORT;

/* Send a response for @id. Use for a deferred reply; @error wins when valid. */
int fyrpc_conn_respond(struct fyrpc_conn *conn, fy_generic id,
		       fy_generic result, fy_generic error)
	FY_EXPORT;


/* Suppress the close diagnostic when the caller stops the peer. */
void fyrpc_conn_expect_close(struct fyrpc_conn *conn)
	FY_EXPORT;

/*
 * Call @fn once when the connection closes: the peer ended, or the channel
 * failed. It runs from the event loop, so a holder that waits on something
 * else than the connection learns that nobody can answer.
 */
typedef void (*fyrpc_close_fn)(void *data);
void fyrpc_conn_on_close(struct fyrpc_conn *conn, fyrpc_close_fn fn,
			 void *data)
	FY_EXPORT;

/*
 * A stream request has no timeout, and the notifications that belong to it
 * go to @on_message, not to the serve function: on HTTP, every message of
 * the event stream that answers it; on stdio and tunnels, every notification
 * whose _meta["io.modelcontextprotocol/subscriptionId"] or progressToken is
 * the id of the request. @on_message gets @userdata, as @done does.
 * @message is borrowed: on HTTP it lives in a builder that the next message
 * resets, so @on_message copies what it keeps.
 */
typedef void (*fyrpc_stream_fn)(struct fyrpc_request *req,
				fy_generic message, void *userdata);

/* Allocate the next request ID on this connection. */
long long fyrpc_conn_next_id(struct fyrpc_conn *conn)
	FY_EXPORT;

/*
 * Submit a request (or, when @notification, a notification with no reply).
 * @id is caller-chosen so a retry can reuse an id; ignored for notifications.
 * Completion is deferred through the loop and fires once. The caller keeps
 * @conn alive until the request is destroyed.
 */
struct fyrpc_request *
fyrpc_request_submit(struct fyrpc_conn *conn, const char *method,
		     fy_generic params, long long id, bool notification,
		     fyrpc_complete_fn complete, void *userdata)
	FY_EXPORT;
/* Submit a stream request; see fyrpc_stream_fn. */
struct fyrpc_request *
fyrpc_request_submit_stream(struct fyrpc_conn *conn, const char *method,
			    fy_generic params, long long id,
			    fyrpc_stream_fn on_message,
			    fyrpc_complete_fn done, void *userdata)
	FY_EXPORT;
/* Submit a notification that releases itself after writing or disconnect. */
int fyrpc_notify(struct fyrpc_conn *conn, const char *method,
		 fy_generic params)
	FY_EXPORT;
void fyrpc_request_cancel(struct fyrpc_request *req)
	FY_EXPORT;
bool fyrpc_request_done(const struct fyrpc_request *req)
	FY_EXPORT;
bool fyrpc_request_ok(const struct fyrpc_request *req)
	FY_EXPORT;
/* The name of the state of @req; for tests. */
const char *fyrpc_request_state(const struct fyrpc_request *req)
	FY_EXPORT;
/*
 * The parsed JSON-RPC `result` (fy_null for a notification), else fy_invalid.
 * It lasts until fyrpc_request_destroy(): copy what is kept longer.
 */
fy_generic fyrpc_request_result(const struct fyrpc_request *req)
	FY_EXPORT;
/*
 * HTTP status and curl code of the last transfer (0/CURLE_OK for stdio).
 *
 * A transfer that fails, or that ends with a status outside 2xx, raises no
 * diagnostic: the request is only not ok. Only the owner knows if that is a
 * failure (it can retry, fall back or authorize), so it reads these two and
 * reports the cause itself.
 */
long fyrpc_request_http_status(const struct fyrpc_request *req)
	FY_EXPORT;
CURLcode fyrpc_request_curl_code(const struct fyrpc_request *req)
	FY_EXPORT;
/*
 * Make a submitted request report no diagnostic for an error answer: the
 * owner decides what a failure means (a probe that falls back, for one).
 */
void fyrpc_request_quiet(struct fyrpc_request *req)
	FY_EXPORT;
/*
 * The JSON-RPC error of a failed request: its code (0 when there was none)
 * and its data. The data lasts as long as the result does.
 */
long long fyrpc_request_error_code(const struct fyrpc_request *req)
	FY_EXPORT;
fy_generic fyrpc_request_error_data(const struct fyrpc_request *req)
	FY_EXPORT;
const char *fyrpc_request_response_body(
		const struct fyrpc_request *req)
	FY_EXPORT;
/*
 * Return the value of a response header retained by this HTTP request.
 * The pointer remains valid until fyrpc_request_destroy(). Header names are
 * matched case-insensitively. NULL is returned for stdio requests and absent
 * headers.
 */
const char *
fyrpc_request_response_header(const struct fyrpc_request *req,
			      const char *name)
	FY_EXPORT;
void fyrpc_request_destroy(struct fyrpc_request *req)
	FY_EXPORT;

#endif
