/*
 * fyai_cmd_source.c - the source verbs: adapters that are event sources
 *
 * `fyai source lines -- COMMAND...` is a modern (2026-07-28) MCP server on
 * standard input and output with the Events extension
 * (doc/event-sources-sdd.md). It runs COMMAND when the client starts an
 * events/stream and serves each line that the command prints as an event of
 * one type. With --json a line is parsed as JSON and checked against
 * --schema. The cursor of an event is the offset of the output after its
 * line; a stream that starts at a cursor skips that much of the output, so a
 * command that prints a file from its start resumes where the client was.
 * A client that offers the delivery extension gets at most 16 events in
 * flight: the server waits for the outcome of each.
 *
 * The verb has a loop of its own, on poll(): it owns two descriptors and a
 * child, and it serves one client.
 *
 * SPDX-License-Identifier: MIT
 */
#define FYAI_MODULE FYAIEM_UNKNOWN
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "fyai.h"
#include "fyai_buf.h"
#include "fyai_cmd.h"
#include "fyai_cmd_int.h"
#include "fyai_event.h"
#include "fyai_host.h"
#include "fyai_pidfd.h"
#include "fyai_mcp_proto.h"
#include "fyai_mcp_server.h"
#include "fyai_schema.h"
#include "utils.h"

/* A line longer than this is cut into lines of this size. */
#define SOURCE_LINE_MAX		(1024 * 1024)
/* A frame of the client longer than this ends the session. */
#define SOURCE_FRAME_MAX	(16 * 1024 * 1024)
#define SOURCE_KIND_MAX		64
/* Events in flight at a client that reports outcomes: the window of fyai. */
#define SOURCE_WINDOW		16
#define SOURCE_HEARTBEAT_MS	30000LL
/* The time that the command has to end after SIGTERM. */
#define SOURCE_STOP_MS		2000

/* The life of the one stream of the client. */
enum source_stream {
	SOURCE_STREAM_IDLE,		/* no events/stream, or it was cancelled */
	SOURCE_STREAM_ACTIVE,		/* the command runs and its lines go out */
};

struct source_lines {
	struct fyai_ctx *ctx;
	struct fyai_mcp_server *server;	/* answers the requests */
	const char *kind;
	bool json;
	fy_generic schema;		/* of the kind; in @keep */
	fy_generic conversation;	/* JSON pointers; in @keep or invalid */
	char **argv;
	struct fy_generic_builder *keep; /* what lives for the run */
	struct fy_generic_builder *gb;	/* one frame; reset for each */
	pid_t pid;
	int out_fd;			/* the output of the command, or -1 */
	struct fyai_buf in;		/* what the client sent, to its line end */
	struct fyai_buf out;		/* the output of the command, unread */
	long long consumed;		/* offset of the start of @out */
	long long skip;			/* the output before this is served */
	bool discarding;		/* inside an oversized JSON line */
	unsigned long long credits;	/* events that may go out now */
	enum source_stream stream;
	fy_generic stream_id;		/* the id of the events/stream; in @keep */
	long long heartbeat_ms;
	long long next_beat;		/* monotonic ms of the next heartbeat */
	bool ended;			/* the command ended and was reported */
	bool failed;			/* the client is gone */
};

/* The context that this object stands on. */
static inline struct fyai_ctx *source_lines_ctx(const struct source_lines *o)
{
	return o->ctx;
}

static void source_write(struct source_lines *s, fy_generic frame)
{
	const char *line;
	size_t len, off = 0;
	ssize_t n;

	if (s->failed)
		return;
	line = fyut_emit_json_string(s->gb, fy_assoc(s->gb, frame, "jsonrpc", "2.0"));
	if (!line) {
		fyai_warning(source_lines_ctx(s), "source: could not encode a frame");
		return;
	}
	len = strlen(line);
	while (off <= len) {
		n = off < len ? write(STDOUT_FILENO, line + off, len - off) :
				write(STDOUT_FILENO, "\n", 1);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0) {
			s->failed = true;
			return;
		}
		off += (size_t)n;
		if (off == len + 1)
			break;
	}
}

static void source_notify(struct source_lines *s, const char *method,
			  fy_generic params)
{
	source_write(s, fy_mapping(s->gb, "method", method, "params", params));
}

