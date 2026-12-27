/* SPDX-License-Identifier: MIT */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <openssl/crypto.h>

#include "fyai_memfd.h"
#include "fyai.h"
#include "fyai_branch.h"
#include "fyai_cmd.h"
#include "fyai_cmd_int.h"
#include "fyai_config.h"
#include "fyai_event.h"
#include "fyai_fleet.h"
#include "fyai_host.h"
#include "fyai_jsonrpc.h"
#include "fyai_remote.h"
#include "fyai_claude_sdk.h"
#include "fyai_fsview.h"
#include "fyai_remote_int.h"
#include "fyai_sandbox.h"
#include "fyai_sink.h"
#include "fyai_storage.h"
#include "fyai_terminal.h"
#include "fyai_transport_boot.h"
#include "utils.h"

#define FYAI_MODULE FYAIEM_REMOTE


/* Mark @fd close-on-exec; macOS has no flag that makes it so at creation. */
int fyai_remote_cloexec(int fd)
{
	return fd >= 0 && fcntl(fd, F_SETFD, FD_CLOEXEC) ? -1 : 0;
}

/* A socket of @type with both ends close-on-exec, or -1. */
int fyai_remote_socketpair(int type, int sv[2])
{
	if (socketpair(AF_UNIX, type, 0, sv))
		return -1;
	return fyai_remote_cloexec(sv[0]) || fyai_remote_cloexec(sv[1]) ? -1 : 0;
}

int fyai_remote_spawn(struct fyai_ctx *ctx, char *const args[],
		      const char *const keep[], int *fdp, pid_t *pidp)
{
	int sv[2] = { -1, -1 }, rc;
	pid_t pid;

	rc = fyai_remote_socketpair(SOCK_STREAM, sv);
	fyai_error_check(ctx, !rc, err, "cannot make the channel of '%s': %s",
			 args[0], strerror(errno));
	pid = fork();
	fyai_error_check(ctx, pid >= 0, err, "cannot fork '%s': %s", args[0],
			 strerror(errno));
	if (!pid) {
		if (dup2(sv[1], STDIN_FILENO) < 0 || dup2(sv[1], STDOUT_FILENO) < 0)
			_exit(126);
		fyai_close_fds_from(STDERR_FILENO + 1);
		if (fyai_env_sanitize(keep))
			_exit(126);
		fyai_loop_restore_signal_mask(ctx->loop);
		signal(SIGPIPE, SIG_DFL);
		execvp(args[0], args);
		_exit(127);
	}
	fyai_diag_tracef("spawn", "%s, pid %ld", args[0], (long)pid);
	close(sv[1]);
	*fdp = sv[0];
	*pidp = pid;
	return 0;
err:
	if (sv[0] >= 0)
		close(sv[0]);
	if (sv[1] >= 0)
		close(sv[1]);
	return -1;
}

int fyai_remote_send(struct jsonrpc_conn *conn, fy_generic frame)
{
	if (jsonrpc_conn_output_size(conn) >= REMOTE_OUTPUT_MAX)
		return -1;
	return jsonrpc_conn_send_frame(conn, frame);
}

/*
 * Bind @fd to @address (mode 0600). Unlinks a stale socket with no active
 * listener and sets *@stalep to true. Live sockets and non-socket files are
 * left untouched and fail with EADDRINUSE.
 */
int fyai_remote_bind(int fd, const struct sockaddr_un *address, bool *stalep)
{
	struct stat st;
	mode_t mask;
	int probe, rc;

	*stalep = false;
	mask = umask(0077);
	rc = bind(fd, (const struct sockaddr *)address, sizeof(*address));
	if (rc && errno == EADDRINUSE && !lstat(address->sun_path, &st) &&
	    S_ISSOCK(st.st_mode)) {
		probe = socket(AF_UNIX, SOCK_STREAM, 0);
		if (fyai_remote_cloexec(probe)) {
			close(probe);
			probe = -1;
		}
		if (probe >= 0 &&
		    connect(probe, (const struct sockaddr *)address,
			    sizeof(*address)) && errno == ECONNREFUSED &&
		    !unlink(address->sun_path)) {
			*stalep = true;
			rc = bind(fd, (const struct sockaddr *)address,
				  sizeof(*address));
		} else {
			errno = EADDRINUSE;
		}
		if (probe >= 0)
			close(probe);
	}
	umask(mask);
	return rc;
}

/*
 * Make each directory of @path after its first @top bytes, mode 0700. The
 * directory that the first @top bytes name, such as the home, is not changed.
 */
int fyai_remote_mkdirs(struct fyai_cfg *cfg, size_t top, const char *path)
{
	char *copy, *slash;
	int rc = 0;

	copy = strdup(path);
	fyai_cfg_error_check(cfg, copy, err, "cannot copy the path '%s'", path);
	for (slash = strchr(copy + top + 1, '/'); slash;
	     slash = strchr(slash + 1, '/')) {
		*slash = '\0';
		rc = mkdir_private(copy);
		if (rc)
			break;
		*slash = '/';
	}
	if (!rc)
		rc = mkdir_private(copy);
	if (rc)
		fyai_cfg_error(cfg, "create '%s': %s", copy, strerror(errno));
	free(copy);
	return rc ? -1 : 0;
err:
	return -1;
}

/*
 * The directory of the endpoints: .fyai/unix of the project, or of the home
 * for a server of projects, @user. Only a serving invocation, @create, makes
 * it. The caller frees the path.
 */
static char *remote_endpoint_dir(struct fyai_ctx *ctx, bool user, bool create)
{
	const char *home;
	char *root = NULL, *path = NULL;
	int rc;

	if (user) {
		home = getenv("HOME");
		fyai_error_check(ctx, home && *home, out, "HOME is not set: no endpoint of the "
				 "server of projects");
		root = strdup(home);
	} else {
		root = fyai_discover_project_root();
		if (!root)
			root = getcwd(NULL, 0);
	}
	fyai_error_check(ctx, root, out, "cannot find the directory of the endpoint");
	rc = asprintf(&path, "%s/.fyai/unix", root);
	fyai_error_check(ctx, rc >= 0, out, "cannot allocate the endpoint directory");
	if (create && fyai_remote_mkdirs(ctx->cfg, strlen(root), path)) {
		free(path);
		path = NULL;
	}
out:
	free(root);
	return path;
}

/*
 * The path of the endpoint: @override, else remote.sock in .fyai/unix of the
 * project, or serve.sock in ~/.fyai/unix for a server of projects, @user.
 * Only a serving invocation, @create, makes the directories. The caller frees
 * the path.
 */
char *fyai_remote_socket_path(struct fyai_ctx *ctx, const char *override,
				bool user, bool create)
{
	char *directory, *path = NULL;
	int rc;

	if (override) {
		path = strdup(override);
		fyai_error_check(ctx, path, out, "cannot copy the socket path");
		return path;
	}
	directory = remote_endpoint_dir(ctx, user, create);
	if (!directory)
		return NULL;
	rc = asprintf(&path, "%s/%s", directory, user ? "serve.sock" : "remote.sock");
	free(directory);
	fyai_error_check(ctx, rc >= 0, out, "cannot allocate the socket path");
	return path;
out:
	return NULL;
}


/* ---- the client of the SDK framing ------------------------------------- */

/*
 * The exchange of the client with the server. A control request goes from
 * IDLE or ANSWERED to WAITING, and its answer makes it ANSWERED, so the phase
 * returns to WAITING for each later request. The run of a command at the
 * server follows its request: RUNNING, then ENDED. No frame arrives for a
 * command while a request waits, so one phase says how a frame is read.
 */
enum remote_phase {
	REMOTE_IDLE,
	REMOTE_WAITING,
	REMOTE_ANSWERED,
	REMOTE_RUNNING,
	REMOTE_ENDED,
};

struct remote_client {
	struct fyai_ctx *ctx;
	struct fy_generic_builder *gb;	/* the answers are copied here */
	struct jsonrpc_conn *peer, *stdio;
	struct fyai_remote_ui *view;	/* the full-screen client, or NULL */
	int fd;
	pid_t ssh;			/* the ssh child of an ssh:// target, or -1 */
	bool split;			/* worker is a direct child */
	bool released;			/* handed off to server; skip waitpid */
	int worker_err;			/* the standard error of that worker */
	off_t worker_err_off;		/* stderr offset already reported */
	bool failed;
	enum remote_phase phase;
	/* The id of the control request in flight, and its answer when it came. */
	const char *request_id;
	fy_generic answer;
	const char *resume_branch;	/* branch for --split resume SESSION */
	bool picker, picker_all;	/* client picker for --split resume */
	const char *refusal;
	/* A client that ends its input waits for the result of each message. */
	unsigned long long messages, results;
	/* The exit status of a command that ended at the server. */
	int status;
	struct fyai_event_source *input;
	/* Disable request timeout while waiting for a full session turn. */
	bool unbounded;
	/* A subscriber: the answer and each later frame go here. */
	fyai_remote_frame_fn frames;
	void *frames_data;
};

/* The context that this object stands on. */
static inline struct fyai_ctx *remote_client_ctx(const struct remote_client *o)
{
	return o->ctx;
}

/* A frame of the command that runs at the server: output, or its end. */
static void remote_run_output(struct remote_client *client, fy_generic frame)
{
	fy_generic data = fy_get(frame, "data", fy_invalid);
	const char *subtype = fy_get(frame, "subtype", "");

	if (!fy_equal(fy_get(frame, "type", ""), "fyai")) {
		client->failed = true;
		return;
	}
	if (!strcmp(subtype, "exit")) {
		client->status = fy_get(frame, "status", 1);
		client->phase = REMOTE_ENDED;
		return;
	}
	if (!strcmp(subtype, "stderr")) {
		if (fy_is_string(data))
			(void)fyai_sink_write(remote_client_ctx(client)->out->sink, FYAI_SINK_DIAG,
					      fy_castp(&data, ""), fy_len(data));
		return;
	}
	if (fyai_sink_frames_present(remote_client_ctx(client), frame))
		client->failed = true;
}

