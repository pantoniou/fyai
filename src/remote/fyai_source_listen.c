/* SPDX-License-Identifier: MIT */
/*
 * Standalone attached-source listener (--listen-sources). Speaks the same
 * Unix-socket framing as the project server relay (fyai_hello,
 * fyai_source_attach, bidirectional fyai_source_mcp) and delegates directly
 * to fyai_mcp_attach() without an intermediate relay hop.
 */
#include "config.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "fyai.h"
#include "fyai_branch.h"
#include "fyai_event.h"
#include "fyai_host.h"
#include "fyai_jsonrpc.h"
#include "fyai_remote.h"
#include "fyai_remote_int.h"
#include "fyai_source_listen.h"
#include "fyai_tools.h"
#include "utils.h"

#define FYAI_MODULE FYAIEM_REMOTE

/* Max concurrent attached or handshaking generators. */
#define SOURCE_LISTEN_PEERS	64
/* Handshake deadline after accept, in ms. */
#define SOURCE_LISTEN_ADMIT_MS	REMOTE_ADMIT_MS

struct source_peer {
	struct source_peer *next;
	struct fyai_source_listen *sl;
	int fd;
	struct jsonrpc_conn *conn;
	struct fyai_event_source *deadline;
	char *name;		/* attached source name, or NULL */
	bool hello;
	bool closed;		/* disconnected; pending sweep */
};

struct fyai_source_listen {
	struct fyai_ctx *session;
	char *path;
	int fd;
	struct fyai_event_source *listener;
	struct source_peer *peers;
	unsigned int npeers;
};

const char *fyai_source_listen_path(struct fyai_ctx *ctx)
{
	const char *path = ctx->cfg->listen_sources;

	if (path && *path)
		return path;
	path = fy_get(ctx->cfg->config_doc, "sources_listen", "");
	return *path ? path : NULL;
}

fy_generic fyai_source_attach_reply(struct fyai_ctx *ctx, const char *name)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	fy_generic reply = fy_mapping(gb, "name", name, "branch",
				      fyai_ctx_branch(ctx));
	char *cursor = fyai_mcp_attach_cursor(ctx->mcp, name);

	if (cursor)
		reply = fy_assoc(gb, reply, "cursor", (const char *)cursor);
	free(cursor);
	return reply;
}

/* Send a control_response for request @id to @peer. */
static void source_reply(struct source_peer *peer, fy_generic id,
			 const char *error, fy_generic response)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(peer->sl->session);
	fy_generic value;

	value = fy_mapping(gb, "subtype", error ? "error" : "success",
			   "request_id", id);
	value = fy_assoc(gb, value, error ? "error" : "response",
			 error ? fy_value(gb, error) : response);
	if (fyai_remote_send(peer->conn, fy_mapping(gb, "type",
						    "control_response",
						    "response", value)))
		(void)shutdown(peer->fd, SHUT_RDWR);
}

/* Send an owner MCP frame to the generator as fyai_source_mcp. */
static int source_send(void *userdata, fy_generic frame)
{
	struct source_peer *peer = userdata;
	struct fy_generic_builder *gb;

	if (peer->closed)
		return -1;
	gb = fyai_ctx_transient_gb(peer->sl->session);
	return fyai_remote_send(peer->conn, fy_mapping(gb,
		"type", "fyai_source_mcp", "name", peer->name,
		"message", frame));
}

/* Ping timeout callback: close the unresponsive generator connection. */
static void source_lost(void *userdata)
{
	struct source_peer *peer = userdata;

	if (!peer->closed)
		(void)shutdown(peer->fd, SHUT_RDWR);
}

static void source_hello(struct source_peer *peer, fy_generic id,
			 fy_generic request)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(peer->sl->session);
	long long protocol = fy_get(request, "protocol", -1LL);

	if (protocol != FYAI_REMOTE_PROTOCOL) {
		source_reply(peer, id, fy_sprintfa("the generator speaks the "
			     "fyai protocol %lld and this session (fyai %s) "
			     "speaks %d", protocol, VERSION,
			     FYAI_REMOTE_PROTOCOL), fy_invalid);
		return;
	}
	peer->hello = true;
	source_reply(peer, id, NULL, fy_mapping(gb, "version", VERSION,
		"protocol", FYAI_REMOTE_PROTOCOL, "features", fy_seq_empty,
		"session", "fyai"));
}