/* A note for the client's log of the server: MCP notifications/message. */
static void source_log(struct source_lines *s, const char *level,
		       const char *text)
{
	source_notify(s, "notifications/message", fy_mapping(s->gb,
		"level", level, "logger", "fyai-source",
		"data", fy_value(s->gb, text)));
}

static int source_spawn(struct source_lines *s)
{
	sigset_t none;
	int pipefd[2], null;

	if (fyai_host_pipe(pipefd))
		return -1;
	s->pid = fork();
	if (s->pid < 0) {
		close(pipefd[0]);
		close(pipefd[1]);
		return -1;
	}
	if (!s->pid) {
		/* The command leads a group, so the end of the verb ends it. */
		(void)setpgid(0, 0);
		sigemptyset(&none);
		(void)sigprocmask(SIG_SETMASK, &none, NULL);
		(void)signal(SIGPIPE, SIG_DFL);
		null = open("/dev/null", O_RDONLY);
		if (null < 0 || dup2(null, STDIN_FILENO) < 0 ||
		    dup2(pipefd[1], STDOUT_FILENO) < 0)
			_exit(127);
		execvp(s->argv[0], s->argv);
		fprintf(stderr, "source: cannot run %s: %s\n", s->argv[0],
			strerror(errno));
		_exit(127);
	}
	close(pipefd[1]);
	s->out_fd = pipefd[0];
	return 0;
}

/* The command ended: say how, once. */
static void source_reap(struct source_lines *s)
{
	int status = 0;
	char text[64];

	if (s->pid <= 0 || s->ended)
		return;
	while (waitpid(s->pid, &status, 0) < 0 && errno == EINTR)
		;
	s->pid = -1;
	s->ended = true;
	if (WIFEXITED(status))
		snprintf(text, sizeof(text), "the command ended: status %d",
			 WEXITSTATUS(status));
	else
		snprintf(text, sizeof(text), "the command ended: signal %d",
			 WIFSIGNALED(status) ? WTERMSIG(status) : 0);
	source_log(s, WIFEXITED(status) && !WEXITSTATUS(status) ?
		   "info" : "warning", text);
}

/*
 * One line of the command, at offset @start, @len bytes long and followed by
 * @end more bytes (its line end). Send it as an event, or drop it when it
 * fails the kind.
 */
static void source_line(struct source_lines *s, const char *line, size_t len,
			long long start, size_t end)
{
	fy_generic data, report;
	char *problems, stamp[32];
	time_t now = time(NULL);
	struct tm tm;
	long long next = start + (long long)len + (long long)end;

	fy_generic_builder_reset(s->gb);
	if (s->json) {
		data = fyut_parse_json_string_size(s->gb, line, len);
		if (fy_is_invalid(data)) {
			fyai_warning(source_lines_ctx(s), "source: line at %lld is not JSON; "
				     "it is skipped", start);
			return;
		}
	} else {
		data = fy_stringf(s->gb, "%.*s", (int)len, line);
	}
	report = fyai_schema_validate(s->gb, s->schema, data);
	if (!fyai_schema_valid(report)) {
		problems = fyai_schema_report_string(report);
		fyai_warning(source_lines_ctx(s), "source: line at %lld fails the schema of "
			     "'%s': %s; it is skipped", start, s->kind,
			     problems ? problems : "?");
		free(problems);
		return;
	}
	gmtime_r(&now, &tm);
	strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H:%M:%SZ", &tm);
	source_notify(s, "notifications/events/event", fy_mapping(s->gb,
		"eventId", fy_stringf(s->gb, "line-%lld", start),
		"name", s->kind,
		"timestamp", stamp,
		"cursor", fy_stringf(s->gb, "%lld", next),
		"data", data,
		"_meta", fy_mapping(s->gb, FYMCP_META_SUBSCRIPTION,
				    s->stream_id)));
	s->credits--;
}

/*
 * Serve the complete lines of the output while there is credit. A line that
 * the last run acknowledged is skipped. At the end of the output the rest is
 * a line of its own.
 */