static void remote_output(struct jsonrpc_conn *conn, fy_generic frame,
			  void *data)
{
	struct remote_client *client = data;
	fy_generic response, feature, features;

	/* While a control request waits, only its answer can come. */
	if (client->phase == REMOTE_WAITING) {
		response = fy_get(frame, "response", fy_invalid);
		if (!fy_equal(fy_get(frame, "type", ""), "control_response") ||
		    !fy_equal(fy_get(response, "request_id", ""),
			      client->request_id)) {
			client->failed = true;
			return;
		}
		client->phase = REMOTE_ANSWERED;
		if (fy_equal(fy_get(response, "subtype", ""), "success")) {
			client->answer = fy_gb_internalize(client->gb,
				fy_get(response, "response", fy_map_empty));
			/* The server speaks images from its next frame on: the
			 * bytes of it may be in the buffer already. */
			features = fy_get(client->answer, "features", fy_seq_empty);
			fy_foreach(feature, features)
				if (fyai_jsonrpc_image_feature() &&
				    fy_equal(feature, fyai_jsonrpc_image_feature()) &&
				    fy_equal(fy_get(response, "request_id", ""), "hello"))
					(void)jsonrpc_conn_set_image(conn);
			if (client->frames)
				client->frames(client->frames_data,
					       client->answer);
		} else
			client->refusal = fy_gb_intern_string(client->gb,
				fy_get(response, "error", "the endpoint refused the request"));
		return;
	}
	if (client->frames) {
		if (client->phase == REMOTE_ANSWERED)
			client->frames(client->frames_data, frame);
		return;
	}
	if (client->view) {
		fyai_remote_ui_receive(client->view, frame);
		return;
	}
	if (client->phase == REMOTE_RUNNING) {
		remote_run_output(client, frame);
		return;
	}
	if (!client->stdio) {
		client->failed = true;
		return;
	}
	if (fy_equal(fy_get(frame, "type", ""), "result"))
		client->results++;
	if (fyai_remote_send(client->stdio, frame))
		client->failed = true;
}

static void remote_input(struct jsonrpc_conn *conn, fy_generic frame,
			 void *data)
{
	struct remote_client *client = data;

	(void)conn;
	if (fy_equal(fy_get(frame, "type", ""), "user"))
		client->messages++;
	if (fyai_remote_send(client->peer, frame))
		client->failed = true;
}

/* Read the launch token: 64 characters and a newline on @fd, which closes. */
static int remote_read_token(struct fyai_ctx *ctx, int fd, char token[65])
{
	ssize_t n = 0;
	int i;

	for (i = 0; i < 65; i++) {
		do {
			n = read(fd, token + i, 1);
		} while (n < 0 && errno == EINTR);
		if (n != 1 || token[i] == '\n')
			break;
	}
	close(fd);
	fyai_error_check(ctx, i == 64 && n == 1 && token[64] == '\n', err,
			 "expected a 64-character launch token and a newline");
	token[64] = '\0';
	return 0;
err:
	return -1;
}

/* Serve the loop until the request is answered, the peer goes, or the time is
 * over. */
static int remote_wait(struct remote_client *client)
{
	struct fyai_ctx *ctx = remote_client_ctx(client);
	fyai_event_ms_t deadline = fyai_event_now_ms() + REMOTE_ADMIT_MS;
	int rc;

	while (client->phase == REMOTE_WAITING && !client->failed &&
	       !jsonrpc_conn_closed(client->peer) &&
	       (client->unbounded || fyai_event_now_ms() < deadline) &&
	       !fyai_loop_terminating(ctx->loop) &&
	       !fyai_interrupt_check(ctx)) {
		fyai_event_interrupt_ack(ctx->loop);
		rc = fyai_event_loop_step(fyai_ctx_loop(ctx), 100);
		if (rc < 0)
			return -1;
	}
	return client->phase == REMOTE_ANSWERED && !client->failed ? 0 : -1;
}

/*
 * Send the control request @id with @request and wait for its answer, which
 * is then client->answer. A refusal is reported with the reason it gives.
 */
static int remote_request(struct remote_client *client, const char *id,
			  fy_generic request)
{
	struct fyai_ctx *ctx = remote_client_ctx(client);
	int rc;

	client->phase = REMOTE_WAITING;
	client->answer = fy_invalid;
	client->refusal = NULL;
	client->request_id = id;
	rc = fyai_remote_send(client->peer, fy_mapping(client->gb,
		"type", "control_request", "request_id", id, "request", request));
	fyai_error_check(ctx, !rc, err, "cannot send the request '%s'", id);
	rc = remote_wait(client);
	fyai_error_check(ctx, !rc, err, "the endpoint did not answer the request '%s'",
			 id);
	fyai_error_check(ctx, !client->refusal, err, "%s", client->refusal);
	return 0;
err:
	client->phase = REMOTE_IDLE;
	return -1;
}

#define REMOTE_SSH_SCHEME	"ssh://"

/* The part of @target after ssh://, or NULL when @target is not an ssh target. */
static const char *remote_ssh_rest(const char *target)
{
	size_t n = strlen(REMOTE_SSH_SCHEME);

	return target && !strncmp(target, REMOTE_SSH_SCHEME, n) ? target + n : NULL;
}

#define REMOTE_HTTP_SCHEME	"http://"
#define REMOTE_HTTPS_SCHEME	"https://"

/*
 * The part of @target after http:// or https://, or NULL when @target is
 * neither.
 */
static const char *remote_http_rest(const char *target)
{
	if (!target)
		return NULL;
	if (!strncmp(target, REMOTE_HTTP_SCHEME, strlen(REMOTE_HTTP_SCHEME)))
		return target + strlen(REMOTE_HTTP_SCHEME);
	if (!strncmp(target, REMOTE_HTTPS_SCHEME, strlen(REMOTE_HTTPS_SCHEME)))
		return target + strlen(REMOTE_HTTPS_SCHEME);
	return NULL;
}

/* The directory of http(s)://HOST:PORT/DIR, without its first slash, or NULL. */
static const char *remote_http_dir(const char *target)
{
	const char *rest = remote_http_rest(target), *slash;

	slash = rest ? strchr(rest, '/') : NULL;
	return slash && slash[1] ? slash + 1 : NULL;
}

/* The directory of ssh://[USER@]HOST[:PORT]/DIR, without its first slash, or NULL. */
static const char *remote_ssh_dir(const char *target)
{
	const char *rest = remote_ssh_rest(target), *slash;

	slash = rest ? strchr(rest, '/') : NULL;
	return slash && slash[1] ? slash + 1 : NULL;
}

/*
 * Split the host part of an ssh target into @host (with its user) and @port.
 * The host must be a name that ssh takes as a host and never as an option, so
 * it has no leading '-' and holds only the characters of a host and a user.
 */
static int remote_ssh_split(const char *target, char *host, size_t size,
			    char *port, size_t psize)
{
	const char *rest = remote_ssh_rest(target), *end, *colon, *at;
	size_t n, i;

	if (!rest)
		return -1;
	end = strchr(rest, '/');
	n = end ? (size_t)(end - rest) : strlen(rest);
	at = memchr(rest, '@', n);
	colon = NULL;
	for (i = at ? (size_t)(at - rest) + 1 : 0; i < n; i++)
		if (rest[i] == ':' && !colon)
			colon = rest + i;
	if (colon) {
		if (rest[0] == '[' || (size_t)(n - (colon - rest) - 1) >= psize ||
		    n - (colon - rest) - 1 == 0)
			return -1;
		memcpy(port, colon + 1, n - (colon - rest) - 1);
		port[n - (colon - rest) - 1] = '\0';
		n = colon - rest;
	} else {
		port[0] = '\0';
	}
	if (!n || n >= size || rest[0] == '-')
		return -1;
	memcpy(host, rest, n);
	host[n] = '\0';
	for (i = 0; i < n; i++)
		if (!(isalnum((unsigned char)host[i]) || strchr("._-@%", host[i])))
			return -1;
	for (i = 0; port[i]; i++)
		if (!isdigit((unsigned char)port[i]))
			return -1;
	return 0;
}

/* Start `fyai remote relay URL` for the http:// or https:// target @url. */
static int remote_http_open(struct remote_client *client, const char *url)
{
	static const char *const keep[] = { "FYAI_REMOTE_TOKEN", "FYAI_REMOTE_PIN",
		"FYAI_REMOTE_CA", NULL };
	struct fyai_ctx *ctx = remote_client_ctx(client);
	char *self, *args[5], *base, *slash;
	int rc;

	/* The relay needs the server, not the directory: cut the URL at its path. */
	base = strdup(url);
	fyai_error_check(ctx, base, err, "cannot copy the URL");
	slash = strchr(base + (remote_http_rest(base) - base), '/');
	if (slash)
		*slash = '\0';
	self = realpath(ctx->cfg->argv[0], NULL);
	args[0] = self ? self : ctx->cfg->argv[0];
	args[1] = "remote";
	args[2] = "relay";
	args[3] = base;
	args[4] = NULL;
	rc = fyai_remote_spawn(ctx, args, keep, &client->fd, &client->ssh);
	free(self);
	free(base);
	return rc;
err:
	return -1;
}

/* The most that ssh and the shell of the host may write before the bridge. */
#define REMOTE_SSH_PREAMBLE_MAX	(64u * 1024u)

/*
 * Read from the channel of ssh up to the line "FYAI-BRIDGE NONCE" and drop
 * what came before it on that line and before: a banner, or the output of a
 * login script. One byte at a time, so no byte of a frame is read here. The
 * server speaks only after the client has, so nothing follows the line until
 * the hello.
 */
static int remote_ssh_preamble(struct remote_client *client, const char *nonce)
{
	struct fyai_ctx *ctx = remote_client_ctx(client);
	char marker[64], *text;
	size_t used = 0, len;
	ssize_t n;
	char c;

	len = (size_t)snprintf(marker, sizeof(marker), "FYAI-BRIDGE %s", nonce);
	text = malloc(REMOTE_SSH_PREAMBLE_MAX + 1);
	fyai_error_check(ctx, text, err, "cannot read the start of ssh");
	for (;;) {
		do {
			n = read(client->fd, &c, 1);
		} while (n < 0 && errno == EINTR);
		if (n != 1)
			break;
		/* The line may follow text that had no end, such as a prompt. */
		if (c == '\n' && used >= len &&
		    !memcmp(text + used - len, marker, len)) {
			free(text);
			return 0;
		}
		if (used >= REMOTE_SSH_PREAMBLE_MAX) {
			fyai_error(ctx, "ssh wrote more than %u bytes before the "
				   "bridge: not an fyai bridge", REMOTE_SSH_PREAMBLE_MAX);
			goto err;
		}
		text[used++] = c;
	}
	text[used] = '\0';
	/* A line without its end, such as a prompt, is part of the cause. */
	while (used && (text[used - 1] == '\n' || text[used - 1] == '\r'))
		text[--used] = '\0';
	fyai_error(ctx, "ssh ended before the bridge started%s%s: is fyai on the "
		   "PATH of the host, and does a server run there?",
		   used ? ": " : "", text);
err:
	free(text);
	return -1;
}

/*
 * Start `ssh HOST fyai remote bridge` for @target on one end of a socket pair
 * and keep the other end in @client->fd. The program is $FYAI_SSH, else ssh.
 * The child keeps the agent and the display of ssh and nothing else of the
 * environment that holds a credential.
 */