/* Handle fyai_source_attach: bind @peer to the requested source name. */
static void source_attach(struct source_peer *peer, fy_generic id,
			  fy_generic request)
{
	struct fyai_ctx *ctx = peer->sl->session;
	const char *name = fy_get(request, "name", ""), *why = NULL;
	char *copy;

	if (!peer->hello) {
		source_reply(peer, id, "fyai_source_attach needs a fyai "
			     "session: send fyai_hello first", fy_invalid);
		return;
	}
	if (peer->name) {
		source_reply(peer, id, "the generator has a source already",
			     fy_invalid);
		return;
	}
	if (fy_str_empty(name)) {
		source_reply(peer, id, "the source has no name", fy_invalid);
		return;
	}
	copy = strdup(name);
	if (!copy) {
		source_reply(peer, id, "out of memory", fy_invalid);
		return;
	}
	/* Set peer->name before attach so outbound callbacks can frame messages. */
	peer->name = copy;
	if (fyai_mcp_attach(ctx->mcp, copy, source_send, source_lost, peer,
			    &why)) {
		peer->name = NULL;
		free(copy);
		source_reply(peer, id, why ? why : "the source cannot attach",
			     fy_invalid);
		return;
	}
	if (peer->deadline) {
		fyai_event_source_remove(peer->deadline);
		peer->deadline = NULL;
	}
	/* Send attach response before MCP initialize. */
	source_reply(peer, id, NULL, fyai_source_attach_reply(ctx, copy));
	fyai_mcp_attach_begin(ctx->mcp, copy);
}

static void source_frame(struct jsonrpc_conn *conn, fy_generic frame,
			 void *data)
{
	struct source_peer *peer = data;
	struct fyai_ctx *ctx = peer->sl->session;
	fy_generic request, id, message;
	const char *subtype;

	(void)conn;
	if (peer->closed)
		return;
	if (fy_equal(fy_get(frame, "type", ""), "fyai_source_mcp")) {
		message = fy_get(frame, "message", fy_invalid);
		/* Always use the accepted peer->name, ignoring frame "name". */
		if (peer->name && fy_is_mapping(message))
			fyai_mcp_attach_receive(ctx->mcp, peer->name, message);
		return;
	}
	if (!fy_equal(fy_get(frame, "type", ""), "control_request"))
		return;
	request = fy_get(frame, "request", fy_invalid);
	id = fy_get(frame, "request_id", fy_invalid);
	subtype = fy_get(request, "subtype", "");
	if (!fy_is_string(id)) {
		(void)shutdown(peer->fd, SHUT_RDWR);
		return;
	}
	if (!strcmp(subtype, "fyai_hello"))
		source_hello(peer, id, request);
	else if (!strcmp(subtype, "fyai_source_attach"))
		source_attach(peer, id, request);
	else
		source_reply(peer, id, fy_sprintfa("this session takes event "
			     "sources only: '%s' is not one of its requests",
			     subtype), fy_invalid);
}

/* Handle generator disconnect: detach source and mark peer for sweep. */
static void source_closed(void *data)
{
	struct source_peer *peer = data;

	if (peer->closed)
		return;
	peer->closed = true;
	if (peer->deadline) {
		fyai_event_source_remove(peer->deadline);
		peer->deadline = NULL;
	}
	if (peer->name) {
		fyai_mcp_detach(peer->sl->session->mcp, peer->name);
		free(peer->name);
		peer->name = NULL;
	}
}

static enum fyai_event_action source_admit_timeout(const struct fyai_event *ev)
{
	struct source_peer *peer = ev->userdata;

	peer->deadline = NULL;
	if (!peer->name && !peer->closed)
		(void)shutdown(peer->fd, SHUT_RDWR);
	return FYAIEA_CONTINUE;
}

static void source_peer_free(struct source_peer *peer)
{
	if (peer->deadline)
		fyai_event_source_remove(peer->deadline);
	jsonrpc_conn_destroy(peer->conn);
	if (peer->fd >= 0)
		close(peer->fd);
	free(peer->name);
	free(peer);
}

/* Reap closed peers outside frame dispatch. */
static void source_sweep(struct fyai_source_listen *sl)
{
	struct source_peer **link = &sl->peers, *peer;

	while ((peer = *link)) {
		if (!peer->closed) {
			link = &peer->next;
			continue;
		}
		*link = peer->next;
		sl->npeers--;
		source_peer_free(peer);
	}
}

static enum fyai_event_action source_accept(const struct fyai_event *ev)
{
	struct fyai_source_listen *sl = ev->userdata;
	struct fyai_ctx *ctx = sl->session;
	struct source_peer *peer;
	uid_t uid;
	int fd;