static void source_drain(struct source_lines *s, bool eof)
{
	char *nl;
	size_t len, end, avail, win, used = 0;

	/*
	 * Count payload bytes excluding the trailing newline. Decide overflow
	 * only after buffering SOURCE_LINE_MAX + 1 bytes so read chunk sizes
	 * do not change event IDs or cursors.
	 */
	while (used < s->out.len) {
		avail = s->out.len - used;
		if (s->discarding) {
			nl = memchr(s->out.data + used, '\n', avail);
			len = nl ? (size_t)(nl - (s->out.data + used)) + 1 : avail;
			if (nl)
				s->discarding = false;
			s->consumed += (long long)len;
			used += len;
			continue;
		}
		if (!s->credits)
			break;
		win = avail < SOURCE_LINE_MAX + 1 ? avail : SOURCE_LINE_MAX + 1;
		nl = memchr(s->out.data + used, '\n', win);
		if (nl) {
			len = (size_t)(nl - (s->out.data + used));
			end = 1;
		} else if (avail > SOURCE_LINE_MAX) {
			if (s->json) {
				if (s->consumed >= s->skip)
					fyai_warning(source_lines_ctx(s),
						"source: skipping line at %lld "
						"(exceeds %d bytes)", s->consumed,
						SOURCE_LINE_MAX);
				s->discarding = true;
				continue;
			}
			len = SOURCE_LINE_MAX;
			end = 0;
		} else if (eof) {
			len = avail;
			end = 0;
		} else {
			break;
		}
		if (s->consumed + (long long)(len + end) > s->skip) {
			if (s->consumed >= s->skip)
				source_line(s, s->out.data + used, len,
					    s->consumed, end);
		}
		s->consumed += (long long)(len + end);
		used += len + end;
	}
	if (used) {
		memmove(s->out.data, s->out.data + used, s->out.len - used);
		s->out.len -= used;
	}
}

/* Whether the buffered output holds a line that waits for credit. */
static bool source_line_waits(const struct source_lines *s)
{
	size_t win = s->out.len < SOURCE_LINE_MAX + 1 ? s->out.len :
						       SOURCE_LINE_MAX + 1;

	return s->out.len && (memchr(s->out.data, '\n', win) ||
			      s->out.len > SOURCE_LINE_MAX);
}

static fy_generic source_capabilities(void *data, struct fy_generic_builder *gb)
{
	fy_generic events, extensions;

	(void)data;
	events = fy_mapping(gb, "listChanged", fy_false);
	extensions = fy_mapping(gb, FYMCP_EXT_EVENTS, events,
				FYMCP_EXT_DELIVERY, fy_map_empty);
	return fy_mapping(gb, "tools", fy_map_empty, "extensions", extensions);
}

/* The one event type of the lines. */
static fy_generic source_types(struct source_lines *s,
			       struct fy_generic_builder *gb)
{
	fy_generic type, input, meta, kind;

	input = fy_mapping(gb, "type", "object", "properties", fy_map_empty);
	type = fy_mapping(gb, "name", s->kind,
		"description", fy_stringf(gb, "A line of %s", s->argv[0]),
		"delivery", fy_sequence(gb, "push"),
		"inputSchema", input,
		"payloadSchema", s->schema);
	if (fy_is_sequence(s->conversation)) {
		kind = fy_mapping(gb, "conversation", s->conversation);
		meta = fy_mapping(gb, FYMCP_META_KIND, kind);
		type = fy_assoc(gb, type, "_meta", meta);
	}
	return fy_mapping(gb, "events", fy_sequence(gb, type));
}

/* End the command and all that it started, and take its status. */
static void source_end_command(struct source_lines *s)
{
	struct pollfd pfd = { .events = POLLIN };
	fyai_event_ms_t until;
	int status;

	if (s->pid <= 0)
		return;
	(void)fyai_kill_group(s->pid, SIGTERM);
	pfd.fd = fyai_pidfd_open(s->pid);
	if (pfd.fd >= 0) {
		while (poll(&pfd, 1, SOURCE_STOP_MS) < 0 && errno == EINTR)
			;
		close(pfd.fd);
	} else {
		/* With no pidfd, look for its end until the time is up. */
		until = fyai_event_now_ms() + SOURCE_STOP_MS;
		while (fyai_event_now_ms() < until &&
		       waitpid(s->pid, &status, WNOHANG) == 0)
			(void)poll(NULL, 0, 10);
	}
	/* What ignored SIGTERM, the command or one that it started, goes. */
	(void)fyai_kill_group(s->pid, SIGKILL);
	while (waitpid(s->pid, &status, 0) < 0 && errno == EINTR)
		;
	s->pid = -1;
}