static int remote_ssh_open(struct remote_client *client, const char *target)
{
	static const char *const keep[] = { "SSH_AUTH_SOCK", "SSH_ASKPASS",
		"SSH_ASKPASS_REQUIRE", "DISPLAY", NULL };
	struct fyai_ctx *ctx = remote_client_ctx(client);
	char host[256], port[8], nonce[33], *args[14];
	unsigned char raw[16];
	const char *program = getenv("FYAI_SSH");
	int rc, n = 0, n2;

	rc = remote_ssh_split(target, host, sizeof(host), port, sizeof(port));
	fyai_error_check(ctx, !rc, err, "'%s' is not an ssh target: use "
			 "ssh://[USER@]HOST[:PORT][/DIR]", target);
	args[n++] = (char *)(program && *program ? program : "ssh");
	args[n++] = "-T";
	if (*port) {
		args[n++] = "-p";
		args[n++] = port;
	}
	args[n++] = "--";
	args[n++] = host;
	args[n++] = "fyai";
	args[n++] = "remote";
	args[n++] = "bridge";
	/* The bridge says this word first, and the client skips what ssh and the
	 * shell of the host wrote before it. */
	fyai_random(raw, sizeof(raw));
	for (n2 = 0; n2 < (int)sizeof(raw); n2++)
		snprintf(nonce + 2 * n2, 3, "%02x", raw[n2]);
	args[n++] = "--nonce";
	args[n++] = nonce;
	args[n] = NULL;
	rc = fyai_remote_spawn(ctx, args, keep, &client->fd, &client->ssh);
	if (rc)
		goto err;
	return remote_ssh_preamble(client, nonce);
err:
	return -1;
}


/*
 * Connect @client to the endpoint at @path: a server of the current user,
 * and with @token_fd, the launch token it asks for.
 */
static int remote_client_open(struct remote_client *client, const char *path,
			      int token_fd)
{
	struct fyai_ctx *ctx = remote_client_ctx(client);
	struct sockaddr_un address = { .sun_family = AF_UNIX };
	char token[65] = { 0 };
	uid_t uid;
	int rc;

	client->fd = -1;
	client->ssh = -1;
	if (token_fd >= 0 && remote_read_token(ctx, token_fd, token))
		return -1;
	if (remote_ssh_rest(path)) {
		/* ssh authenticates the user, and the bridge is the user there. */
		if (remote_ssh_open(client, path))
			goto err;
	} else if (remote_http_rest(path)) {
		/* The relay is the client of the HTTP server, with its token. */
		if (remote_http_open(client, path))
			goto err;
	} else {
		fyai_error_check(ctx, strlen(path) < sizeof(address.sun_path), err,
				 "the socket path '%s' is too long", path);
		memcpy(address.sun_path, path, strlen(path) + 1);
		client->fd = socket(AF_UNIX, SOCK_STREAM, 0);
		rc = fyai_remote_cloexec(client->fd);
		fyai_error_check(ctx, client->fd >= 0 && !rc, err, "socket: %s",
				 strerror(errno));
		rc = connect(client->fd, (struct sockaddr *)&address,
			     sizeof(address));
		fyai_error_check(ctx, !rc, err, "connect '%s': %s", path,
				 strerror(errno));
		rc = fyai_host_peer_uid(client->fd, &uid);
		fyai_error_check(ctx, !rc && uid == geteuid(), err,
				 "the endpoint '%s' does not run as the current user",
				 path);
	}
	client->peer = jsonrpc_conn_socket(fyai_jsonrpc_cfg(ctx), client->fd, 0, "remote", NULL);
	fyai_error_check(ctx, client->peer, err,
			 "cannot open the connection to '%s'", path);
	jsonrpc_conn_expect_close(client->peer);
	rc = jsonrpc_conn_frames(client->peer, remote_output, client);
	fyai_error_check(ctx, !rc, err, "cannot receive frames from '%s'", path);
	if (token_fd >= 0) {
		rc = remote_request(client, "auth", fy_mapping(client->gb,
			"subtype", "fyai_authenticate", "token", token));
		memset(token, 0, sizeof(token));
		fyai_error_check(ctx, !rc, err,
				 "the endpoint refused the launch token, or did not answer");
	}
	return 0;
err:
	memset(token, 0, sizeof(token));
	return -1;
}

/*
 * Make the session a fyai session: tell the server the version of the fyai
 * protocol, and what this program can do. A server of another version refuses,
 * and says which it speaks.
 */
static int remote_hello(struct remote_client *client)
{
	fy_generic features = fy_seq_empty;
	size_t i;

	for (i = 0; i < ARRAY_SIZE(remote_features); i++)
		features = fy_append(client->gb, features,
				     fy_value(client->gb, remote_features[i]));
	if (fyai_jsonrpc_image_feature())
		features = fy_append(client->gb, features,
				     fy_value(client->gb, fyai_jsonrpc_image_feature()));
	return remote_request(client, "hello", fy_mapping(client->gb,
		"subtype", "fyai_hello", "version", VERSION,
		"protocol", FYAI_REMOTE_PROTOCOL, "features", features));
}

/* The most of the standard error of a worker that is kept for a report. */
#define REMOTE_SPLIT_ERR_MAX	4096

/*
 * Create an unlinked temp file fd for worker stderr when memfd is unavailable;
 * readable via pread() like a memfd. Returns fd or -1 on error.
 */
static int remote_unnamed_file(void)
{
	FILE *fp = tmpfile();
	int fd;

	if (!fp)
		return -1;
	fd = fcntl(fileno(fp), F_DUPFD_CLOEXEC, 3);
	fclose(fp);
	return fd;
}

/*
 * Start the worker of a session of this process: a program that speaks the
 * frames of `fyai serve` on a socketpair, with no server between. It has its
 * own session, so no key of the terminal reaches it, and no terminal: its
 * standard error is kept and reported if it fails.
 */
static int remote_split_open(struct remote_client *client)
{
	struct fyai_ctx *ctx = remote_client_ctx(client);
	struct fyai_cfg *cfg = ctx->cfg;
	int sv[2] = { -1, -1 }, err = -1, rc;
	char **args = NULL, *self = NULL;
	const char *word;
	size_t n = 0, i = 0;
	pid_t pid;

	self = realpath(cfg->argv[0], NULL);
	fyai_error_check(ctx, self || !strchr(cfg->argv[0], '/'), out,
			 "cannot resolve the executable '%s': %s", cfg->argv[0],
			 strerror(errno));
	args = calloc(cfg->remote_globals + 10, sizeof(*args));
	fyai_error_check(ctx, args, out, "cannot allocate the arguments of a worker");
	args[n++] = self ? self : (char *)cfg->argv[0];
	fy_foreach(word, cfg->remote_args) {
		if (i++ >= cfg->remote_globals)
			break;
		args[n++] = (char *)word;
	}
	if (cfg->bootstrap_confirmed)
		args[n++] = "--bootstrap";
	if (client->resume_branch) {
		args[n++] = "-b";
		args[n++] = (char *)client->resume_branch;
	} else if (client->picker && !ctx->bstate->session_unstored) {
		/* The picker is of the branch that HEAD names, as it is of a
		 * local session, where the options that change the
		 * configuration apply. */
		args[n++] = "-b";
		args[n++] = (char *)fyai_ctx_branch(ctx);
	}
	args[n++] = "claude-sdk";
	args[n++] = "--remote-worker";
	args[n++] = "--session-type";
	args[n++] = "fyai";
	/* A session with no name starts as a local one does. */
	args[n++] = "--local-session";
	rc = fyai_remote_socketpair(SOCK_STREAM, sv);
	fyai_error_check(ctx, !rc, out, "cannot make the channel of a worker: %s",
			 strerror(errno));
	if (fyai_memfd_available())
		err = fyai_memfd("fyai-worker-error", true);
	/* Fall back to an unlinked temp file when memfd is unavailable. */
	if (err < 0)
		err = remote_unnamed_file();
	if (err < 0)
		err = open("/dev/null", O_WRONLY | O_CLOEXEC);
	fyai_error_check(ctx, err >= 0, out,
			 "cannot keep the standard error of a worker: %s",
			 strerror(errno));
	pid = fork();
	fyai_error_check(ctx, pid >= 0, out, "cannot fork a worker: %s",
			 strerror(errno));
	if (!pid) {
		if ((cfg->project && chdir(cfg->project)) || setsid() < 0 ||
		    dup2(sv[1], STDIN_FILENO) < 0 ||
		    dup2(sv[1], STDOUT_FILENO) < 0 ||
		    dup2(err, STDERR_FILENO) < 0)
			_exit(126);
		/* A session in a view keeps the arena of the view, which the
		 * options that the worker takes name by descriptor. */
		if (cfg->view.arena_fd >= 0 && fyai_fsview_arena_pass(&cfg->view))
			_exit(126);
		fyai_close_fds_except(STDERR_FILENO + 1, cfg->view.arena_fd);
		fyai_loop_restore_signal_mask(ctx->loop);
		signal(SIGPIPE, SIG_DFL);
		execvp(args[0], args);
		_exit(127);
	}
	fyai_diag_tracef("spawn", "worker, pid %ld", (long)pid);
	client->split = true;
	client->ssh = pid;
	client->fd = sv[0];
	client->worker_err = err;
	sv[0] = -1;
	err = -1;
	client->peer = jsonrpc_conn_socket(fyai_jsonrpc_cfg(ctx), client->fd, 0, "remote worker", NULL);
	fyai_error_check(ctx, client->peer, out, "cannot open the channel of a worker");
	jsonrpc_conn_expect_close(client->peer);
	/* Both peers use this program and support images from startup. */
	(void)jsonrpc_conn_set_image(client->peer);
	rc = jsonrpc_conn_frames(client->peer, remote_output, client);
	fyai_error_check(ctx, !rc, out, "cannot receive frames from the worker");
	free(args);
	free(self);
	close(sv[1]);
	return 0;
out:
	free(args);
	free(self);
	if (sv[0] >= 0)
		close(sv[0]);
	if (sv[1] >= 0)
		close(sv[1]);
	if (err >= 0)
		close(err);
	return -1;
}

/*
 * A worker in debug mode reports its transitions on its standard error. The
 * client writes them as they come, as a local session does.
 */
static void remote_split_forward(struct remote_client *client)
{
	struct fyai_ctx *ctx = remote_client_ctx(client);
	char text[REMOTE_SPLIT_ERR_MAX];
	ssize_t got;

	if (client->worker_err < 0 || !ctx->cfg->debug)
		return;
	while ((got = pread(client->worker_err, text, sizeof(text),
			    client->worker_err_off)) > 0) {
		client->worker_err_off += got;
		(void)fyai_sink_write(ctx->out->sink, FYAI_SINK_DIAG, text,
				      (size_t)got);
	}
}

/*
 * Wait for the worker that ended with the channel, and report what it wrote
 * to its standard error: a notice when it ended well, else an error.
 */