	source_sweep(sl);
	fd = accept(sl->fd, NULL, NULL);
	if (fd >= 0 && fyai_remote_cloexec(fd)) {
		close(fd);
		fd = -1;
	}
	if (fd < 0)
		return FYAIEA_CONTINUE;
	if (fyai_host_peer_uid(fd, &uid) || uid != geteuid() ||
	    sl->npeers >= SOURCE_LISTEN_PEERS) {
		close(fd);
		return FYAIEA_CONTINUE;
	}
	peer = calloc(1, sizeof(*peer));
	if (!peer) {
		close(fd);
		return FYAIEA_CONTINUE;
	}
	peer->sl = sl;
	peer->fd = fd;
	peer->conn = jsonrpc_conn_socket(fyai_jsonrpc_cfg(ctx), fd, 0, "event source", NULL);
	if (!peer->conn) {
		close(fd);
		free(peer);
		return FYAIEA_CONTINUE;
	}
	jsonrpc_conn_expect_close(peer->conn);
	jsonrpc_conn_on_close(peer->conn, source_closed, peer);
	if (jsonrpc_conn_frames(peer->conn, source_frame, peer) ||
	    fyai_event_add_timer(fyai_ctx_loop(ctx), SOURCE_LISTEN_ADMIT_MS, 0,
				 source_admit_timeout, peer,
				 &peer->deadline)) {
		source_peer_free(peer);
		return FYAIEA_CONTINUE;
	}
	peer->next = sl->peers;
	sl->peers = peer;
	sl->npeers++;
	return FYAIEA_CONTINUE;
}

int fyai_source_listen_start(struct fyai_ctx *ctx, const char *path)
{
	struct sockaddr_un address = { .sun_family = AF_UNIX };
	struct fyai_source_listen *sl;
	bool stale;
	int rc;

	if (ctx->source_listen)
		return 0;
	fyai_error_check(ctx, path && *path && strlen(path) <
			 sizeof(address.sun_path), err,
			 "--listen-sources: the socket path '%s' is empty or "
			 "too long", path ? path : "");
	sl = calloc(1, sizeof(*sl));
	fyai_error_check(ctx, sl, err, "cannot keep the sources socket");
	sl->session = ctx;
	sl->fd = -1;
	sl->path = strdup(path);
	fyai_error_check(ctx, sl->path, err_free, "cannot keep the sources "
			 "socket");
	memcpy(address.sun_path, path, strlen(path) + 1);
	sl->fd = socket(AF_UNIX, SOCK_STREAM, 0);
	rc = fyai_remote_cloexec(sl->fd);
	if (!rc && sl->fd >= 0)
		rc = fcntl(sl->fd, F_SETFL, fcntl(sl->fd, F_GETFL) | O_NONBLOCK) < 0;
	fyai_error_check(ctx, sl->fd >= 0 && !rc, err_free, "socket: %s",
			 strerror(errno));
	rc = fyai_remote_bind(sl->fd, &address, &stale);
	if (rc) {
		fyai_error(ctx, "--listen-sources: cannot bind '%s': %s%s", path,
			   strerror(errno), errno == EADDRINUSE ?
			   " (a process that answers, or a file, is there)" : "");
		free(sl->path);
		sl->path = NULL;
		goto err_free;
	}
	rc = chmod(path, 0600);
	if (!rc)
		rc = listen(sl->fd, 16);
	fyai_error_check(ctx, !rc, err_free, "listen '%s': %s", path,
			 strerror(errno));
	rc = fyai_event_add_fd(fyai_ctx_loop(ctx), sl->fd, FYAIEV_READ,
			       source_accept, sl, &sl->listener);
	fyai_error_check(ctx, !rc, err_free, "cannot watch the sources socket");
	ctx->source_listen = sl;
	return 0;
err_free:
	if (sl->fd >= 0)
		close(sl->fd);
	if (sl->path) {
		unlink(sl->path);
		free(sl->path);
	}
	free(sl);
err:
	return -1;
}

void fyai_source_listen_stop(struct fyai_ctx *ctx)
{
	struct fyai_source_listen *sl = ctx->source_listen;
	struct source_peer *peer;

	if (!sl)
		return;
	ctx->source_listen = NULL;
	fyai_event_source_remove(sl->listener);
	while ((peer = sl->peers)) {
		source_closed(peer);
		sl->peers = peer->next;
		source_peer_free(peer);
	}
	close(sl->fd);
	unlink(sl->path);
	free(sl->path);
	free(sl);
}