/* End the stream: the command goes, and what it printed is forgotten. */
static void source_stop(struct source_lines *s)
{
	s->stream = SOURCE_STREAM_IDLE;
	source_end_command(s);
	if (s->out_fd >= 0)
		close(s->out_fd);
	s->out_fd = -1;
	s->out.len = 0;
	s->consumed = 0;
	s->discarding = false;
	s->ended = false;
	s->credits = 0;
}

/*
 * events/stream: run the command from the cursor of the client. The answer
 * is not sent: the stream lasts until the client cancels it.
 */
static void source_stream_start(struct source_lines *s, fy_generic id,
				fy_generic params)
{
	fy_generic cursor = fy_get(params, "cursor", fy_invalid), caps, exts;
	long long from = 0, hb = fy_get(params, "heartbeatMs", 0LL);

	source_stop(s);
	if (fy_is_string(cursor) &&
	    sscanf(fy_castp(&cursor, ""), "%lld", &from) != 1)
		from = 0;
	s->skip = from > 0 ? from : 0;
	s->stream_id = fy_gb_internalize(s->keep, id);
	s->heartbeat_ms = hb >= 1000 ? hb : SOURCE_HEARTBEAT_MS;
	caps = fy_get(fy_get(params, "_meta", fy_map_empty),
		      FYMCP_META_CAPS, fy_map_empty);
	exts = fy_get(caps, "extensions", fy_map_empty);
	/* Pace only a client that reports outcomes; others get all. */
	s->credits = fy_is_mapping(fy_get(exts, FYMCP_EXT_DELIVERY, fy_invalid)) ?
		     SOURCE_WINDOW : ~0ULL;
	if (source_spawn(s)) {
		fyai_warning(source_lines_ctx(s), "source: cannot start %s: %s",
			     s->argv[0], strerror(errno));
		source_write(s, fyai_mcp_server_error(s->gb, id, -32603LL,
					"cannot start the command"));
		return;
	}
	s->stream = SOURCE_STREAM_ACTIVE;
	s->next_beat = fyai_event_now_ms() + s->heartbeat_ms;
	source_notify(s, "notifications/events/active", fy_mapping(s->gb,
		"cursor", fy_stringf(s->gb, "%lld", s->skip),
		"truncated", fy_false, "heartbeatMs", s->heartbeat_ms,
		"_meta", fy_mapping(s->gb, FYMCP_META_SUBSCRIPTION, id)));
}

/* An outcome of the delivery extension: one more event may go out. */
static void source_outcome(struct source_lines *s, fy_generic params)
{
	const char *outcome = fy_get(params, "outcome", "");

	if (strcmp(outcome, "answered") && s->credits != ~0ULL &&
	    s->credits < SOURCE_WINDOW)
		s->credits++;
}

static void source_heartbeat(struct source_lines *s)
{
	long long now = fyai_event_now_ms();

	if (s->stream != SOURCE_STREAM_ACTIVE || now < s->next_beat)
		return;
	s->next_beat = now + s->heartbeat_ms;
	source_notify(s, "notifications/events/heartbeat", fy_mapping(s->gb,
		"cursor", fy_stringf(s->gb, "%lld", s->consumed > s->skip ?
				     s->consumed : s->skip),
		"_meta", fy_mapping(s->gb, FYMCP_META_SUBSCRIPTION,
				    s->stream_id)));
}

/* The tools of the source: it has none. */
static fy_generic source_tools(void *data, struct fy_generic_builder *gb)
{
	(void)data;
	(void)gb;
	return fy_seq_empty;
}

/* The methods of the Events extension. */
static fy_generic source_request(void *data, struct fy_generic_builder *gb,
				 fy_generic id, const char *method,
				 fy_generic params, bool *is_error,
				 bool *deferred)
{
	struct source_lines *s = data;

	(void)is_error;
	if (!strcmp(method, "events/list"))
		return source_types(s, gb);
	if (!strcmp(method, "events/stream")) {
		*deferred = true;
		source_stream_start(s, id, params);
	}
	return fy_invalid;
}