static void remote_split_reap(struct remote_client *client)
{
	struct fyai_ctx *ctx = remote_client_ctx(client);
	char text[REMOTE_SPLIT_ERR_MAX + 1];
	int status = 0, rc;
	ssize_t got = 0;

	if (client->ssh > 0 && !client->released) {
		do {
			rc = waitpid(client->ssh, &status, 0);
		} while (rc < 0 && errno == EINTR);
		if (rc < 0)
			status = 0;
	}
	client->ssh = -1;
	if (client->released) {
		/* Worker continues under the server; drop our stderr handle. */
		if (client->worker_err >= 0)
			close(client->worker_err);
		client->worker_err = -1;
		return;
	}
	if (client->worker_err >= 0) {
		got = pread(client->worker_err, text, REMOTE_SPLIT_ERR_MAX,
			    client->worker_err_off);
		close(client->worker_err);
	}
	client->worker_err = -1;
	if (got < 0)
		got = 0;
	text[got] = '\0';
	if (!status) {
		if (got)
			fyai_notice(ctx, "%s", text);
		return;
	}
	if (WIFEXITED(status) && WEXITSTATUS(status) == FYAI_WORKER_EXIT_ENDED) {
		ctx->cfg->exit_status = EXIT_FAILURE;
		fyai_error(ctx, "the session was ended from outside it (session kill, "
			   "or a signal to its worker)");
	} else if (WIFEXITED(status)) {
		if (WEXITSTATUS(status) == FYAI_WORKER_EXIT_SESSION)
			ctx->cfg->exit_status = EXIT_FAILURE;
		fyai_error(ctx, "the worker ended with status %d%s%s",
			   WEXITSTATUS(status), got ? ": " : "", text);
	}
	else
		fyai_error(ctx, "the worker ended on signal %d%s%s",
			   WTERMSIG(status), got ? ": " : "", text);
}

static void remote_client_close(struct remote_client *client)
{
	fyai_event_interrupt_ack(remote_client_ctx(client)->loop);
	jsonrpc_conn_destroy(client->stdio);
	client->stdio = NULL;
	jsonrpc_conn_destroy(client->peer);
	client->peer = NULL;
	if (client->fd >= 0)
		close(client->fd);
	client->fd = -1;
	if (client->split)
		remote_split_reap(client);
	else if (client->ssh > 0) {
		/* The end of the channel ends the bridge, and ssh with it. */
		kill(client->ssh, SIGTERM);
		while (waitpid(client->ssh, NULL, 0) < 0 && errno == EINTR)
			;
	}
	client->ssh = -1;
}

int fyai_cmd_remote_connect_prepare(struct fyai_cfg *cfg, fy_generic args)
{
	/* The client of a session, unless SDK frames go on standard I/O. Its
	 * display takes the configuration that the worker sends. */
	cfg->interactive = fy_is_invalid(fy_get(args, "protocol", fy_invalid));
	return 0;
}

/* Send fyai_quit to the split worker and flush outbound bytes (up to 2s). */
static void remote_quit_send(struct remote_client *client)
{
	struct fyai_ctx *ctx = remote_client_ctx(client);
	fyai_event_ms_t deadline = fyai_event_now_ms() + 2000;

	if (fyai_remote_send(client->peer, fy_mapping(client->gb, "type",
			"control_request", "request_id", "quit", "request",
			fy_mapping(client->gb, "subtype", "fyai_quit"))))
		return;
	while (jsonrpc_conn_has_output(client->peer) &&
	       !jsonrpc_conn_closed(client->peer) && fyai_event_now_ms() < deadline)
		if (fyai_event_loop_step(fyai_ctx_loop(ctx), 100) < 0)
			break;
}

/*
 * Print a post-exit summary of backgrounded/server-held sessions (excluding
 * this client's own exiting worker @own). Called after the TUI closes so the
 * output remains visible on the terminal.
 */
static void remote_kept_report(struct fyai_ctx *ctx, const char *left,
			       bool parked, pid_t own)
{
	struct fy_generic_builder *gb;
	fy_generic sessions, session, branch, list = fy_string("");
	size_t n = 0;

	if (left)
		(void)fyai_result(ctx, parked ?
				  "%s is parked at a server: fyai resume joins it; "
				  "fyai serve stop ends it\n" :
				  "%s continues in the background: fyai resume shows "
				  "it while it runs\n", left);
	gb = fy_generic_builder_create(NULL);
	if (!gb)
		return;
	sessions = fyai_remote_live_sessions(ctx, gb);
	fy_foreach(session, sessions) {
		branch = fy_get(session, "branch", fy_invalid);
		/* Exclude our exiting worker (listed until it exits). */
		if (!fy_is_string(branch) ||
		    (left && fy_equal(branch, left)) ||
		    (own > 0 && fy_get(session, "pid", 0LL) == (long long)own))
			continue;
		if (n++ < 4)
			list = fy_stringf(gb, "%s%s%s (%s)", fy_castp(&list, ""),
					  n > 1 ? ", " : "", fy_castp(&branch, ""),
					  fyai_remote_live_state(session));
	}
	if (n > 4)
		list = fy_stringf(gb, "%s and %zu more", fy_castp(&list, ""),
				  n - 4);
	if (n)
		(void)fyai_result(ctx, "%s%zu session%s keep%s running at the "
				  "server: %s\nfyai resume joins one; fyai session "
				  "list shows them; fyai serve stop ends them\n",
				  left ? "also " : "", n, n == 1 ? "" : "s",
				  n == 1 ? "s" : "", fy_castp(&list, ""));
	fy_generic_builder_destroy(gb);
}

/* Run the full-screen client until the user detaches or the worker goes. */
static int remote_view_run(struct remote_client *client, bool watch)
{
	struct fyai_ctx *ctx = remote_client_ctx(client);
	char *left;
	bool parked;
	int rc = 0;

	client->view = fyai_remote_ui_open(ctx, client->peer);
	if (!client->view)
		return -1;
	fyai_remote_ui_watch(client->view, watch);
	if (client->picker)
		fyai_remote_ui_resume(client->view, client->picker_all);
	while (!client->failed && !jsonrpc_conn_closed(client->peer) &&
	       !fyai_loop_terminating(ctx->loop)) {
		rc = fyai_remote_ui_step(client->view);
		if (rc)
			break;
		remote_split_forward(client);
		rc = fyai_event_loop_step(fyai_ctx_loop(ctx), -1);
		if (rc < 0)
			break;
	}
	client->released = fyai_remote_ui_released(client->view);
	/*
	 * Explicit quit and SIGTERM end the split worker. A terminal hangup
	 * lets the worker hand off to a server.
	 */
	if (client->split && !client->released &&
	    (rc == 1 || fyai_loop_terminate_signo(ctx->loop) == SIGTERM))
		remote_quit_send(client);
	left = fyai_remote_ui_take_left(client->view, &parked);
	fyai_remote_ui_close(client->view);
	client->view = NULL;
	if (rc >= 0 && !client->failed && (left || rc == 1))
		remote_kept_report(ctx, left, parked,
				   client->split && !client->released ? client->ssh : 0);
	free(left);
	if (rc < 0 || client->failed)
		return -1;
	/*
	 * Reap the split worker first so its exit status/stderr is recorded as
	 * the primary diagnostic before the generic disconnect error.
	 */
	if (rc != 1 && !fyai_loop_terminating(ctx->loop) && client->split)
		remote_split_reap(client);
	fyai_error_check(ctx, rc == 1 || fyai_loop_terminating(ctx->loop), err,
			 "the endpoint closed the connection");
	return 0;
err:
	return -1;
}

/* Carry SDK frames between standard input and output and the endpoint. */
static int remote_sdk_run(struct remote_client *client, const char *path)
{
	struct fyai_ctx *ctx = remote_client_ctx(client);
	struct fyai_event_loop *loop = fyai_ctx_loop(ctx);
	bool input_ended = false;
	int rc;

	client->stdio = jsonrpc_conn_stdio(fyai_jsonrpc_cfg(ctx), STDOUT_FILENO, STDIN_FILENO, 0,
					   "remote SDK", NULL);
	fyai_error_check(ctx, client->stdio, err,
			 "cannot open standard input and output");
	jsonrpc_conn_expect_close(client->stdio);
	rc = jsonrpc_conn_frames(client->stdio, remote_input, client);
	fyai_error_check(ctx, !rc, err, "cannot read standard input");
	/*
	 * The end of the input is the end of the requests, as it is for the
	 * CLI: the answers to them still come. The write side closes when
	 * each message has its result, and the server then closes.
	 */
	while (!client->failed && !jsonrpc_conn_closed(client->peer) &&
	       !fyai_loop_terminating(ctx->loop) && !fyai_interrupt_check(ctx)) {
		fyai_event_interrupt_ack(ctx->loop);
		if (!input_ended && jsonrpc_conn_closed(client->stdio) &&
		    !jsonrpc_conn_has_output(client->peer) &&
		    client->results >= client->messages) {
			shutdown(client->fd, SHUT_WR);
			input_ended = true;
		}
		rc = fyai_event_loop_step(loop, -1);
		fyai_error_check(ctx, rc >= 0, err,
				 "the event loop of the connection stopped");
	}
	while (!client->failed && jsonrpc_conn_has_output(client->stdio)) {
		rc = fyai_event_loop_step(loop, -1);
		fyai_error_check(ctx, rc >= 0, err,
				 "the event loop of the connection stopped");
	}
	fyai_error_check(ctx, !client->failed, err,
			 "the connection to '%s' failed", path);
	return 0;
err:
	return -1;
}

static char *remote_session_endpoint(struct fyai_ctx *ctx);
static int remote_session_project(struct remote_client *client);

int fyai_cmd_remote_connect(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	struct remote_client client = { .ctx = ctx, .gb = call->gb, .fd = -1 };
	/* The branch is the global option: -b, else $FYAI_BRANCH. */
	const char *branch = ctx->cfg->branch_explicit ? ctx->cfg->branch : NULL;
	fy_generic request;
	char *path = NULL;
	bool watch, last;
	int rc = -1;

	(void)result;
	watch = fyai_cmd_arg_bool(call, "watch");
	last = fyai_cmd_arg_bool(call, "last");
	fyai_error_check(ctx, !(last && branch), out,
			 "--last and -b name the session twice");
	fyai_error_check(ctx, !watch || ((branch || last) &&
			 !fyai_cmd_arg_str(call, "protocol")), out,
			 "--watch needs -b or --last and the full-screen client");
	/*
	 * Connect to this project's server or nearest running ancestor server;
	 * if none is up, fall back to the local socket path so the connect
	 * error reports the expected path.
	 */
	path = fyai_cmd_arg_str(call, "socket") ? NULL : remote_session_endpoint(ctx);
	if (!path)
		path = fyai_remote_socket_path(ctx, fyai_cmd_arg_str(call, "socket"),
					       false, false);
	if (!path)
		goto out;
	rc = remote_client_open(&client, path, fy_get(call->args, "token_fd", -1));
	/* SDK frames make an SDK session; the full-screen client is fyai. */
	if (!rc && !fyai_cmd_arg_str(call, "protocol"))
		rc = remote_hello(&client);
	if (!rc && !fyai_cmd_arg_str(call, "protocol") && !fyai_cmd_arg_str(call, "socket"))
		rc = remote_session_project(&client);
	if (rc)
		goto out;
	if (branch || last) {
		request = fy_mapping(call->gb, "subtype", "fyai_session_attach",
				     "watch", watch);
		request = branch ? fy_assoc(call->gb, request, "branch", branch) :
			fy_assoc(call->gb, request, "resume",
				 fy_mapping(call->gb, "last", true));
		rc = remote_request(&client, "attach", request);
		if (rc) {
			fyai_error(ctx, "cannot %s the session of %s",
				   watch ? "watch" : "attach",
				   branch ? branch : "--last");
			goto out;
		}
	}
	if (!fyai_cmd_arg_str(call, "protocol"))
		rc = remote_view_run(&client, watch);
	else
		rc = remote_sdk_run(&client, path);
out:
	remote_client_close(&client);
	free(path);
	return rc ? -1 : 0;
}

/* Maximum wait for server shutdown after `fyai serve stop`, in ms. */
#define REMOTE_STOP_WAIT_MS	15000

/*
 * Wait for server shutdown to complete: socket @path unlinked (after all
 * workers exit and logs flush) and process @pid exited (which may lag under
 * leak-checking builds). The server replies to stop before terminating
 * workers, so returning immediately would race with shutdown I/O.
 */
static int remote_stop_wait(struct fyai_ctx *ctx, const char *path, pid_t pid)
{
	fyai_event_ms_t deadline = fyai_event_now_ms() + REMOTE_STOP_WAIT_MS;
	struct timespec nap = { .tv_nsec = 5 * 1000 * 1000 };

	while (!access(path, F_OK) || (pid > 1 && !fyai_host_process_exited(pid))) {
		if (fyai_event_now_ms() >= deadline) {
			fyai_error(ctx, "the server at '%s' did not stop in %d "
				   "seconds", path, REMOTE_STOP_WAIT_MS / 1000);
			return -1;
		}
		nanosleep(&nap, NULL);
	}
	return 0;
}

/*
 * Send server control request @subtype and return its response in *@result.
 * When @wait is true, block until the server socket and process exit.
 */
static int remote_server_ask(struct fyai_cmd_call *call, const char *subtype,
			     bool wait, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	struct remote_client client = { .ctx = ctx, .gb = call->gb, .fd = -1 };
	char *path;
	int rc = -1;

	path = fyai_remote_socket_path(ctx, fyai_cmd_arg_str(call, "socket"),
				  fyai_cmd_arg_bool(call, "projects"), false);
	if (!path)
		return -1;
	if (!remote_client_open(&client, path, -1) && !remote_hello(&client))
		rc = remote_request(&client, "server", fy_mapping(call->gb,
				    "subtype", subtype));
	if (!rc)
		*result = client.answer;
	remote_client_close(&client);
	if (!rc && wait)
		rc = remote_stop_wait(ctx, path,
				      (pid_t)fy_get(*result, "pid", 0LL));
	free(path);
	return rc;
}

int fyai_cmd_remote_serve_stop(struct fyai_cmd_call *call, fy_generic *result)
{
	return remote_server_ask(call, "fyai_server_stop", true, result);
}

int fyai_cmd_remote_serve_status(struct fyai_cmd_call *call, fy_generic *result)
{
	return remote_server_ask(call, "fyai_server_status", false, result);
}

/* Send what standard input gives to the command at the server. */
static enum fyai_event_action remote_run_stdin(const struct fyai_event *ev)
{
	struct remote_client *client = ev->userdata;
	char buf[16384];
	ssize_t n;

	n = read(STDIN_FILENO, buf, sizeof(buf));
	if (n < 0 && (errno == EAGAIN || errno == EINTR))
		return FYAIEA_CONTINUE;
	if (n <= 0) {
		client->input = NULL;
		fyai_event_source_remove(ev->src);
		if (fyai_remote_send(client->peer, fy_mapping(client->gb, "type", "fyai",
				"subtype", "stdin", "closed", true)))
			client->failed = true;
		return FYAIEA_CONTINUE;
	}
	if (fyai_remote_send(client->peer, fy_mapping(client->gb, "type", "fyai",
			"subtype", "stdin",
			"data", fy_gb_string_size_create(client->gb, buf, (size_t)n))))
		client->failed = true;
	return FYAIEA_CONTINUE;
}

/* Send the file on standard input to the command at the server, and its end. */
static int remote_run_file(struct remote_client *client)
{
	char buf[16384];
	ssize_t n;

	for (;;) {
		n = read(STDIN_FILENO, buf, sizeof(buf));
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0)
			return -1;
		if (fyai_remote_send(client->peer, n ?
				fy_mapping(client->gb, "type", "fyai", "subtype", "stdin",
					   "data", fy_gb_string_size_create(client->gb,
									    buf, (size_t)n)) :
				fy_mapping(client->gb, "type", "fyai", "subtype", "stdin",
					   "closed", true)))
			return -1;
		if (!n)
			return 0;
	}
}

/*
 * Run the command line of --remote at the server and present its output.
 * Its exit status is the exit status of this process. ^C goes to the command.
 */
static int remote_command_run(struct remote_client *client)
{
	struct fyai_ctx *ctx = remote_client_ctx(client);
	struct fyai_cfg *cfg = ctx->cfg;
	bool input = false, stream = false;
	struct stat st;
	int rc;

	/*
	 * A pipe or a socket is read as it comes, and a file whole; a terminal
	 * or a device gives the command no input.
	 */
	if (!terminal_is_tty(STDIN_FILENO) && !fstat(STDIN_FILENO, &st)) {
		stream = S_ISFIFO(st.st_mode) || S_ISSOCK(st.st_mode);
		input = stream || S_ISREG(st.st_mode);
	}

	rc = remote_request(client, "run", fy_mapping(client->gb,
		"subtype", "fyai_run", "args", cfg->remote_args, "stdin", input,
		"cols", (long long)(ctx->tty->stdout_tty ? ctx->tty->cols : 0)));
	if (rc)
		return -1;
	client->phase = REMOTE_RUNNING;
	if (stream) {
		rc = fyai_event_add_fd(fyai_ctx_loop(ctx), STDIN_FILENO, FYAIEV_READ,
				       remote_run_stdin, client, &client->input);
		fyai_error_check(ctx, !rc, err, "cannot read standard input");
	} else if (input) {
		rc = remote_run_file(client);
		fyai_error_check(ctx, !rc, err, "cannot send standard input");
	}
	while (client->phase != REMOTE_ENDED && !client->failed &&
	       !jsonrpc_conn_closed(client->peer) && !fyai_loop_terminating(ctx->loop)) {
		if (fyai_interrupt_check(ctx)) {
			fyai_event_interrupt_ack(ctx->loop);
			if (fyai_remote_send(client->peer, fy_mapping(client->gb,
					"type", "fyai", "subtype", "signal",
					"signal", "INT")))
				client->failed = true;
		}
		rc = fyai_event_loop_step(fyai_ctx_loop(ctx), -1);
		fyai_error_check(ctx, rc >= 0, err,
				 "the event loop of the connection stopped");
	}
	fyai_event_source_remove(client->input);
	client->input = NULL;
	fyai_sink_flush(ctx->out->sink);
	fyai_error_check(ctx, client->phase == REMOTE_ENDED, err, "the server ended the command "
			 "without its exit status");
	cfg->exit_status = client->status;
	return 0;
err:
	fyai_event_source_remove(client->input);
	client->input = NULL;
	return -1;
}

/*
 * The arguments of `resume` when the words of --remote are that command, else
 * fy_invalid. It is interactive: the server selects its branch, and this
 * process shows the session.
 */
static fy_generic remote_run_resume(struct fyai_cfg *cfg)
{
	struct fyai_cmd_parsed parsed;
	const char **words;
	size_t i, n = fy_len(cfg->remote_args) - cfg->remote_globals;
	fy_generic first;
	int rc;

	first = fy_get_at(cfg->remote_args, cfg->remote_globals, fy_invalid);
	if (!n || !fyai_cmd_is_verb(fy_castp(&first, "")))
		return fy_invalid;
	words = fy_gb_alloc(cfg->gb, n * sizeof(*words), _Alignof(const char *));
	if (!words)
		return fy_invalid;
	for (i = 0; i < n; i++)
		words[i] = fy_get_at(cfg->remote_args, cfg->remote_globals + i, "");
	memset(&parsed, 0, sizeof(parsed));
	rc = fyai_cmd_parse(fyai_cmd_registry(), fyai_cfg_diag(cfg), cfg->gb, FYAI_CMD_CLI, n, words, NULL, NULL, &parsed);
	if (rc || parsed.help || !parsed.path || strcmp(parsed.path, "resume"))
		return fy_invalid;
	return parsed.args;
}

int fyai_cmd_remote_run_prepare(struct fyai_cfg *cfg, fy_generic args)
{
	(void)args;
	fyai_cfg_error_check(cfg, cfg->remote, err, "remote run: give the command "
			     "line to the global option --remote");
	cfg->remote_resume = remote_run_resume(cfg);
	/* With no command line, the session is interactive, as it is here. */
	if (fy_is_valid(cfg->remote_resume) ||
	    (!cfg->remote_words && (cfg->interactive || terminal_is_tty(STDIN_FILENO))))
		cfg->interactive = true;
	return 0;
err:
	return -1;
}

/*
 * Return the socket path of the nearest ancestor project above @dir (NULL for
 * cwd) with a server socket, or NULL (doc/fyai-fleet-sdd.md, section 5.2).
 * Caller frees.
 */
static char *remote_parent_socket(const char *dir)
{
	char *root, *parent, *path = NULL;
	struct stat st;

	root = dir ? fyai_fleet_project_of(dir) : fyai_discover_project_root();
	while (root) {
		parent = fyai_fleet_parent(root);
		free(root);
		root = parent;
		if (!root || asprintf(&path, "%s/.fyai/unix/remote.sock", root) < 0) {
			path = NULL;
			break;
		}
		if (!stat(path, &st) && S_ISSOCK(st.st_mode))
			break;
		free(path);
		path = NULL;
	}
	free(root);
	return path;
}

/*
 * Resolve --remote TARGET: explicit socket, or for "." the project server (if
 * --project is unset), nearest ancestor server, or the user-level server
 * socket.
 */
static char *remote_run_endpoint(struct fyai_ctx *ctx)
{
	struct fyai_cfg *cfg = ctx->cfg;
	struct stat st;
	char *path;

	if (cfg->remote_socket)
		return fyai_remote_socket_path(ctx, cfg->remote_socket, false, false);
	if (!cfg->project) {
		path = fyai_remote_socket_path(ctx, NULL, false, false);
		if (!path || (!stat(path, &st) && S_ISSOCK(st.st_mode)))
			return path;
		free(path);
		path = remote_parent_socket(NULL);
		if (path)
			return path;
	}
	return fyai_remote_socket_path(ctx, NULL, true, false);
}