static const struct fyai_mcp_server_ops source_server_ops = {
	.tools_list = source_tools,
	.capabilities = source_capabilities,
	.request = source_request,
};

/* One frame of the client. */
static void source_frame(struct source_lines *s, const char *line, size_t len)
{
	fy_generic doc, params, answer;
	const char *method;

	fy_generic_builder_reset(s->gb);
	doc = fyut_parse_json_string_size(s->gb, line, len);
	if (!fy_is_mapping(doc))
		return;
	method = fy_get(doc, "method", "");
	params = fy_get(doc, "params", fy_map_empty);
	if (!*method)
		return;		/* a reply: the verb asks nothing */
	if (!strcmp(method, FYMCP_NOTIFY_OUTCOME)) {
		source_outcome(s, params);
		return;
	}
	if (!strcmp(method, "notifications/cancelled")) {
		if (s->stream == SOURCE_STREAM_ACTIVE &&
		    fy_equal(fy_get(params, "requestId", fy_invalid),
			     s->stream_id))
			source_stop(s);
		return;
	}
	answer = fyai_mcp_server_handle(s->server, s->gb, doc);
	if (fy_is_valid(answer))
		source_write(s, answer);
}

/* Read what the client sent and serve each complete frame. */
static int source_read_client(struct source_lines *s)
{
	char buf[65536], *nl;
	size_t used = 0, len;
	ssize_t n;

	n = read(STDIN_FILENO, buf, sizeof(buf));
	if (n < 0)
		return errno == EINTR || errno == EAGAIN ? 0 : -1;
	if (!n)
		return -1;
	if (fyai_buf_append_data(&s->in, buf, (size_t)n))
		return -1;
	while ((nl = memchr(s->in.data + used, '\n', s->in.len - used))) {
		len = (size_t)(nl - (s->in.data + used));
		source_frame(s, s->in.data + used, len);
		used += len + 1;
	}
	memmove(s->in.data, s->in.data + used, s->in.len - used);
	s->in.len -= used;
	return s->in.len > SOURCE_FRAME_MAX ? -1 : 0;
}

/* Read the output of the command; return true at its end. */
static bool source_read_command(struct source_lines *s)
{
	char buf[65536];
	ssize_t n;

	n = read(s->out_fd, buf, sizeof(buf));
	if (n < 0 && (errno == EINTR || errno == EAGAIN))
		return false;
	if (n > 0 && !fyai_buf_append_data(&s->out, buf, (size_t)n))
		return false;
	close(s->out_fd);
	s->out_fd = -1;
	return true;
}