/* An interactive session whose worker is a child of this process. */
static int remote_split_run(struct fyai_cmd_call *call)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	struct fyai_cfg *cfg = ctx->cfg;
	struct remote_client client = { .ctx = ctx, .gb = call->gb, .fd = -1,
		.ssh = -1, .worker_err = -1 };
	char cwd[PATH_MAX], *last = NULL;
	int rc = -1;

	fyai_error_check(ctx, cfg->interactive, out,
			 "--split runs an interactive session: give no command line");
	if (fy_is_valid(cfg->remote_resume)) {
		/* The session is the one of the worker; with none, the client
		 * shows the picker over what the worker knows. */
		client.resume_branch = fy_get(cfg->remote_resume, "session",
					      (const char *)NULL);
		/* --last names the session that a local resume takes. */
		if (!client.resume_branch &&
		    fy_get(cfg->remote_resume, "last", false)) {
			fyai_error_check(ctx, getcwd(cwd, sizeof(cwd)), out,
					 "resume: cannot read the current directory");
			last = fyai_peek_branch_pick(NULL, cfg->root_spec, cwd,
				fy_get(cfg->remote_resume, "all", false), NULL);
			fyai_error_check(ctx, last, out,
				fy_get(cfg->remote_resume, "all", false) ?
				"resume: no resumable session; run fyai to start one" :
				"resume: no resumable session started in this "
				"directory; use --all, or run fyai to start one");
			client.resume_branch = last;
		}
		client.picker = !client.resume_branch;
		client.picker_all = fy_get(cfg->remote_resume, "all", false);
		/*
		 * Attach to an existing live session instead of spawning a
		 * duplicate worker; main() execs the client for attach_branch.
		 */
		if (client.resume_branch &&
		    fyai_remote_session_live(ctx, client.resume_branch)) {
			cfg->attach_branch = strdup(client.resume_branch);
			fyai_error_check(ctx, cfg->attach_branch, out,
					 "cannot keep the name of the session");
			rc = 0;
			goto out;
		}
	}
	/* Confirm storage bootstrap before spawning a headless worker. */
	if (fyai_storage_bootstrap_confirm(ctx))
		goto out;
	if (remote_split_open(&client))
		goto out;
	rc = remote_view_run(&client, false);
out:
	remote_client_close(&client);
	free(last);
	return rc ? -1 : 0;
}

int fyai_cmd_remote_run(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	struct fyai_cfg *cfg = ctx->cfg;
	struct remote_client client = { .ctx = ctx, .gb = call->gb, .fd = -1 };
	fy_generic request, globals = fy_seq_empty;
	const char *project;
	char *path = NULL, *cwd = NULL;
	size_t i;
	int rc = -1;

	(void)result;
	if (cfg->split)
		return remote_split_run(call);
	path = remote_run_endpoint(ctx);
	if (!path)
		goto out;
	/* At an ssh target the directory is the project there, never ours. */
	project = cfg->project ? cfg->project : remote_ssh_dir(path);
	fyai_error_check(ctx, project || !remote_ssh_rest(path), out,
			 "an ssh target needs a directory: ssh://HOST/DIR, or --project");
	/* So at an http target. */
	if (!project)
		project = remote_http_dir(path);
	fyai_error_check(ctx, project || !remote_http_rest(path), out,
			 "an http target needs a directory: http://HOST:PORT/DIR, or --project");
	cwd = project ? NULL : getcwd(NULL, 0);
	fyai_error_check(ctx, project || cwd, out,
			 "cannot read the current directory: %s", strerror(errno));
	if (remote_client_open(&client, path, -1) || remote_hello(&client))
		goto out;
	/* The directory to work in, which also names the project. */
	rc = remote_request(&client, "project", fy_mapping(call->gb,
		"subtype", "fyai_project", "path", project ? project : cwd));
	if (rc)
		goto out;
	if (!cfg->interactive) {
		rc = remote_command_run(&client);
		goto out;
	}
	/* An interactive session: the global options start its worker. */
	for (i = 0; i < cfg->remote_globals; i++)
		globals = fy_append(call->gb, globals,
				    fy_get_at(cfg->remote_args, i, fy_invalid));
	request = fy_mapping(call->gb, "subtype", "fyai_session_attach",
			     "args", globals);
	if (fy_is_valid(cfg->remote_resume))
		request = fy_assoc(call->gb, request, "resume", cfg->remote_resume);
	else if (cfg->branch)
		request = fy_assoc(call->gb, request, "branch", cfg->branch);
	rc = remote_request(&client, "attach", request);
	if (!rc)
		rc = remote_view_run(&client, false);
out:
	remote_client_close(&client);
	free(cwd);
	free(path);
	return rc ? -1 : 0;
}

/*
 * The bridge of an ssh target: relay standard input and output to the
 * endpoint of the server here, byte for byte. The hello, the images and the
 * frames pass through it unread, so it knows no protocol.
 */
int fyai_cmd_remote_bridge(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	struct sockaddr_un address = { .sun_family = AF_UNIX };
	struct pollfd pfd[2];
	const char *nonce = fyai_cmd_arg_str(call, "nonce");
	char buffer[65536], *path;
	ssize_t got, put, written;
	bool in_open = true;
	int fd = -1, rc = -1;
	size_t off;

	(void)result;
	path = fyai_cmd_arg_str(call, "socket") ?
		fyai_remote_socket_path(ctx, fyai_cmd_arg_str(call, "socket"),
					false, false) :
		remote_run_endpoint(ctx);
	if (!path)
		return -1;
	fyai_error_check(ctx, strlen(path) < sizeof(address.sun_path), out,
			 "the socket path '%s' is too long", path);
	memcpy(address.sun_path, path, strlen(path) + 1);
	fd = socket(AF_UNIX, SOCK_STREAM, 0);
	fyai_error_check(ctx, fd >= 0, out, "socket: %s", strerror(errno));
	rc = connect(fd, (struct sockaddr *)&address, sizeof(address));
	fyai_error_check(ctx, !rc, out, "no fyai server at '%s': %s; start one "
			 "with fyai serve", path, strerror(errno));
	rc = -1;
	if (nonce) {
		for (off = 0; nonce[off]; off++)
			fyai_error_check(ctx, off < 64 && isxdigit((unsigned char)nonce[off]),
					 out, "the nonce is up to 64 hexadecimal digits");
		fyai_error_check(ctx, off, out, "the nonce is empty");
		/* The first words on standard output: the client waits for them. */
		put = snprintf(buffer, sizeof(buffer), "FYAI-BRIDGE %s\n", nonce);
		written = write(STDOUT_FILENO, buffer, put);
		fyai_error_check(ctx, written == put, out,
				 "write to the client: %s", strerror(errno));
	}
	signal(SIGPIPE, SIG_IGN);
	for (;;) {
		pfd[0] = (struct pollfd){ .fd = in_open ? STDIN_FILENO : -1,
					  .events = POLLIN };
		pfd[1] = (struct pollfd){ .fd = fd, .events = POLLIN };
		if (poll(pfd, 2, -1) < 0) {
			if (errno == EINTR)
				continue;
			fyai_error(ctx, "poll: %s", strerror(errno));
			break;
		}
		if (pfd[0].revents) {
			got = read(STDIN_FILENO, buffer, sizeof(buffer));
			if (got <= 0) {
				/* The client has no more to say; the server answers. */
				in_open = false;
				shutdown(fd, SHUT_WR);
			}
			for (off = 0; got > 0 && off < (size_t)got; off += put) {
				put = write(fd, buffer + off, got - off);
				if (put < 0 && errno == EINTR)
					put = 0;
				fyai_error_check(ctx, put >= 0, out,
						 "write to the server: %s",
						 strerror(errno));
			}
		}
		if (pfd[1].revents) {
			got = read(fd, buffer, sizeof(buffer));
			if (got < 0 && errno == EINTR)
				continue;
			if (got <= 0) {
				rc = 0;
				break;
			}
			for (off = 0; off < (size_t)got; off += put) {
				put = write(STDOUT_FILENO, buffer + off, got - off);
				if (put < 0 && errno == EINTR)
					put = 0;
				fyai_error_check(ctx, put >= 0, out,
						 "write to the client: %s",
						 strerror(errno));
			}
		}
	}
out:
	if (fd >= 0)
		close(fd);
	free(path);
	return rc;
}

/* ---- background sessions ----------------------------------------------- */

/* Path to the `.live` session record for @socket, or NULL on OOM. */
char *fyai_remote_record_path(const char *socket)
{
	char *path;

	return asprintf(&path, "%s.live", socket) < 0 ? NULL : path;
}

/*
 * Read live sessions from the `.live` JSON record at @path (takes ownership
 * and frees @path) without connecting to the server. Unlinks stale records
 * whose PID no longer exists. Returns a sequence of session mappings in @gb,
 * or fy_seq_empty.
 */
static fy_generic remote_record_sessions(char *path, struct fy_generic_builder *gb)
{
	fy_generic doc, pid;
	char *text = NULL;
	struct stat st;
	ssize_t n;
	int fd = -1;

	if (!path)
		goto none;
	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0 || fstat(fd, &st) || st.st_size <= 0 || st.st_size > (1 << 20))
		goto none;
	text = calloc(1, (size_t)st.st_size + 1);
	if (!text)
		goto none;
	n = read(fd, text, (size_t)st.st_size);
	if (n != st.st_size)
		goto none;
	doc = fyut_parse_json_string_size(gb, text, (size_t)n);
	pid = fy_get(doc, "pid", fy_invalid);
	if (!fy_is_mapping(doc) || !fy_is_int(pid))
		goto none;
	if (kill((pid_t)fy_get(doc, "pid", 0LL), 0) && errno == ESRCH) {
		unlink(path);
		goto none;
	}
	close(fd);
	free(text);
	free(path);
	return fy_get(doc, "sessions", fy_seq_empty);
none:
	if (fd >= 0)
		close(fd);
	free(text);
	free(path);
	return fy_seq_empty;
}

fy_generic fyai_remote_live_sessions(struct fyai_ctx *ctx,
				     struct fy_generic_builder *gb)
{
	char *socket, *path = NULL;

	socket = fyai_remote_socket_path(ctx, NULL, false, false);
	if (socket)
		path = fyai_remote_record_path(socket);
	free(socket);
	return remote_record_sessions(path, gb);
}

fy_generic fyai_remote_project_sessions(const char *root,
					struct fy_generic_builder *gb)
{
	char *path;

	if (asprintf(&path, "%s/.fyai/unix/remote.sock.live", root) < 0)
		path = NULL;
	return remote_record_sessions(path, gb);
}

const char *fyai_remote_live_state(fy_generic session)
{
	return fy_get(session, "waiting", false) ? "waiting" :
	       fy_get(session, "busy", false) ? "running" : "idle";
}

bool fyai_remote_session_live(struct fyai_ctx *ctx, const char *branch)
{
	struct fy_generic_builder *gb = fy_generic_builder_create(NULL);
	fy_generic sessions, session;
	bool live = false;

	if (!gb)
		return false;
	sessions = fyai_remote_live_sessions(ctx, gb);
	fy_foreach(session, sessions)
		if (fy_equal(fy_get(session, "branch", ""), branch))
			live = true;
	fy_generic_builder_destroy(gb);
	return live;
}

/* Probe whether a Unix stream socket at @path accepts connections. */
static bool remote_server_up(const char *path)
{
	struct sockaddr_un address = { .sun_family = AF_UNIX };
	bool up;
	int fd;

	if (strlen(path) >= sizeof(address.sun_path))
		return false;
	memcpy(address.sun_path, path, strlen(path) + 1);
	fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd < 0)
		return false;
	up = !connect(fd, (struct sockaddr *)&address, sizeof(address));
	close(fd);
	return up;
}

/*
 * Find the active server socket for @dir (NULL for cwd): either the project's
 * own socket or the nearest running ancestor server socket. Returns NULL if
 * none is reachable. Caller frees and must send fyai_project after hello.
 */
static char *remote_session_endpoint_at(struct fyai_ctx *ctx, const char *dir)
{
	char *path, *root;

	if (dir) {
		root = fyai_fleet_project_of(dir);
		path = NULL;
		if (root && asprintf(&path, "%s/.fyai/unix/remote.sock", root) < 0)
			path = NULL;
		free(root);
	} else {
		path = fyai_remote_socket_path(ctx, NULL, false, false);
	}
	if (path && remote_server_up(path))
		return path;
	free(path);
	path = remote_parent_socket(dir);
	if (path && remote_server_up(path))
		return path;
	free(path);
	return NULL;
}

static char *remote_session_endpoint(struct fyai_ctx *ctx)
{
	return remote_session_endpoint_at(ctx, NULL);
}

/* Send fyai_project for @dir (NULL for cwd) so an ancestor server routes us. */
static int remote_session_project_at(struct remote_client *client, const char *dir)
{
	char *cwd = dir ? strdup(dir) : getcwd(NULL, 0);
	int rc;

	fyai_error_check(remote_client_ctx(client), cwd, err,
			 "cannot read the current directory: %s", strerror(errno));
	rc = remote_request(client, "project", fy_mapping(client->gb,
		"subtype", "fyai_project", "path", cwd));
	free(cwd);
	return rc;
err:
	return -1;
}

static int remote_session_project(struct remote_client *client)
{
	return remote_session_project_at(client, NULL);
}

/*
 * Spawn `fyai serve --daemon --once` in @dir (NULL for cwd) and wait for the
 * daemonizer to report readiness. The server exits once all sessions go idle.
 */
static int remote_serve_once_start(struct fyai_ctx *ctx, const char *dir)
{
	char *self, *args[5];
	int status = -1, null;
	pid_t pid;

	self = realpath(ctx->cfg->argv[0], NULL);
	fyai_error_check(ctx, self || !strchr(ctx->cfg->argv[0], '/'), err,
			 "cannot resolve the executable '%s': %s",
			 ctx->cfg->argv[0], strerror(errno));
	args[0] = self ? self : (char *)ctx->cfg->argv[0];
	args[1] = "serve";
	args[2] = "--daemon";
	args[3] = "--once";
	args[4] = NULL;
	null = open("/dev/null", O_RDWR | O_CLOEXEC);
	fyai_error_check(ctx, null >= 0, err_self, "open '/dev/null': %s",
			 strerror(errno));
	pid = fork();
	fyai_error_check(ctx, pid >= 0, err_null, "cannot fork the server: %s",
			 strerror(errno));
	if (!pid) {
		if (dup2(null, STDIN_FILENO) < 0 || dup2(null, STDOUT_FILENO) < 0 ||
		    dup2(null, STDERR_FILENO) < 0)
			_exit(126);
		if (dir && chdir(dir))
			_exit(126);
		fyai_close_fds_from(STDERR_FILENO + 1);
		fyai_transport_env_unchannel();
		fyai_loop_restore_signal_mask(ctx->loop);
		signal(SIGPIPE, SIG_DFL);
		execvp(args[0], args);
		_exit(127);
	}
	close(null);
	fyai_diag_tracef("spawn", "serve --once, pid %ld, in '%s'", (long)pid,
			 dir ? dir : ".");
	while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
		;
	free(self);
	fyai_error_check(ctx, WIFEXITED(status) && !WEXITSTATUS(status), err,
			 "the server did not start; see the log in .fyai/logs");
	return 0;
err_null:
	close(null);
err_self:
	free(self);
err:
	return -1;
}

int fyai_remote_adopt(struct fyai_ctx *ctx, const char *branch, bool busy,
		      bool keep, int *fdp, bool *imagep)
{
	struct fy_generic_builder *gb = fy_generic_builder_create(NULL);
	struct remote_client client = { .ctx = ctx, .gb = gb, .fd = -1, .ssh = -1 };
	char *path = NULL;
	int rc = -1;

	fyai_error_check(ctx, gb, out, "cannot allocate a request builder");
	/* Use an existing project/ancestor server, or start a transient one. */
	path = remote_session_endpoint(ctx);
	if (!path) {
		path = fyai_remote_socket_path(ctx, NULL, false, true);
		if (!path || remote_serve_once_start(ctx, NULL))
			goto out;
	}
	rc = remote_client_open(&client, path, -1);
	if (!rc)
		rc = remote_hello(&client);
	if (!rc)
		rc = remote_session_project(&client);
	if (!rc)
		rc = remote_request(&client, "adopt", fy_mapping(gb,
			"subtype", "fyai_session_adopt", "branch", branch,
			"pid", (long long)getpid(), "busy", busy, "keep", keep));
	fyai_error_check(ctx, !rc, out, "cannot give '%s' to the server", branch);
	*imagep = jsonrpc_conn_image(client.peer);
	/* Transfer socket fd ownership to caller before closing client. */
	jsonrpc_conn_destroy(client.peer);
	client.peer = NULL;
	*fdp = client.fd;
	client.fd = -1;
out:
	remote_client_close(&client);
	free(path);
	if (gb)
		fy_generic_builder_destroy(gb);
	return rc ? -1 : 0;
}

/* True if string sequence @list contains @word. */
static bool remote_answer_has(fy_generic list, const char *word)
{
	const char *item;

	fy_foreach(item, list)
		if (item && !strcmp(item, word))
			return true;
	return false;
}

int fyai_remote_register(struct fyai_ctx *ctx, const char *branch, bool busy,
			 int *fdp, bool *imagep, char **sourcesp)
{
	struct fy_generic_builder *gb = NULL;
	struct remote_client client = { .ctx = ctx, .fd = -1, .ssh = -1 };
	fy_generic name;
	char *path, *names = NULL, *grown;
	size_t len = 0;
	int rc = -1;

	*sourcesp = NULL;
	path = remote_session_endpoint(ctx);
	if (!path)
		return 1;
	gb = fy_generic_builder_create(NULL);
	fyai_error_check(ctx, gb, out, "cannot allocate a request builder");
	client.gb = gb;
	rc = remote_client_open(&client, path, -1);
	if (!rc)
		rc = remote_hello(&client);
	/* Treat servers lacking the "register" feature as unavailable. */
	if (!rc && !remote_answer_has(fy_get(client.answer, "features", fy_seq_empty),
				      "register")) {
		rc = 1;
		goto out;
	}
	if (!rc)
		rc = remote_session_project(&client);
	if (!rc)
		rc = remote_request(&client, "register", fy_mapping(gb,
			"subtype", "fyai_session_adopt", "branch", branch,
			"pid", (long long)getpid(), "busy", busy, "keep", false,
			"driven", true));
	fyai_error_check(ctx, !rc, out, "cannot register '%s' with the server", branch);
	fy_foreach(name, fy_get(client.answer, "sources", fy_seq_empty)) {
		grown = realloc(names, len + strlen(fy_castp(&name, "")) + 2);
		fyai_error_check(ctx, grown, out, "cannot keep the sources");
		names = grown;
		len += snprintf(names + len, strlen(fy_castp(&name, "")) + 2,
				"%s%s", len ? " " : "", fy_castp(&name, ""));
	}
	*sourcesp = names;
	names = NULL;
	*imagep = jsonrpc_conn_image(client.peer);
	jsonrpc_conn_destroy(client.peer);
	client.peer = NULL;
	*fdp = client.fd;
	client.fd = -1;
out:
	free(names);
	remote_client_close(&client);
	free(path);
	if (gb)
		fy_generic_builder_destroy(gb);
	return rc < 0 ? -1 : rc;
}

/* Connect @client to @dir's server, check @feature, and select @dir. */
static int remote_session_open_at(struct remote_client *client, const char *dir,
				  const char *feature)
{
	struct fyai_ctx *ctx = remote_client_ctx(client);
	char *path;
	int rc;

	path = remote_session_endpoint_at(ctx, dir);
	fyai_error_check(ctx, path, err, "no server runs the sessions of %s%s%s",
			 dir ? "'" : "this project", dir ? dir : "", dir ? "'" : "");
	rc = remote_client_open(client, path, -1);
	free(path);
	if (!rc)
		rc = remote_hello(client);
	if (rc)
		goto err;
	fyai_error_check(ctx, remote_answer_has(fy_get(client->answer, "features",
						       fy_seq_empty), feature),
			 err, "the server is of an older fyai: it cannot '%s'",
			 feature);
	return remote_session_project_at(client, dir);
err:
	return -1;
}

int fyai_remote_serve_ensure(struct fyai_ctx *ctx, const char *dir)
{
	struct fy_generic_builder *gb = fy_generic_builder_create(NULL);
	struct remote_client client = { .ctx = ctx, .gb = gb, .fd = -1, .ssh = -1 };
	int rc = -1;

	fyai_error_check(ctx, gb, out, "cannot allocate a request builder");
	/*
	 * An ancestor `--once` server only serves its own project and will
	 * reject @dir; fall back to starting a dedicated server for @dir.
	 */
	rc = remote_session_open_at(&client, dir, "session");
	remote_client_close(&client);
	if (!rc)
		goto out;
	fyai_diag_reset(ctx->cfg->diag);
	rc = remote_serve_once_start(ctx, dir);
out:
	if (gb)
		fy_generic_builder_destroy(gb);
	return rc ? -1 : 0;
}

int fyai_remote_serve_beside(struct fyai_ctx *ctx, const char *dir)
{
	char *path;

	path = remote_session_endpoint_at(ctx, dir);
	fyai_error_check(ctx, path, err, "no server runs the sessions of '%s'",
			 dir);
	free(path);
	return fyai_remote_serve_ensure(ctx, dir);
err:
	return -1;
}