static int source_lines_run(struct source_lines *s)
{
	struct pollfd pfd[2];
	nfds_t nfds;
	bool eof = false;
	int timeout;

	while (!s->failed) {
		/* A new stream starts with a new command: its end is its own. */
		if (s->stream == SOURCE_STREAM_IDLE)
			eof = false;
		/* Serve what credit allows before reading more. */
		if (s->stream == SOURCE_STREAM_ACTIVE)
			source_drain(s, eof);
		if (eof && !s->out.len)
			source_reap(s);
		pfd[0].fd = STDIN_FILENO;
		pfd[0].events = POLLIN;
		nfds = 1;
		/* No credit: the pipe fills and the command waits. */
		if (s->out_fd >= 0 && s->credits && !source_line_waits(s)) {
			pfd[1].fd = s->out_fd;
			pfd[1].events = POLLIN;
			nfds = 2;
		}
		timeout = -1;
		if (s->stream == SOURCE_STREAM_ACTIVE) {
			timeout = (int)(s->next_beat - fyai_event_now_ms());
			if (timeout < 0)
				timeout = 0;
		}
		if (poll(pfd, nfds, timeout) < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (pfd[0].revents && source_read_client(s))
			break;		/* the client is gone: so is the source */
		if (nfds > 1 && pfd[1].revents && source_read_command(s))
			eof = true;
		source_heartbeat(s);
	}
	return 0;
}

int fyai_cmd_source_lines(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	struct fy_generic_builder_cfg cfg = {
		.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED,
	};
	struct source_lines s = {
		.ctx = ctx, .pid = -1, .out_fd = -1,
	};
	fy_generic command = fy_get(call->args, "command", fy_seq_empty);
	fy_generic schema;
	const char *schema_file, *schema_json, *arg;
	char *text = NULL;
	size_t argc = fy_len(command), i = 0;
	int rc = -1;
	FILE *f;

	(void)result;
	s.kind = fyai_cmd_arg_str(call, "kind");
	if (!s.kind || !*s.kind)
		s.kind = "line";
	s.json = fy_get(call->args, "json", false);
	schema_file = fyai_cmd_arg_str(call, "schema");
	schema_json = fyai_cmd_arg_str(call, "schema_json");
	fyai_error_check(ctx, !schema_file || !schema_json, out,
			 "source lines: give --schema or --schema-json, not both");
	fyai_error_check(ctx, argc, out, "source lines: name a command after --");
	fyai_error_check(ctx, strlen(s.kind) <= SOURCE_KIND_MAX &&
			 strspn(s.kind, "abcdefghijklmnopqrstuvwxyz"
				"ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_") ==
			 strlen(s.kind), out,
			 "source lines: a kind is letters, digits, '-' or '_'");
	fyai_error_check(ctx, (!schema_file && !schema_json) || s.json, out,
			 "source lines: --schema checks JSON lines; add --json");
	s.keep = fy_generic_builder_create(&cfg);
	s.gb = fy_generic_builder_create(&cfg);
	s.argv = calloc(argc + 1, sizeof(*s.argv));
	s.server = fyai_mcp_server_create("fyai-source-lines", VERSION, NULL,
					  &source_server_ops, &s);
	fyai_error_check(ctx, s.keep && s.gb && s.argv && s.server, out,
			 "source lines: out of memory");
	fy_foreach(arg, command)
		s.argv[i++] = (char *)arg;

	if (schema_file) {
		f = fopen(schema_file, "re");
		fyai_error_check(ctx, f, out, "source lines: cannot open %s: %s",
				 schema_file, strerror(errno));
		{
			size_t len = 0;
			FILE *mf = open_memstream(&text, &len);
			char buf[4096];
			size_t n;

			while (mf && (n = fread(buf, 1, sizeof(buf), f)))
				fwrite(buf, 1, n, mf);
			if (mf)
				fclose(mf);
		}
		fclose(f);
		schema = text ? fyut_parse_json_string(s.keep, text) : fy_invalid;
		fyai_error_check(ctx, fy_is_mapping(schema) || fy_is_bool(schema),
				 out, "source lines: %s is not a JSON schema",
				 schema_file);
		/* Check that the validator supports the schema before reading input. */
		fyai_error_check(ctx, fy_is_valid(fyai_schema_validate(s.gb,
				 schema, fy_null)), out,
				 "source lines: %s cannot be checked", schema_file);
		s.schema = schema;
	} else if (schema_json) {
		schema = fyut_parse_json_string(s.keep, schema_json);
		fyai_error_check(ctx, fy_is_mapping(schema) || fy_is_bool(schema),
				 out, "source lines: --schema-json is not a JSON "
				 "schema");
		fyai_error_check(ctx, fy_is_valid(fyai_schema_validate(s.gb,
				 schema, fy_null)), out,
				 "source lines: --schema-json cannot be checked");
		s.schema = schema;
	} else {
		s.schema = s.json ? fy_true :
			   fy_mapping(s.keep, "type", "string");
	}
	/* --conversation extracts conversation keys from JSON fields. */
	s.conversation = fy_get(call->args, "conversation", fy_invalid);
	if (fy_is_sequence(s.conversation) && fy_len(s.conversation)) {
		fyai_error_check(ctx, s.json, out,
				 "source lines: --conversation names values "
				 "of JSON lines; add --json");
		s.conversation = fy_gb_internalize(s.keep, s.conversation);
	} else {
		s.conversation = fy_invalid;
	}

	(void)signal(SIGPIPE, SIG_IGN);
	rc = source_lines_run(&s);
	source_end_command(&s);
	if (s.out_fd >= 0)
		close(s.out_fd);
out:
	fyai_mcp_server_destroy(s.server);
	free(text);
	free(s.argv);
	free(s.in.data);
	free(s.out.data);
	if (s.gb)
		fy_generic_builder_destroy(s.gb);
	if (s.keep)
		fy_generic_builder_destroy(s.keep);
	return rc;
}