int fyai_remote_supervise_answer(struct fyai_ctx *ctx, const char *dir,
				 const char *branch, const char *subtype,
				 fy_generic fields, struct fy_generic_builder *keep,
				 fy_generic *answerp)
{
	struct fy_generic_builder *gb = fy_generic_builder_create(NULL);
	struct remote_client client = { .ctx = ctx, .gb = gb, .fd = -1, .ssh = -1 };
	fy_generic request;
	int rc = -1;

	if (answerp)
		*answerp = fy_invalid;
	fyai_error_check(ctx, gb, out, "cannot allocate a request builder");
	rc = remote_session_open_at(&client, dir, "supervise");
	if (rc)
		goto out;
	request = fy_is_mapping(fields) ? fy_gb_internalize(gb, fields) : fy_map_empty;
	request = fy_assoc(gb, fy_assoc(gb, request, "subtype", subtype),
			   "branch", branch);
	/* `wait` blocks until turn publish, so disable the RPC timeout. */
	client.unbounded = fy_get(request, "wait", false);
	rc = remote_request(&client, "supervise", request);
	if (!rc && answerp && keep && fy_is_valid(client.answer))
		*answerp = fy_gb_internalize(keep, client.answer);
out:
	remote_client_close(&client);
	if (gb)
		fy_generic_builder_destroy(gb);
	return rc ? -1 : 0;
}

int fyai_remote_supervise(struct fyai_ctx *ctx, const char *dir,
			  const char *branch, const char *subtype,
			  fy_generic fields)
{
	return fyai_remote_supervise_answer(ctx, dir, branch, subtype, fields,
					    NULL, NULL);
}

int fyai_remote_supervisor_open(struct fyai_ctx *ctx, const char *dir,
				const char *branch, int *fdp, bool *imagep,
				const char **statep)
{
	struct fy_generic_builder *gb = fy_generic_builder_create(NULL);
	struct remote_client client = { .ctx = ctx, .gb = gb, .fd = -1, .ssh = -1 };
	int rc = -1;

	fyai_error_check(ctx, gb, out, "cannot allocate a request builder");
	rc = remote_session_open_at(&client, dir, "supervise");
	if (!rc)
		rc = remote_request(&client, "supervise", fy_mapping(gb,
			"subtype", "fyai_session_attach", "branch", branch,
			"supervise", true));
	if (rc)
		goto out;
	*statep = fy_get(client.answer, "state", "idle");
	*statep = !strcmp(*statep, "running") ? "running" :
		  !strcmp(*statep, "waiting") ? "waiting" : "idle";
	*imagep = jsonrpc_conn_image(client.peer);
	/* Transfer socket fd ownership to caller before closing client. */
	jsonrpc_conn_destroy(client.peer);
	client.peer = NULL;
	*fdp = client.fd;
	client.fd = -1;
out:
	remote_client_close(&client);
	if (gb)
		fy_generic_builder_destroy(gb);
	return rc ? -1 : 0;
}

struct fyai_remote_subscription {
	struct remote_client client;
	/* The frames of the requests: a key each time, so it is reset. */
	struct fy_generic_builder *send_gb;
	unsigned long long requests;
	bool closed;
};

static void remote_subscription_closed(void *data)
{
	struct fyai_remote_subscription *sub = data;

	if (sub->closed)
		return;
	sub->closed = true;
	if (sub->client.frames)
		sub->client.frames(sub->client.frames_data, fy_invalid);
}

/*
 * Open a connection to the server of the project @dir, send @request, and
 * keep the connection: its answer and each later frame go to @fn.
 */
static struct fyai_remote_subscription *
remote_subscribe(struct fyai_ctx *ctx, const char *dir, fy_generic request,
		 fyai_remote_frame_fn fn, void *data)
{
	struct fyai_remote_subscription *sub;
	int rc;

	sub = calloc(1, sizeof(*sub));
	fyai_error_check(ctx, sub, err, "cannot keep a subscription");
	sub->client.ctx = ctx;
	sub->client.fd = -1;
	sub->client.ssh = -1;
	sub->client.gb = fy_generic_builder_create(NULL);
	fyai_error_check(ctx, sub->client.gb, err_free,
			 "cannot allocate a request builder");
	rc = remote_session_open_at(&sub->client, dir, "supervise");
	if (rc)
		goto err_free;
	jsonrpc_conn_on_close(sub->client.peer, remote_subscription_closed, sub);
	sub->client.frames = fn;
	sub->client.frames_data = data;
	if (remote_request(&sub->client, "supervise",
			   fy_gb_internalize(sub->client.gb, request)))
		goto err_free;
	return sub;
err_free:
	/* The caller hears of the failure from the return, not from @fn. */
	fyai_remote_subscription_close(sub);
err:
	return NULL;
}

struct fyai_remote_subscription *
fyai_remote_fleet_subscribe(struct fyai_ctx *ctx, const char *dir,
			    fyai_remote_frame_fn fn, void *data)
{
	return remote_subscribe(ctx, dir, fy_mapping(fyai_ctx_transient_gb(ctx),
				"subtype", "fyai_fleet_subscribe"), fn, data);
}

struct fyai_remote_subscription *
fyai_remote_watch_open(struct fyai_ctx *ctx, const char *dir,
		       const char *branch, fyai_remote_frame_fn fn, void *data)
{
	return remote_subscribe(ctx, dir, fy_mapping(fyai_ctx_transient_gb(ctx),
				"subtype", "fyai_session_attach",
				"branch", branch, "watch", true), fn, data);
}

int fyai_remote_subscription_send(struct fyai_remote_subscription *sub,
				  const char *subtype, fy_generic fields,
				  char *id, size_t size)
{
	struct fy_generic_builder *gb;
	fy_generic request;

	if (!sub || sub->closed || !sub->client.peer)
		return -1;
	if (!sub->send_gb)
		sub->send_gb = fy_generic_builder_create(NULL);
	else
		fy_generic_builder_reset(sub->send_gb);
	gb = sub->send_gb;
	if (!gb)
		return -1;
	request = fy_is_mapping(fields) ? fields : fy_map_empty;
	request = fy_assoc(gb, request, "subtype", subtype);
	if (id && size)
		snprintf(id, size, "sub-%llu", sub->requests + 1);
	return fyai_remote_send(sub->client.peer, fy_mapping(gb,
		"type", "control_request",
		"request_id", fy_stringf(gb, "sub-%llu", ++sub->requests),
		"request", request));
}

void fyai_remote_subscription_close(struct fyai_remote_subscription *sub)
{
	if (!sub)
		return;
	sub->client.frames = NULL;
	sub->closed = true;
	remote_client_close(&sub->client);
	if (sub->client.gb)
		fy_generic_builder_destroy(sub->client.gb);
	if (sub->send_gb)
		fy_generic_builder_destroy(sub->send_gb);
	free(sub);
}

int fyai_remote_start(struct fyai_ctx *ctx, const char *dir, const char *branch,
		      const char *task, fy_generic args)
{
	struct fy_generic_builder *gb = fy_generic_builder_create(NULL);
	struct remote_client client = { .ctx = ctx, .gb = gb, .fd = -1, .ssh = -1 };
	fyai_event_ms_t deadline;
	int rc = -1;

	fyai_error_check(ctx, gb, out, "cannot allocate a request builder");
	rc = remote_session_open_at(&client, dir, "session");
	if (!rc)
		rc = remote_request(&client, "start", fy_mapping(gb,
			"subtype", "fyai_session_attach", "branch", branch,
			"keep", true, "args", fy_is_sequence(args) ?
					      fy_gb_internalize(gb, args) : fy_seq_empty));
	if (rc || !task)
		goto out;
	/* Deliver @task as the initial user message and wait for flush. */
	rc = fyai_remote_send(client.peer, fy_mapping(gb, "type", "user",
		"message", fy_mapping(gb, "role", "user", "content", task)));
	fyai_error_check(ctx, !rc, out, "cannot send the task to '%s'", branch);
	deadline = fyai_event_now_ms() + REMOTE_ADMIT_MS;
	while (jsonrpc_conn_has_output(client.peer) &&
	       !jsonrpc_conn_closed(client.peer) && fyai_event_now_ms() < deadline)
		if (fyai_event_loop_step(fyai_ctx_loop(ctx), 100) < 0)
			break;
	rc = jsonrpc_conn_has_output(client.peer) ? -1 : 0;
	fyai_error_check(ctx, !rc, out, "the task did not reach the server");
out:
	remote_client_close(&client);
	if (gb)
		fy_generic_builder_destroy(gb);
	return rc ? -1 : 0;
}

int fyai_remote_session_close(struct fyai_ctx *ctx, const char *dir,
			      const char *branch, bool force, bool *busyp)
{
	struct fy_generic_builder *gb = fy_generic_builder_create(NULL);
	struct remote_client client = { .ctx = ctx, .gb = gb, .fd = -1, .ssh = -1 };
	char *path = NULL;
	int rc = -1;

	fyai_error_check(ctx, gb, out, "cannot allocate a request builder");
	rc = remote_session_open_at(&client, dir, "session");
	if (!rc)
		rc = remote_request(&client, "close", fy_mapping(gb,
			"subtype", "fyai_session_close", "branch", branch,
			"force", force));
	if (!rc && busyp)
		*busyp = fy_get(client.answer, "busy", false);
out:
	remote_client_close(&client);
	free(path);
	if (gb)
		fy_generic_builder_destroy(gb);
	return rc ? -1 : 0;
}

int fyai_remote_next_exec(const char *argv0, const char *branch)
{
	char *self = realpath(argv0, NULL), *copy = NULL, *space;
	const char *ret;
	char *args[7];
	int n = 0;

	args[n++] = self ? self : (char *)argv0;
	if (branch && !strncmp(branch, "jump:", 5)) {
		/* Format: "jump:<target>[ <return-session>]". */
		copy = strdup(branch + 5);
		if (!copy)
			goto out;
		args[n++] = "fleet";
		args[n++] = "attach";
		args[n++] = copy;
		space = strchr(copy, ' ');
		if (space) {
			*space = '\0';
			args[n++] = "--return";
			args[n++] = space + 1;
		}
	} else if (branch && !strcmp(branch, "root:")) {
		ret = getenv(FYAI_FLEET_RETURN_ENV);
		if (!ret || !*ret) {
			errno = ENOENT;
			goto out;
		}
		args[n++] = "fleet";
		args[n++] = "attach";
		args[n++] = (char *)ret;
	} else if (branch && *branch) {
		args[n++] = "resume";
		args[n++] = (char *)branch;
	}
	args[n] = NULL;
	execvp(args[0], args);
out:
	free(copy);
	free(self);
	return -1;
}

int fyai_remote_attach_exec(const char *argv0, const char *dir,
			    const char *branch, bool watch, const char *ret)
{
	char *self = realpath(argv0, NULL);
	char *args[7];
	int n = 0;

	args[n++] = self ? self : (char *)argv0;
	args[n++] = "-b";
	args[n++] = (char *)branch;
	args[n++] = "remote";
	args[n++] = "connect";
	if (watch)
		args[n++] = "--watch";
	args[n] = NULL;
	if ((dir && chdir(dir)) ||
	    (ret ? setenv(FYAI_FLEET_RETURN_ENV, ret, 1) :
	     unsetenv(FYAI_FLEET_RETURN_ENV)))
		goto out;
	execvp(args[0], args);
out:
	free(self);
	return -1;
}
