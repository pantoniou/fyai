/*
 * fyai_claude_sdk.c - the Claude Agent SDK protocol on standard I/O
 *
 * SPDX-License-Identifier: MIT
 *
 * A Claude Agent SDK runs its CLI as a child and exchanges JSON lines with
 * it: user messages and control requests on standard input, conversation
 * messages, results and control responses on standard output. This front
 * end serves that protocol for one session, which is a branch sdk/<id>.
 * The process lives while the SDK keeps standard input open; each user
 * message runs one turn, which is published before its result is sent.
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <regex.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <openssl/rand.h>

#include "fyai_trace.h"
#include "fyai.h"
#include "fyai_pending.h"
#include "fyai_display.h"
#include "fyai_ui.h"
#include "fyai_host.h"
#include "fyai_auth_util.h"
#include "fyai_branch.h"
#include "fyai_query.h"
#include "fyai_claude_sdk.h"
#include "fyai_catalog.h"
#include "fyai_cmd.h"
#include "fyai_foreign_import.h"
#include "fyai_uilog.h"
#include "fyai_cmd_int.h"
#include "fyai_config.h"
#include "fyai_event.h"
#include "fyai_fleet.h"
#include "fyai_fleet_ops.h"
#include "fyai_fleet_watch.h"
#include "fyai_jsonrpc.h"
#include "fyai_mcp_proto.h"
#include "fyai_mcp_server.h"
#include "fyai_media.h"
#include "fyai_output.h"
#include "fyai_grammar.h"
#include "fyai_provider.h"
#include "fyai_skill.h"
#include "fyai_session.h"
#include "fyai_agents.h"
#include "fyai_agent.h"
#include "fyai_agents_source.h"
#include "fyai_evcore.h"
#include "fyai_inbox.h"
#include "fyai_source_listen.h"
#include "fyai_ask.h"
#include "fyai_wait.h"
#include "fyai_uimodel.h"
#include "fyai_uistream.h"
#include "fyai_storage.h"
#include "fyai_tool_registry.h"
#include "fyai_tool_spec.h"
#include "fyai_tools.h"
#include "fyai_remote.h"
#include "fyai_turn.h"
#include "fyai_xfer.h"
#include "utils.h"

#define FYAI_MODULE FYAIEM_UNKNOWN

#define SDK_BRANCH_PREFIX	"sdk/"
#define SDK_ID_MAX		64
/* The size of the id of a turn on the wire, and the most turns that follow
 * the newest turn a client holds in one answer. */
#define SDK_TURN_ID_SIZE	24
#define SDK_RECORDS_MAX		32	/* commands awaiting output */
#define SDK_SYNC_MAX		4096

/* An image block of a user message: the bytes, decoded. */
struct sdk_image {
	struct sdk_image *next;
	char *media_type;
	char *name;
	unsigned char *data;
	size_t len;
};

/* One user message that waits for its turn. */
/* A command of a client whose output the client may send back to store. */
struct sdk_record {
	struct sdk_record *next;
	char *id;			/* the request of the command */
	char *branch;			/* the branch that it ran on */
	unsigned long turns_run;	/* turn count at command start */
};

struct sdk_input {
	struct sdk_input *next;
	char *text;
	struct sdk_image *images;	/* the image blocks, in order */
	char *origin_json;		/* the origin that the SDK stamped */
	char *command_id;		/* a slash command of a remote client */
	bool composed;			/* the text goes as written */
	bool queued;			/* queued on the client during a turn */
	bool event;			/* a queued event, in @ev */
	bool resume;			/* resume from head without new input */
	struct fyai_event_input ev;
};

/* A permission rule: a tool, and the text in its parentheses or NULL. */
struct sdk_rule {
	char *tool;
	char *spec;
};

struct sdk_rules {
	struct sdk_rule *v;
	size_t n;
};

/* One callback of a hook of the SDK, for one event and matcher. */
struct sdk_hook {
	const char *event;
	const char *callback_id;
	bool every;			/* no matcher: every tool */
	regex_t re;
};

struct sdk_server;
struct sdk_pending;

static void sdk_register(struct sdk_server *srv);

/* How often a host with no directory watch looks for a server, in ms. */
#define SDK_REG_POLL_MS	500

/* Outbound routing target for a frame from a registered worker. */
enum sdk_route {
	SDK_ROUTE_BOTH,		/* client and server (watchers) */
	SDK_ROUTE_CLIENT,	/* client only (reply to client request) */
	SDK_ROUTE_WATCH,	/* server only (reply to watcher request) */
};

typedef void (*sdk_done_fn)(struct sdk_server *srv, struct sdk_pending *p,
			    fy_generic response, const char *error);

/*
 * A control request to the SDK that waits for its response. It names what
 * the response completes: a decision on a tool call, a wait of the front
 * end, or a message of a tunnelled MCP server.
 */
struct sdk_pending {
	struct sdk_pending *next;
	char id[48];
	sdk_done_fn done;
	struct sdk_decision *decision;
	struct sdk_wait *wait;
	struct sdk_tunnel *tunnel;
	fy_generic rpc_id;		/* the JSON-RPC ID of a tunnelled request */
	char *rpc_id_json;
};

/*
 * What the hooks and the permission policy of the SDK make of one call of a
 * round of the tool gate. It keeps text, not generics: an answer can arrive
 * after the turn and its transient storage have ended.
 */
struct sdk_decision {
	struct sdk_decision *next;
	uint64_t gate_id;
	size_t index;
	bool after;
	int waiting;			/* responses that are outstanding */
	bool answered;			/* the gate has its answer */
	/* Holds the names and the three generics below, until the decision ends. */
	struct fy_generic_builder *gb;
	const char *claude_name;	/* the name that the SDK sees */
	const char *fyai_name;
	fy_generic args;		/* the arguments of the call */
	fy_generic input;		/* the input that the SDK sees */
	const char *tool_use_id;
	char *result_json;		/* after: the result of the call */
	bool ok;
	enum { SDK_NONE, SDK_ALLOW, SDK_DENY, SDK_ASK } verdict;
	char *reason;
	fy_generic updated;		/* an input that replaces the input */
	char *context;			/* after: text for the model */
	bool stop;
	char *stop_reason;
};

/* The merged outputs of the hooks of one event that the front end waits for. */
struct sdk_wait {
	int waiting;
	bool block;
	bool stop;
	char *reason;
	char *context;
	char *stop_reason;
};

/* An MCP server of the SDK, reached through mcp_message requests. */
struct sdk_tunnel {
	struct sdk_tunnel *next;
	struct sdk_server *srv;
	const char *name;
	struct fyrpc_conn *conn;
	bool uplink;	/* its requests go to the project server */
};

/* Max recent event IDs tracked per conversation branch. */
#define SDK_CONV_EVENTS 16

/*
 * Pending conversation event delegated to a member session: tracks the
 * delivery ack ID, source ack callback (called once), and inbox retry state.
 */
struct sdk_conv_ack {
	struct sdk_conv_ack *next;
	char *id;
	void (*ack)(void *data, bool published);
	void *data;
	/*
	 * Member inbox coordinates (lane is NULL if not stored) used to
	 * re-dispatch the message if the member exits before publishing.
	 */
	char *branch;
	char *source;
	char *event;
	char *text;
	char *lane;
	unsigned long long seq;
	unsigned int tries;
};

/* Max re-dispatch attempts when a member exits before publishing. */
#define SDK_CONV_TRIES	3

static void sdk_conv_ack_free(struct sdk_conv_ack *a)
{
	if (!a)
		return;
	free(a->id);
	free(a->branch);
	free(a->source);
	free(a->event);
	free(a->text);
	free(a->lane);
	free(a);
}

/*
 * Conversation branch owned by this session: stores recent dispatched event
 * IDs (newest first) to restrict bound-action replies to this branch's events.
 */
struct sdk_conv_member {
	struct sdk_conv_member *next;
	char *branch;
	char *events[SDK_CONV_EVENTS];
};

/*
 * In-flight MCP tool call relayed from a member to an event source owned by
 * this session. Completed entries are reaped by the event loop.
 */
struct sdk_conv_call {
	struct sdk_conv_call *next;
	struct sdk_server *srv;
	char *rid;
	char *rpc_id;
	struct fyai_mcp_call_request *req;
	bool done;
	bool modern;		/* the client is a modern one */
};

/*
 * Attached event source owned by this session via the project server relay.
 * @name identifies the source in relayed fyai_source_mcp frames.
 */
struct sdk_source {
	struct sdk_source *next;
	struct sdk_server *srv;
	char *name;
};

struct sdk_server {
	struct fyai_ctx *ctx;
	struct fyrpc_conn *conn;
	struct sdk_input *head;
	struct sdk_input **tail;
	char *session_id;		/* the branch name without its prefix */
	const char *append;		/* --append-system-prompt */
	const char *permission_mode;
	bool initialized;
	/* A worker of `fyai serve`: a client that reattaches initializes again,
	 * and the serving process learns the branch from internal frames. */
	bool remote_worker;
	/* A worker follows its branch while it waits for the client. */
	struct fyai_event_source *follow_timer;
	int chan_in, chan_out;		/*
					 * worker channel, separate from stdio
					 */
	char *reported_branch;		/* the branch the serving process knows */
	int adopt_fd;			/* pending handoff socket, or -1 */
	/*
	 * Optional server registration for a client-driven worker: advertises
	 * the session and serves watchers (doc/fyai-fleet-sdd.md, section 6.2).
	 */
	struct fyrpc_conn *reg;
	int reg_in, reg_out;
	bool reg_lost;			/* server closed; reap outside frame */
	/*
	 * Directory watch on project/ancestor socket dirs when no server is
	 * running; reg_retry triggers registration between turns.
	 */
	struct fyai_event_source *watch_src;
	int watch_fd;
	/* Host without a directory watch: ask again for a server on a timer. */
	struct fyai_event_source *reg_timer;
	bool reg_retry;
	bool promote;			/* /background: promote reg channel */
	enum sdk_route snapshot_route;	/* routing for in-flight snapshot */
	/* Retired client channel, freed outside frame dispatch. */
	struct fyrpc_conn *retired;
	int retired_in, retired_out;
	bool adopt_image;		/* adopt_fd supports image framing */
	bool quit_asked;		/* client sent fyai_quit (not hangup) */
	bool at_server;			/* primary channel is server-owned */
	bool release_client;		/* /background: detach client only */
	char *next;			/* next target ("" = new, or branch) */
	bool has_next;
	bool reported_waiting;		/* last reported waiting state */
	bool reported_busy;		/* last reported turn-in-flight state */
	/* The qid of the open question last reported, or "", and when it
	 * opened (seconds since the epoch). */
	char reported_qid[32];
	long long question_since;
	/* The client reads the UI model: its stores and texts go as frames. */
	struct fyai_uistream stream;	/* the encoder of the UI model */
	bool model_wanted, model_stream;
	unsigned long long epoch;	/* the incarnation of the model stream */
	long long queued_taken;		/* the queued lines taken so far */
	char *command_id;		/* the async command that runs */
	struct sdk_record *records;	/* commands awaiting output */
	unsigned long turns_run;	/* the turns that started so far */
	bool mcp_starting;		/* the servers of --mcp-config connect */
	char *init_id;			/* an initialize that waits for them */
	bool busy;
	bool failed;			/* a frame could not be queued */
	bool session_failed;		/* the session ends on a failure */
	bool marking;			/* sending a marker to the client */
	char client_head[24];		/* newest turn ID known to client */
	long long push_updated;		/* last head pushed to the client */
	bool channel_lost;		/* the client of a worker went */
	bool last_error;		/* the last result is an error */
	/* What the session asks of the SDK. */
	bool can_use_tool;		/* the SDK decides on a tool call */
	struct sdk_rules allow;
	struct sdk_rules deny;
	struct sdk_hook *hooks;
	size_t nhooks;
	struct sdk_pending *pending;
	struct sdk_decision *decisions;
	struct sdk_tunnel *tunnels;
	/* Event sources attached through the project server relay. */
	struct sdk_source *sources;
	unsigned long long requests;
	fy_generic agents;		/* the names of the agents of the SDK */
	bool partial;			/* stream_event frames of the text */
	bool forward_text;		/* the text of sub-agents too */
	bool stream_open;		/* a streamed message is open */
	/* State of the running turn. */
	long long num_turns;
	char *result_text;		/* the text of the last answer */
	fy_generic denials;		/* the calls it denied, transient */
	const char *model;		/* the model the session started with */
	/* Conversations dispatched by this session's event sources. */
	struct sdk_conv_ack *conv_acks;
	struct sdk_conv_member *conv_members;
	/* Built-in `agents` source for inbound inter-session messages. */
	struct fyai_agents_source agents_src;
	struct sdk_conv_call *conv_calls;
	unsigned long conv_seq;
};

/* The context that this object stands on. */
static inline struct fyai_ctx *sdk_server_ctx(const struct sdk_server *o)
{
	return o->ctx;
}

/*
 * The fyai tools of a Claude Code tool name. A name of no entry names a fyai
 * tool or an MCP tool itself, or nothing.
 */
static const struct {
	const char *claude;
	const char *fyai[5];
} sdk_tool_map[] = {
	{ "Bash",		{ "exec_command", "shell", "shell_input",
				  "shell_output", "shell_close" } },
	{ "BashOutput",		{ "shell_output" } },
	{ "KillShell",		{ "shell_close" } },
	{ "KillBash",		{ "shell_close" } },
	{ "Read",		{ "read_file" } },
	{ "Write",		{ "write_file" } },
	{ "Edit",		{ "apply_patch" } },
	{ "MultiEdit",		{ "apply_patch" } },
	{ "NotebookEdit",	{ "apply_patch" } },
	{ "TodoWrite",		{ "todo_write" } },
	{ "Task",		{ "agent", "agent_message", "agent_input" } },
	{ "StructuredOutput",	{ "structured_output" } },
	{ "WebSearch",		{ "web_search" } },
	{ "Agent",		{ "agent", "agent_message", "agent_input" } },
	{ "Skill",		{ "skill" } },
	{ "Monitor",		{ "monitor" } },
	{ "AskUserQuestion",	{ "ask_user" } },
};

/* The MCP tools stay with any base set, as the MCP servers do. */
static bool sdk_tool_is_mcp(const char *name)
{
	return !strcmp(name, "tool_search") || !strcmp(name, "mcp_resource");
}

bool fyai_claude_sdk_argv(int argc, char *const argv[])
{
	const char *base;
	int i;

	if (argc < 1 || !argv[0])
		return false;
	/* A wrapper that gives global options names the command itself. */
	for (i = 1; i < argc; i++)
		if (!strcmp(argv[i], "claude-sdk"))
			return false;
	base = strrchr(argv[0], '/');
	base = base ? base + 1 : argv[0];
	if (!strcmp(base, "claude"))
		return true;
	for (i = 1; i < argc; i++)
		if (!strcmp(argv[i], "--input-format") ||
		    !strncmp(argv[i], "--input-format=", 15))
			return true;
	return false;
}

char **fyai_claude_sdk_args(int argc, char *argv[])
{
	char **args;
	int i;

	if (!fyai_claude_sdk_argv(argc, argv) ||
	    fyai_claude_sdk_version(argc, argv))
		return NULL;
	args = calloc((size_t)argc + 2, sizeof(*args));
	if (!args)
		return NULL;
	args[0] = argv[0];
	args[1] = (char *)"claude-sdk";
	for (i = 1; i < argc; i++)
		args[i + 1] = argv[i];
	return args;
}

const char *fyai_claude_sdk_version(int argc, char *const argv[])
{
	if (argc != 2 || (strcmp(argv[1], "-v") && strcmp(argv[1], "--version")))
		return NULL;
	return FYAI_CLAUDE_SDK_VERSION " (fyai " VERSION ")";
}

static bool sdk_uuid(char *out, size_t size)
{
	unsigned char b[16];

	if (size < 37 || RAND_bytes(b, sizeof(b)) != 1)
		return false;
	b[6] = (b[6] & 0x0f) | 0x40;
	b[8] = (b[8] & 0x3f) | 0x80;
	snprintf(out, size,
		 "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-"
		 "%02x%02x%02x%02x%02x%02x",
		 b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7],
		 b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
	return true;
}

static bool sdk_id_valid(const char *id)
{
	size_t len = strlen(id);
	const char *p;

	if (!len || len > SDK_ID_MAX)
		return false;
	for (p = id; *p; p++)
		if (!((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'z') ||
		      (*p >= 'A' && *p <= 'Z') || *p == '-' || *p == '_'))
			return false;
	return true;
}

/* Add the fyai tools of the Claude Code name @name to @set. */
static fy_generic sdk_tools_add(struct fy_generic_builder *gb, fy_generic set,
				const char *name, size_t len)
{
	const struct fyai_tool_def *def;
	size_t i, j;
	char word[128];

	if (!len || len >= sizeof(word))
		return set;
	memcpy(word, name, len);
	word[len] = '\0';
	for (i = 0; i < ARRAY_SIZE(sdk_tool_map); i++) {
		if (strcmp(sdk_tool_map[i].claude, word))
			continue;
		for (j = 0; j < ARRAY_SIZE(sdk_tool_map[i].fyai) &&
			    sdk_tool_map[i].fyai[j]; j++)
			set = fy_append(gb, set, sdk_tool_map[i].fyai[j]);
		return set;
	}
	def = fyai_tool_find(word);
	if (def)
		set = fy_append(gb, set, def->name);
	else if (fyai_mcp_tool_name(word))
		set = fy_append(gb, set, fy_value(gb, word));
	return set;
}

/*
 * The next item of a list separated by commas, as the SDK joins the tools and
 * the rules of an option: a comma inside parentheses is part of a rule. Sets
 * @len and returns the item, or NULL at the end.
 */
static const char *sdk_list_next(const char **pp, size_t *len)
{
	const char *p = *pp, *start;
	int depth = 0;

	while (*p == ' ' || *p == ',')
		p++;
	if (!*p)
		return NULL;
	start = p;
	for (; *p && (depth || *p != ','); p++) {
		if (*p == '(')
			depth++;
		else if (*p == ')' && depth)
			depth--;
	}
	*len = (size_t)(p - start);
	while (*len && start[*len - 1] == ' ')
		(*len)--;
	*pp = p;
	return start;
}

/*
 * The fyai tools of a list of Claude Code names. A rule with parentheses
 * names part of a tool, which the tool gate decides on.
 */
static fy_generic sdk_tools_list(struct fy_generic_builder *gb,
				 const char *list)
{
	fy_generic set = fy_seq_empty;
	const char *p = list, *item;
	size_t len;

	while ((item = sdk_list_next(&p, &len)))
		if (!memchr(item, '(', len))
			set = sdk_tools_add(gb, set, item, len);
	return set;
}

static bool sdk_tools_has(fy_generic set, const char *name)
{
	fy_generic item;

	fy_foreach(item, set)
		if (fy_equal(item, name))
			return true;
	return false;
}

/*
 * The tools that --tools and --disallowedTools leave of the built-in tools and
 * of the MCP tools @mcp. Returns fy_invalid when they restrict nothing, else
 * the names; an empty sequence leaves no tool.
 */
static fy_generic sdk_tools_allowed(struct fy_generic_builder *gb,
				    const char *tools, const char *disallowed,
				    fy_generic mcp)
{
	const struct fyai_tool_def *def;
	fy_generic base, removed, out, item;
	bool all, restricted;
	size_t i;

	all = !tools || !strcmp(tools, "default");
	base = all ? fy_seq_empty : sdk_tools_list(gb, tools);
	removed = disallowed ? sdk_tools_list(gb, disallowed) : fy_seq_empty;
	out = fy_seq_empty;
	restricted = false;
	for (i = 0; (def = fyai_tool_at(i)); i++) {
		if (!all && !sdk_tools_has(base, def->name) &&
		    !sdk_tool_is_mcp(def->name)) {
			restricted = true;
			continue;
		}
		if (sdk_tools_has(removed, def->name)) {
			restricted = true;
			continue;
		}
		if (!sdk_tools_has(out, def->name))
			out = fy_append(gb, out, def->name);
	}
	/* --tools names built-in tools: the MCP tools stay unless removed. */
	fy_foreach(item, mcp) {
		if (sdk_tools_has(removed, fy_castp(&item, ""))) {
			restricted = true;
			continue;
		}
		out = fy_append(gb, out, item);
	}
	return restricted ? out : fy_invalid;
}

/* The options of the SDK that change what the session does, which fyai lacks. */
static const char *const sdk_refused[] = {
	"resume_session_at", "resume_drops_turn", "session_mirror", "plugin_dir",
};

static bool sdk_mode_valid(const char *mode)
{
	return !strcmp(mode, "default") || !strcmp(mode, "acceptEdits") ||
	       !strcmp(mode, "bypassPermissions") || !strcmp(mode, "dontAsk") ||
	       !strcmp(mode, "auto");
}

/*
 * The servers of --mcp-config: a JSON object, or the path of a file that
 * holds one, with the servers under mcpServers. Each server is an MCP server
 * of the SDK (type sdk), a program (type stdio, or a command), or an HTTP
 * server (type http) that needs no header. Returns the mapping of servers
 * in @gb, or fy_invalid with @whyp set.
 */
static fy_generic sdk_mcp_servers(struct fy_generic_builder *gb,
				  const char *text, const char **whyp)
{
	fy_generic doc, servers, name, server, headers;
	const char *type, *nm;
	char *file = NULL;

	*whyp = NULL;
	while (*text == ' ')
		text++;
	if (*text != '{') {
		file = fyut_read_text_file(text);
		if (!file) {
			*whyp = fy_sprintfa("cannot read '%s'", text);
			return fy_invalid;
		}
		text = file;
	}
	doc = fyut_parse_json_string(gb, text);
	free(file);
	servers = fy_get(doc, "mcpServers", fy_invalid);
	if (!fy_is_mapping(servers)) {
		*whyp = "it has no mcpServers object";
		return fy_invalid;
	}
	fy_foreach_key_value(name, server, servers) {
		nm = fy_castp(&name, "");
		type = fy_get(server, "type", (const char *)NULL);
		if (!type)
			type = fy_is_string(fy_get(server, "command", fy_invalid)) ?
				"stdio" : "";
		headers = fy_get(server, "headers", fy_invalid);
		if (!strcmp(type, "sdk") || !strcmp(type, "stdio"))
			continue;
		if (!strcmp(type, "http") &&
		    fy_is_string(fy_get(server, "url", fy_invalid)) &&
		    (fy_is_invalid(headers) || fy_empty(headers)))
			continue;
		if (!strcmp(type, "http") && !fy_is_invalid(headers) &&
		    !fy_empty(headers))
			*whyp = fy_sprintfa("server '%s' sends headers; fyai "
					    "takes the credentials of a server "
					    "from its configuration", nm);
		else if (!strcmp(type, "http"))
			*whyp = fy_sprintfa("server '%s' has no url", nm);
		else
			*whyp = fy_sprintfa("server '%s' has type '%s', which "
					    "fyai does not support", nm, type);
		return fy_invalid;
	}
	return servers;
}

typedef int (*sdk_setting_fn)(void *data, const char *key, const char *value,
			      bool quoted);

/*
 * The settings that the options of the SDK make for the session, given to
 * @set: a @quoted value is a string, else a YAML flow value. The early hook
 * queues them for the setup; the session puts them in its session layer,
 * where a change of the configuration during the session keeps them.
 */
static int sdk_settings(struct fy_generic_builder *gb, fy_generic args,
			sdk_setting_fn set, void *data)
{
	const char *model, *tools, *disallowed, *rules, *mode;
	fy_generic allowed;
	long long turns;
	int rc = 0;

	/* Only the servers of the SDK: none of the configuration. */
	if (fy_get(args, "strict_mcp_config", false))
		rc = rc ? rc : set(data, "mcp/enabled", "false", false);
	model = fy_get(args, "model", (const char *)NULL);
	if (model && *model)
		rc = rc ? rc : set(data, "model", model, true);
	turns = fy_get(args, "max_turns", 0LL);
	if (turns > 0)
		rc = rc ? rc : set(data, "max_tool_iterations",
				   fy_sprintfa("%lld", turns), false);
	tools = fy_get(args, "tools", (const char *)NULL);
	disallowed = fy_get(args, "disallowed_tools", (const char *)NULL);
	rules = fy_get(args, "allowed_tools", (const char *)NULL);
	mode = fy_get(args, "permission_mode", (const char *)NULL);
	/*
	 * The provider runs web search, so no one is asked for a call: it is
	 * on only when the permission mode or a rule allows it.
	 */
	if ((tools && strcmp(tools, "default") &&
	     !sdk_tools_has(sdk_tools_list(gb, tools), "web_search")) ||
	    (disallowed &&
	     sdk_tools_has(sdk_tools_list(gb, disallowed), "web_search")) ||
	    ((!mode || strcmp(mode, "bypassPermissions")) &&
	     (!rules ||
	      !sdk_tools_has(sdk_tools_list(gb, rules), "web_search"))))
		rc = rc ? rc : set(data, "web_search", "false", false);
	allowed = sdk_tools_allowed(gb, tools, disallowed, fy_seq_empty);
	if (fy_is_sequence(allowed) && fy_empty(allowed))
		rc = rc ? rc : set(data, "tools", "false", false);
	return rc;
}

static int sdk_queue_setting(void *data, const char *key, const char *value,
			     bool quoted)
{
	struct fyai_cfg *cfg = data;
	int rc;

	rc = fyai_config_queue_set(cfg, key, value, quoted);
	if (rc)
		fyai_cfg_error(cfg, "claude-sdk: cannot set %s", key);
	return rc;
}

static int sdk_session_setting(void *data, const char *key, const char *value,
			       bool quoted)
{
	struct fyai_ctx *ctx = data;
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	fy_generic v;
	int rc;

	v = quoted ? fy_value(gb, value) : fyut_parse_json_string(gb, value);
	rc = fy_is_valid(v) ? fyai_config_invocation_set(ctx, key, v) : -1;
	if (rc)
		fyai_error(ctx, "claude-sdk: cannot set %s for the session",
			   key);
	return rc;
}

int fyai_cmd_claude_sdk_early(struct fyai_cfg *cfg, fy_generic args)
{
	fy_generic v, stored;
	const char *resume, *sid, *mode;
	const char *prompt, *path, *encoded, *tool, *config, *why, *text;
	char cwd[PATH_MAX], from[sizeof(SDK_BRANCH_PREFIX) + SDK_ID_MAX + 1];
	char *last;
	bool fork, named;
	int idlen;
	char id[SDK_ID_MAX + 1], name[sizeof(SDK_BRANCH_PREFIX) + SDK_ID_MAX];
	char *file = NULL;
	char opt[64];
	bool valid;
	size_t i;
	int rc;

	for (i = 0; i < ARRAY_SIZE(sdk_refused); i++) {
		v = fy_get(args, sdk_refused[i], fy_invalid);
		if (fy_is_invalid(v) || fy_equal(v, false))
			continue;
		fyai_cmd_long_name(sdk_refused[i], opt, sizeof(opt));
		fyai_cfg_error(cfg, "claude-sdk: --%s is not supported", opt);
		return -1;
	}
	mode = fy_get(args, "permission_mode", (const char *)NULL);
	fyai_cfg_error_check(cfg, !mode || sdk_mode_valid(mode), err,
			     "claude-sdk: permission mode '%s' is not supported",
			     mode);
	tool = fy_get(args, "permission_prompt_tool", (const char *)NULL);
	fyai_cfg_error_check(cfg, !tool || !strcmp(tool, "stdio"), err,
			     "claude-sdk: the permission prompt tool '%s' is not "
			     "supported; only stdio is", tool);
	config = fy_get(args, "mcp_config", (const char *)NULL);
	if (config) {
		v = sdk_mcp_servers(cfg->gb, config, &why);
		fyai_cfg_error_check(cfg, fy_is_valid(v), err,
				     "claude-sdk: --mcp-config: %s", why);
		/* Controller-provided servers override configured ones of the same name. */
		cfg->mcp_controller = v;
	}

	text = fy_get(args, "json_schema", (const char *)NULL);
	if (text) {
		v = fyut_parse_json_string(cfg->gb, text);
		fyai_cfg_error_check(cfg, fy_is_mapping(v), err,
				     "claude-sdk: --json-schema is not a JSON "
				     "object");
	}
	fyai_cfg_error_check(cfg, fy_get(args, "max_budget_usd", 1.0) > 0, err,
			     "claude-sdk: --max-budget-usd must be positive");

	resume = fy_get(args, "resume", (const char *)NULL);
	sid = fy_get(args, "session_id", (const char *)NULL);
	fork = fy_get(args, "fork_session", false);
	/* --continue takes the last session of this directory, if there is one. */
	if (!resume && fy_get(args, "continue", false) &&
	    getcwd(cwd, sizeof(cwd))) {
		last = fyai_peek_branch_pick(cfg->arena_dir, cfg->root_spec, cwd,
					     false, SDK_BRANCH_PREFIX);
		if (last) {
			snprintf(from, sizeof(from), "%s", last);
			free(last);
			resume = from + strlen(SDK_BRANCH_PREFIX);
		}
	}
	fyai_cfg_error_check(cfg, !(resume && sid) || fork, err,
			     "claude-sdk: --resume and --session-id exclude "
			     "each other");
	fyai_cfg_error_check(cfg, !fork || resume, err,
			     "claude-sdk: --fork-session needs a session to "
			     "fork");
	if (fork) {
		/* The fork is a new session that starts from the resumed one. */
		valid = sdk_id_valid(resume);
		fyai_cfg_error_check(cfg, valid, err,
				     "claude-sdk: invalid session ID '%s'", resume);
		cfg->fresh_session_from = fy_gb_intern_string(cfg->gb,
			fy_sprintfa("%s%s", SDK_BRANCH_PREFIX, resume));
		resume = NULL;
	}
	/*
	 * A named branch (-b, $FYAI_BRANCH) is the session, whatever its name:
	 * one that exists continues, one that does not starts at that name.
	 */
	named = !resume && !sid && cfg->branch_explicit && cfg->branch;
	if (named) {
		rc = fyai_peek_arena_config(cfg->view.arena ? cfg->view.arena :
					    cfg->arena_dir, cfg->branch,
					    cfg->root_spec, cfg->gb, &stored,
					    NULL, NULL, NULL);
		if (rc || fy_is_invalid(stored)) {
			/* A new session starts from the configuration of HEAD. */
			cfg->branch_explicit = false;
			cfg->fresh_session = true;
			cfg->fresh_session_name = fy_gb_intern_string(cfg->gb,
								      cfg->branch);
		}
		goto system_prompt;
	}
	if (resume || sid) {
		valid = sdk_id_valid(resume ? resume : sid);
		fyai_cfg_error_check(cfg, valid, err,
				     "claude-sdk: invalid session ID '%s'",
				     resume ? resume : sid);
		idlen = snprintf(id, sizeof(id), "%s", resume ? resume : sid);
		fyai_cfg_error_check(cfg, idlen < (int)sizeof(id), err,
				     "claude-sdk: session ID '%s' is too long",
				     resume ? resume : sid);
	} else {
		valid = sdk_uuid(id, sizeof(id));
		fyai_cfg_error_check(cfg, valid, err,
				     "claude-sdk: cannot make a session ID");
	}
	snprintf(name, sizeof(name), "%s%s", SDK_BRANCH_PREFIX, id);
	if (resume) {
		/* A stored session has a configuration, as each branch has. */
		rc = fyai_peek_arena_config(cfg->arena_dir, name, cfg->root_spec,
					    cfg->gb, &stored, NULL, NULL, NULL);
		fyai_cfg_error_check(cfg, !rc && fy_is_valid(stored), err,
				     "claude-sdk: no session with ID '%s'", id);
		rc = fyai_cfg_set_branch(cfg, name);
		if (rc)		/* fyai_cfg_set_branch() says why */
			goto err;
	} else {
		cfg->fresh_session = true;
		/* A local session has no name of its own: the storage names it
		 * `session/...` and takes the configuration of the branch last
		 * used in this directory. */
		if (!fy_get(args, "local_session", false))
			cfg->fresh_session_name = fy_gb_intern_string(cfg->gb, name);
	}

system_prompt:
	prompt = fy_get(args, "system_prompt", (const char *)NULL);
	path = fy_get(args, "system_prompt_file", (const char *)NULL);
	if (path) {
		file = fyut_read_text_file(path);
		fyai_cfg_error_check(cfg, file, err,
				     "claude-sdk: cannot read the system prompt "
				     "file '%s'", path);
		prompt = file;
	}
	if (prompt && *prompt) {
		/* A JSON string keeps the line breaks that YAML would fold. */
		encoded = fyut_emit_json_string(cfg->gb, fy_value(cfg->gb, prompt));
		rc = encoded ? fyai_config_queue_set(cfg, "system_prompt",
						     encoded, false) : -1;
		fyai_cfg_error_check(cfg, !rc, err,
				     "claude-sdk: cannot set the system prompt");
	}
	free(file);
	file = NULL;

	rc = sdk_settings(cfg->gb, args, sdk_queue_setting, cfg);
	if (rc)		/* the setter says why */
		goto err;
	return 0;
err:
	free(file);
	return -1;
}

int fyai_cmd_claude_sdk_prepare(struct fyai_cfg *cfg, fy_generic args)
{
	cfg->interactive = false;
	cfg->protocol_stdout = true;
	/* Defer MCP startup until the worker registers its conversation sink. */
	cfg->mcp_deferred = fy_get(args, "remote_worker", false);
	return 0;
}

/*
 * Tell the serving process the branch of this worker before the frame that
 * follows a change of it, so a client that reattaches by the new name finds
 * this worker. The serving process gives the frame to no client.
 */
static void sdk_reg_send(struct sdk_server *srv, fy_generic frame);

/*
 * The open question at the head of the queue, as a supervisor sees it:
 * {id, text, header, options, count, since}, or fy_invalid with none open.
 * The id is PID:QID, so a worker that starts again does not reuse it; a
 * supervisor names it to answer that question and no other. @options are
 * the labels of the first question; @count is the number of questions of
 * the set, which a supervisor answers only when it is one.
 */
static fy_generic sdk_question(struct sdk_server *srv,
			       struct fy_generic_builder *gb)
{
	fy_generic open, item, questions, question, option, labels = fy_seq_empty;
	const char *qid;

	open = fy_get(fyai_uimodel_get(sdk_server_ctx(srv), FYAI_UI_QUESTIONS),
		      "open", fy_seq_empty);
	if (!gb || fy_empty(open))
		return fy_invalid;
	item = fy_get_at(open, 0);
	qid = fy_get(item, "qid", "");
	questions = fy_get(item, "questions", fy_seq_empty);
	question = fy_get_at(questions, 0);
	fy_foreach(option, fy_get(question, "options", fy_seq_empty))
		labels = fy_append(gb, labels, fy_get(option, "label", ""));
	return fy_mapping(gb,
		"id", fy_stringf(gb, "%ld:%s", (long)getpid(), qid),
		"text", fy_get(question, "question", ""),
		"header", fy_get(question, "header", ""),
		"options", labels,
		"count", (long long)fy_len(questions),
		"since", srv->question_since);
}

/* The qid of the open question at the head of the queue, or "". */
static const char *sdk_question_qid(struct sdk_server *srv)
{
	fy_generic open;

	open = fy_get(fyai_uimodel_get(sdk_server_ctx(srv), FYAI_UI_QUESTIONS),
		      "open", fy_seq_empty);
	return fy_empty(open) ? "" : fy_get(fy_get_at(open, 0), "qid", "");
}

static void sdk_report_branch(struct sdk_server *srv)
{
	struct fyai_ctx *ctx = sdk_server_ctx(srv);
	const char *branch = fyai_ctx_branch(ctx);
	struct fy_generic_builder *gb;
	const char *qid;
	fy_generic frame, question;
	bool waiting;
	char *copy;
	int rc;

	if (!srv->remote_worker)
		return;
	qid = sdk_question_qid(srv);
	waiting = *qid != '\0';
	if (srv->reported_branch && !strcmp(srv->reported_branch, branch) &&
	    srv->reported_waiting == waiting && srv->reported_busy == srv->busy &&
	    !strcmp(srv->reported_qid, qid))
		return;
	if (strcmp(srv->reported_qid, qid))
		srv->question_since = waiting ? (long long)time(NULL) : 0;
	gb = fyai_ctx_transient_gb(ctx);
	fyai_error_check(ctx, gb, err,
			 "claude-sdk: cannot make the report of the worker");
	copy = strdup(branch);
	fyai_error_check(ctx, copy, err,
			 "claude-sdk: cannot keep the worker branch");
	frame = fy_mapping(gb, "type", "fyai_worker", "branch", branch,
			   "waiting", waiting, "busy", srv->busy);
	question = sdk_question(srv, gb);
	if (fy_is_valid(question))
		frame = fy_assoc(gb, frame, "question", question);
	rc = fyrpc_conn_send_frame(srv->conn, frame);
	sdk_reg_send(srv, frame);
	free(srv->reported_branch);
	srv->reported_branch = copy;
	srv->reported_waiting = waiting;
	srv->reported_busy = srv->busy;
	snprintf(srv->reported_qid, sizeof(srv->reported_qid), "%s", qid);
	fyai_error_check(ctx, !rc, err,
			 "claude-sdk: cannot report the worker branch");
	return;
err:
	srv->failed = true;
}

/*
 * Determine outbound routing for @frame on a registered worker. Replies and
 * snapshots route to the requester (identified by FYAI_REMOTE_WATCH_PREFIX);
 * frames between snapshot begin/end markers inherit snapshot_route.
 */
static enum sdk_route sdk_frame_route(struct sdk_server *srv, fy_generic frame)
{
	fy_generic type = fy_get(frame, "type", fy_invalid), id;
	enum sdk_route route;
	const char *text;
	bool snapshot;

	snapshot = fy_equal(type, "fyai") &&
		   fy_equal(fy_get(frame, "subtype", fy_invalid), "snapshot");
	if (snapshot)
		id = fy_get(frame, "request_id", fy_invalid);
	else if (fy_equal(type, "control_response"))
		id = fy_get(fy_get(frame, "response", fy_invalid), "request_id",
			    fy_invalid);
	else
		return srv->snapshot_route;
	text = fy_castp(&id, "");
	route = strncmp(text, FYAI_REMOTE_WATCH_PREFIX,
			strlen(FYAI_REMOTE_WATCH_PREFIX)) ?
		SDK_ROUTE_CLIENT : SDK_ROUTE_WATCH;
	if (snapshot)
		srv->snapshot_route = fy_equal(fy_get(frame, "phase", fy_invalid),
					       "begin") ? route : SDK_ROUTE_BOTH;
	return route;
}

/*
 * Forward @frame to the registration server. Send errors drop the registration
 * without terminating the worker session.
 */
static void sdk_reg_send(struct sdk_server *srv, fy_generic frame)
{
	if (!srv->reg || srv->reg_lost || fyrpc_conn_closed(srv->reg))
		return;
	if (fy_is_invalid(frame) || fyrpc_conn_send_frame(srv->reg, frame)) {
		fyai_warning(sdk_server_ctx(srv),
			     "fleet: the server no longer lists the session");
		srv->reg_lost = true;
	}
}

static void sdk_send(struct sdk_server *srv, fy_generic frame)
{
	enum sdk_route route;

	if (srv->failed)
		return;
	sdk_report_branch(srv);
	if (srv->failed)
		return;
	route = srv->reg ? sdk_frame_route(srv, frame) : SDK_ROUTE_CLIENT;
	if (route != SDK_ROUTE_WATCH &&
	    (fy_is_invalid(frame) || fyrpc_conn_send_frame(srv->conn, frame))) {
		/*
		 * A client that left reads no frame. That is no error: the
		 * close of the channel decides how the session ends.
		 */
		if (fy_is_valid(frame) && fyrpc_conn_peer_left(srv->conn))
			return;
		fyai_error(sdk_server_ctx(srv), "claude-sdk: cannot send a frame");
		srv->failed = true;
		return;
	}
	if (route != SDK_ROUTE_CLIENT)
		sdk_reg_send(srv, frame);
}

static void sdk_respond(struct sdk_server *srv, fy_generic request_id,
			fy_generic response, const char *error)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(sdk_server_ctx(srv));

	if (error)
		sdk_send(srv, fy_mapping(gb,
			"type", "control_response",
			"response", fy_mapping(gb,
				"subtype", "error",
				"request_id", request_id,
				"error", error)));
	else
		sdk_send(srv, fy_mapping(gb,
			"type", "control_response",
			"response", fy_mapping(gb,
				"subtype", "success",
				"request_id", request_id,
				"response", fy_is_valid(response) ?
					response : fy_map_empty)));
}


/* ---- the names of tools that the SDK sees ------------------------------- */

/*
 * The Claude Code name and input of a fyai call, for a call that has an
 * equivalent, else the call itself. The input is in @gb.
 */
static const char *sdk_tool_view(struct fy_generic_builder *gb,
				 const char *name, fy_generic args,
				 fy_generic *inputp)
{
	fy_generic v;

	if (!fy_is_mapping(args))
		args = fy_map_empty;
	*inputp = args;
	/* The shell tool is exec_command on the wire and shell in fyai. */
	if (!strcmp(name, "exec_command") || !strcmp(name, "shell")) {
		v = fy_mapping(gb, "command", fy_get(args, "command", ""));
		if (fy_is_valid(fy_get(args, "timeout", fy_invalid)))
			v = fy_assoc(gb, v, "timeout",
				     fy_get(args, "timeout", fy_invalid));
		*inputp = v;
		return "Bash";
	}
	if (!strcmp(name, "read_file")) {
		v = fy_mapping(gb, "file_path", fy_get(args, "path", ""));
		if (fy_is_valid(fy_get(args, "offset", fy_invalid)))
			v = fy_assoc(gb, v, "offset",
				     fy_get(args, "offset", fy_invalid));
		if (fy_is_valid(fy_get(args, "limit", fy_invalid)))
			v = fy_assoc(gb, v, "limit",
				     fy_get(args, "limit", fy_invalid));
		*inputp = v;
		return "Read";
	}
	if (!strcmp(name, "write_file")) {
		*inputp = fy_mapping(gb,
			"file_path", fy_get(args, "path", ""),
			"content", fy_get(args, "content", ""));
		return "Write";
	}
	if (!strcmp(name, "agent")) {
		v = fy_mapping(gb,
			"description", fy_get(args, "description", ""),
			"prompt", fy_get(args, "task", ""));
		if (fy_is_string(fy_get(args, "persona", fy_invalid)))
			v = fy_assoc(gb, v, "subagent_type",
				     fy_get(args, "persona", fy_invalid));
		*inputp = v;
		return "Task";
	}
	if (!strcmp(name, "structured_output"))
		return "StructuredOutput";
	return name;
}

/*
 * The fyai arguments of @input, an input of the SDK for the call of @name
 * whose arguments were @args. A field that the SDK does not see stays.
 */
static fy_generic sdk_tool_unview(struct fy_generic_builder *gb,
				  const char *name, fy_generic args,
				  fy_generic input)
{
	static const struct {
		const char *tool, *from, *to;
	} fields[] = {
		{ "exec_command",	"command",	"command" },
		{ "exec_command",	"timeout",	"timeout" },
		{ "read_file",		"file_path",	"path" },
		{ "read_file",		"offset",	"offset" },
		{ "read_file",		"limit",	"limit" },
		{ "write_file",		"file_path",	"path" },
		{ "write_file",		"content",	"content" },
		{ "agent",		"description",	"description" },
		{ "agent",		"prompt",	"task" },
		{ "agent",		"subagent_type", "persona" },
	};
	fy_generic v;
	bool mapped = false;
	size_t i;

	if (!fy_is_mapping(args))
		args = fy_map_empty;
	if (!strcmp(name, "shell"))
		name = "exec_command";
	for (i = 0; i < ARRAY_SIZE(fields); i++) {
		if (strcmp(fields[i].tool, name))
			continue;
		mapped = true;
		v = fy_get(input, fields[i].from, fy_invalid);
		if (fy_is_valid(v))
			args = fy_assoc(gb, args, fields[i].to, v);
	}
	return mapped ? args : input;
}

/* Map the tool_use blocks of @content to the names that the SDK sees. */
static fy_generic sdk_blocks_view(struct fy_generic_builder *gb,
				  fy_generic content)
{
	fy_generic out, block, input;
	const char *name, *view;

	out = fy_seq_empty;
	fy_foreach(block, content) {
		if (fy_equal(fy_get(block, "type", fy_invalid), "tool_use")) {
			name = fy_get(block, "name", "");
			view = sdk_tool_view(gb, name,
					     fy_get(block, "input", fy_invalid),
					     &input);
			if (view != name)
				block = fy_assoc(gb, block, "name", view,
						 "input", input);
		}
		out = fy_append(gb, out, block);
	}
	return out;
}

/* ---- permission rules ------------------------------------------------------ */

static void sdk_rules_free(struct sdk_rules *rules)
{
	size_t i;

	for (i = 0; i < rules->n; i++) {
		free(rules->v[i].tool);
		free(rules->v[i].spec);
	}
	free(rules->v);
	rules->v = NULL;
	rules->n = 0;
}

/* Parse rules such as `Read`, `Bash(git log:*)` and `mcp__s__t`. */
static int sdk_rules_parse(const char *list, struct sdk_rules *rules)
{
	struct sdk_rule *v, *r;
	const char *p = list, *item, *open;
	size_t len;

	while ((item = sdk_list_next(&p, &len))) {
		v = realloc(rules->v, (rules->n + 1) * sizeof(*v));
		if (!v)
			return -1;
		rules->v = v;
		r = &v[rules->n];
		open = memchr(item, '(', len);
		if (open && item[len - 1] == ')') {
			r->tool = strndup(item, (size_t)(open - item));
			r->spec = strndup(open + 1, len - (size_t)(open - item) - 2);
		} else {
			r->tool = strndup(item, len);
			r->spec = NULL;
		}
		rules->n++;
		if (!r->tool || (open && !r->spec))
			return -1;
	}
	return 0;
}

/* True when the tool of a rule names @claude_name or @fyai_name. */
static bool sdk_rule_names(const char *tool, const char *claude_name,
			   const char *fyai_name)
{
	size_t i, j;

	if (!strcmp(tool, claude_name) || !strcmp(tool, fyai_name))
		return true;
	for (i = 0; i < ARRAY_SIZE(sdk_tool_map); i++) {
		if (strcmp(sdk_tool_map[i].claude, tool))
			continue;
		for (j = 0; j < ARRAY_SIZE(sdk_tool_map[i].fyai) &&
			    sdk_tool_map[i].fyai[j]; j++)
			if (!strcmp(sdk_tool_map[i].fyai[j], fyai_name))
				return true;
	}
	return false;
}

/*
 * True when a rule covers the call. The text of a Bash rule is a command, and
 * `PREFIX:*` covers each command that starts with PREFIX; the text of a rule
 * of a file is a pattern of the path. A rule of another tool with text covers
 * no call: fyai does not know what its text means.
 */
static bool sdk_rule_matches(const struct sdk_rule *r, const char *claude_name,
			     const char *fyai_name, fy_generic input)
{
	const char *subject;
	size_t len;

	if (!sdk_rule_names(r->tool, claude_name, fyai_name))
		return false;
	if (!r->spec)
		return true;
	if (!strcmp(claude_name, "Bash")) {
		subject = fy_get(input, "command", "");
		len = strlen(r->spec);
		if (len >= 2 && !strcmp(r->spec + len - 2, ":*"))
			return !strncmp(subject, r->spec, len - 2);
		return !fnmatch(r->spec, subject, 0);
	}
	if (!strcmp(claude_name, "Read") || !strcmp(claude_name, "Write")) {
		subject = fy_get(input, "file_path", "");
		return !fnmatch(r->spec, subject, 0);
	}
	return false;
}

static const struct sdk_rule *sdk_rules_match(const struct sdk_rules *rules,
					      const char *claude_name,
					      const char *fyai_name,
					      fy_generic input)
{
	size_t i;

	for (i = 0; i < rules->n; i++)
		if (sdk_rule_matches(&rules->v[i], claude_name, fyai_name,
				     input))
			return &rules->v[i];
	return NULL;
}

/* ---- control requests to the SDK ----------------------------------------- */

static void sdk_pending_free(struct sdk_pending *p)
{
	free(p->rpc_id_json);
	free(p);
}

/*
 * Send @request as a control request; @done gets its response. The pending
 * entry is returned to fill in before the response can arrive.
 */
static struct fyrpc_conn *sdk_uplink(struct sdk_server *srv);

/*
 * As sdk_request(), but with @uplink the request goes to the project server
 * only; a lost server fails the request and not the session.
 */
static struct sdk_pending *sdk_request_to(struct sdk_server *srv,
					  fy_generic request, sdk_done_fn done,
					  bool uplink)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(sdk_server_ctx(srv));
	struct fyrpc_conn *conn = uplink ? sdk_uplink(srv) : NULL;
	fy_generic frame;
	struct sdk_pending *p;

	if (srv->failed || (uplink && !conn))
		return NULL;
	p = calloc(1, sizeof(*p));
	if (!p) {
		fyai_error(sdk_server_ctx(srv), "claude-sdk: cannot keep a request");
		return NULL;
	}
	snprintf(p->id, sizeof(p->id), "fyai_%llu", ++srv->requests);
	p->done = done;
	p->rpc_id = fy_invalid;
	frame = fy_mapping(gb,
		"type", "control_request",
		"request_id", p->id,
		"request", request);
	if (uplink) {
		if (fy_is_invalid(frame) || fyrpc_conn_send_frame(conn, frame)) {
			sdk_pending_free(p);
			return NULL;
		}
	} else {
		sdk_send(srv, frame);
	}
	if (srv->failed) {
		sdk_pending_free(p);
		return NULL;
	}
	p->next = srv->pending;
	srv->pending = p;
	return p;
}

static struct sdk_pending *sdk_request(struct sdk_server *srv,
				       fy_generic request, sdk_done_fn done)
{
	return sdk_request_to(srv, request, done, false);
}

/* Complete the request that a control_response answers. */
static void sdk_response(struct sdk_server *srv, fy_generic frame)
{
	struct sdk_pending **pp, *p;
	fy_generic resp;
	const char *id;

	resp = fy_get(frame, "response", fy_invalid);
	id = fy_get(resp, "request_id", "");
	for (pp = &srv->pending; (p = *pp); pp = &p->next)
		if (!strcmp(p->id, id))
			break;
	if (!p) {
		fyai_debug(sdk_server_ctx(srv), "claude-sdk: a response to '%s' is "
			   "ignored", id);
		return;
	}
	*pp = p->next;
	if (fy_equal(fy_get(resp, "subtype", fy_invalid), "error"))
		p->done(srv, p, fy_invalid, fy_get(resp, "error",
						   "the SDK reported an error"));
	else
		p->done(srv, p, fy_get(resp, "response", fy_map_empty), NULL);
	sdk_pending_free(p);
}

/* ---- hooks ---------------------------------------------------------------- */

static void sdk_hooks_free(struct sdk_server *srv)
{
	size_t i;

	for (i = 0; i < srv->nhooks; i++) {
		if (!srv->hooks[i].every)
			regfree(&srv->hooks[i].re);
	}
	free(srv->hooks);
	srv->hooks = NULL;
	srv->nhooks = 0;
}

/*
 * Keep the hooks of an initialize request: for each event, matchers that
 * name the callbacks of the SDK. A matcher is a regular expression of the
 * tool name; none, "" or "*" matches every tool. Returns an error text.
 */
static const char *sdk_hooks_parse(struct sdk_server *srv, fy_generic hooks)
{
	struct sdk_hook *v, *h;
	fy_generic event, matchers, m, ids, id;
	const char *matcher, *ev;

	fy_foreach_key_value(event, matchers, hooks) {
		ev = fy_castp(&event, "");
		fy_foreach(m, matchers) {
			matcher = fy_get(m, "matcher", (const char *)NULL);
			ids = fy_get(m, "hookCallbackIds", fy_seq_empty);
			fy_foreach(id, ids) {
				v = realloc(srv->hooks, (srv->nhooks + 1) *
					    sizeof(*v));
				if (!v)
					return "cannot keep the hooks";
				srv->hooks = v;
				h = &v[srv->nhooks];
				memset(h, 0, sizeof(*h));
				h->every = !matcher || !*matcher ||
					   !strcmp(matcher, "*");
				if (!h->every &&
				    regcomp(&h->re, fy_sprintfa("^(%s)$", matcher),
					    REG_EXTENDED | REG_NOSUB))
					return fy_gb_intern_string(
						fyai_ctx_transient_gb(sdk_server_ctx(srv)),
						fy_sprintfa("the matcher '%s' "
							    "is not a regular "
							    "expression",
							    matcher));
				srv->nhooks++;
				h->event = fyai_ctx_keep_str(sdk_server_ctx(srv), ev);
				h->callback_id = fyai_ctx_keep_str(sdk_server_ctx(srv),
						fy_castp(&id, ""));
				if (!h->event || !h->callback_id)
					return "cannot keep the hooks";
			}
		}
	}
	return NULL;
}

static bool sdk_hook_matches(const struct sdk_hook *h, const char *event,
			     const char *tool)
{
	if (strcmp(h->event, event))
		return false;
	return h->every || !tool || !regexec(&h->re, tool, 0, NULL, 0);
}

static bool sdk_has_hooks(const struct sdk_server *srv, const char *event)
{
	size_t i;

	for (i = 0; i < srv->nhooks; i++)
		if (!strcmp(srv->hooks[i].event, event))
			return true;
	return false;
}

/* The fields that each hook input has, with @event. */
static fy_generic sdk_hook_input(struct sdk_server *srv, const char *event)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(sdk_server_ctx(srv));
	char cwd[PATH_MAX];

	return fy_mapping(gb,
		"hook_event_name", event,
		"session_id", srv->session_id,
		"transcript_path", "",
		"cwd", getcwd(cwd, sizeof(cwd)) ? cwd : "",
		"permission_mode", srv->permission_mode);
}

/* Send a hook callback for @hook with @input; @done gets the output. */
static struct sdk_pending *sdk_hook_call(struct sdk_server *srv,
					 const struct sdk_hook *hook,
					 fy_generic input,
					 const char *tool_use_id,
					 sdk_done_fn done)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(sdk_server_ctx(srv));

	return sdk_request(srv, fy_mapping(gb,
		"subtype", "hook_callback",
		"callback_id", hook->callback_id,
		"input", input,
		"tool_use_id", tool_use_id ? fy_value(gb, tool_use_id) :
			fy_null), done);
}

static void sdk_text_add(char **dst, const char *text)
{
	char *joined;

	if (!text || !*text)
		return;
	if (!*dst) {
		*dst = strdup(text);
		return;
	}
	if (asprintf(&joined, "%s\n%s", *dst, text) < 0)
		return;
	free(*dst);
	*dst = joined;
}

/* ---- decisions on tool calls ---------------------------------------------- */

static void sdk_decision_free(struct sdk_decision *d)
{
	free(d->result_json);
	free(d->reason);
	free(d->context);
	free(d->stop_reason);
	fy_generic_builder_destroy(d->gb);
	free(d);
}

/* Release a decision that the gate has and no response waits for. */
static void sdk_decision_release(struct sdk_server *srv,
				 struct sdk_decision *d)
{
	struct sdk_decision **pp;

	if (!d->answered || d->waiting)
		return;
	for (pp = &srv->decisions; *pp; pp = &(*pp)->next)
		if (*pp == d) {
			*pp = d->next;
			break;
		}
	sdk_decision_free(d);
}

/* The input that the SDK sees now, copied into @gb. */
static fy_generic sdk_decision_input(struct sdk_decision *d,
				     struct fy_generic_builder *gb)
{
	return fy_gb_internalize(gb, fy_is_mapping(d->updated) ? d->updated :
				 d->input);
}

/* Keep @updated, an input that replaces the input, if it is one. */
static void sdk_decision_update(struct sdk_decision *d, fy_generic updated)
{
	if (fy_is_mapping(updated))
		d->updated = fy_gb_internalize(d->gb, updated);
}

static void sdk_allow(struct sdk_server *srv, struct sdk_decision *d)
{
	struct fyai_ctx *ctx = sdk_server_ctx(srv);
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	fy_generic args = fy_invalid, input;

	if (fy_is_mapping(d->updated)) {
		input = fy_gb_internalize(gb, d->updated);
		args = sdk_tool_unview(gb, d->fyai_name,
				       fy_gb_internalize(gb, d->args), input);
	}
	d->answered = true;
	fyai_tool_gate_allow(ctx, d->gate_id, d->index, args);
}

static void sdk_deny(struct sdk_server *srv, struct sdk_decision *d,
		     const char *message, bool stop)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(sdk_server_ctx(srv));

	if (srv->busy)
		srv->denials = fy_append(gb, srv->denials, fy_mapping(gb,
			"tool_name", d->claude_name,
			"tool_use_id", d->tool_use_id,
			"tool_input", sdk_decision_input(d, gb)));
	d->answered = true;
	fyai_tool_gate_deny(sdk_server_ctx(srv), d->gate_id, d->index, message, stop);
}

/*
 * What a call of the fyai tool @name can change. A tool with no entry, such
 * as an MCP tool, can change anything.
 */
static int sdk_tool_effect(const char *name)
{
	const struct fyai_tool_def *def = fyai_tool_find(name);

	return def ? def->effect : FYAI_TOOL_EFFECT_PROCESS;
}

static void sdk_permission_done(struct sdk_server *srv, struct sdk_pending *p,
				fy_generic response, const char *error)
{
	struct sdk_decision *d = p->decision;
	fy_generic updated;

	d->waiting--;
	if (error) {
		sdk_deny(srv, d, fy_sprintfa("the permission request failed: %s",
					     error), false);
	} else if (fy_equal(fy_get(response, "behavior", fy_invalid),
			    "allow")) {
		updated = fy_get(response, "updatedInput", fy_invalid);
		sdk_decision_update(d, updated);
		sdk_allow(srv, d);
	} else {
		sdk_deny(srv, d, fy_get(response, "message",
					"permission was denied"),
			 fy_get(response, "interrupt", false));
	}
	sdk_decision_release(srv, d);
}

/*
 * Decide by the permission mode, the rules and the SDK, after the hooks
 * have not decided. @ask says that a hook asked for a question.
 */
static void sdk_permission(struct sdk_server *srv, struct sdk_decision *d,
			   bool ask)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(sdk_server_ctx(srv));
	struct sdk_pending *p;
	fy_generic input;
	const char *mode = srv->permission_mode;

	input = sdk_decision_input(d, gb);
	if (!ask) {
		if (!strcmp(mode, "bypassPermissions") ||
		    sdk_rules_match(&srv->allow, d->claude_name, d->fyai_name,
				    input) ||
		    sdk_tool_effect(d->fyai_name) == FYAI_TOOL_EFFECT_NONE ||
		    (!strcmp(mode, "acceptEdits") &&
		     sdk_tool_effect(d->fyai_name) ==
				FYAI_TOOL_EFFECT_FILES)) {
			sdk_allow(srv, d);
			return;
		}
	}
	/* With no one to ask, a call that needs permission does not run. */
	if (!strcmp(mode, "dontAsk") || !srv->can_use_tool) {
		sdk_deny(srv, d, fy_sprintfa("permission to use %s was not "
					     "granted", d->claude_name), false);
		return;
	}
	p = sdk_request(srv, fy_mapping(gb,
		"subtype", "can_use_tool",
		"tool_name", d->claude_name,
		"input", input,
		"permission_suggestions", fy_seq_empty,
		"blocked_path", fy_null,
		"tool_use_id", d->tool_use_id,
		"decision_reason", d->reason ? fy_value(gb, d->reason) : fy_null),
		sdk_permission_done);
	if (!p) {
		sdk_deny(srv, d, "the permission request could not be sent",
			 true);
		return;
	}
	p->decision = d;
	d->waiting++;
}

/* Fold the output of a PreToolUse hook into the decision. */
static void sdk_pre_hook_done(struct sdk_server *srv, struct sdk_pending *p,
			      fy_generic out, const char *error)
{
	struct sdk_decision *d = p->decision;
	fy_generic specific, updated;
	const char *decision, *reason;

	d->waiting--;
	if (error) {
		d->verdict = SDK_DENY;
		sdk_text_add(&d->reason, fy_sprintfa("a hook failed: %s",
						     error));
	} else {
		specific = fy_get(out, "hookSpecificOutput", fy_invalid);
		decision = fy_get(specific, "permissionDecision", "");
		reason = fy_get(specific, "permissionDecisionReason",
				fy_get(out, "reason", ""));
		/* The old form: a decision of the output. */
		if (!*decision && fy_equal(fy_get(out, "decision", fy_invalid),
					   "block"))
			decision = "deny";
		if (!strcmp(decision, "deny")) {
			d->verdict = SDK_DENY;
			sdk_text_add(&d->reason, reason);
		} else if (!strcmp(decision, "ask") && d->verdict != SDK_DENY) {
			d->verdict = SDK_ASK;
			sdk_text_add(&d->reason, reason);
		} else if (!strcmp(decision, "allow") &&
			   d->verdict == SDK_NONE) {
			d->verdict = SDK_ALLOW;
		}
		updated = fy_get(specific, "updatedInput", fy_invalid);
		sdk_decision_update(d, updated);
		if (fy_equal(fy_get(out, "continue", fy_invalid), false)) {
			d->stop = true;
			sdk_text_add(&d->stop_reason,
				     fy_get(out, "stopReason", ""));
		}
	}
	if (d->waiting)
		return;
	if (d->stop)
		sdk_deny(srv, d, d->stop_reason ? d->stop_reason :
			 "a hook stopped the turn", true);
	else if (d->verdict == SDK_DENY)
		sdk_deny(srv, d, d->reason ? d->reason :
			 "a hook denied the tool call", false);
	else if (d->verdict == SDK_ALLOW)
		sdk_allow(srv, d);
	else
		sdk_permission(srv, d, d->verdict == SDK_ASK);
	sdk_decision_release(srv, d);
}

static struct sdk_decision *sdk_decision_new(struct sdk_server *srv,
					     uint64_t id, size_t index,
					     fy_generic call, bool after)
{
	struct fyai_ctx *ctx = sdk_server_ctx(srv);
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	struct sdk_decision *d;
	struct fy_generic_builder_cfg bcfg = {
		.flags = FYGBCF_SCOPE_LEADER,
	};
	const char *name, *view;
	fy_generic args, input;

	d = calloc(1, sizeof(*d));
	if (!d)
		return NULL;
	d->gb = fy_generic_builder_create(&bcfg);
	if (!d->gb) {
		free(d);
		return NULL;
	}
	d->updated = fy_invalid;
	d->gate_id = id;
	d->index = index;
	d->after = after;
	name = fyai_tool_call_name(ctx, call);
	args = fyai_tool_call_args(ctx, call);
	if (!fy_is_mapping(args))
		args = fy_map_empty;
	view = sdk_tool_view(gb, name, args, &input);
	d->claude_name = fy_gb_intern_string(d->gb, view);
	d->fyai_name = fy_gb_intern_string(d->gb, name);
	d->args = fy_gb_internalize(d->gb, args);
	d->input = fy_gb_internalize(d->gb, fy_is_valid(input) ? input :
				     fy_map_empty);
	d->tool_use_id = fy_gb_intern_string(d->gb, fyai_tool_call_id(ctx, call));
	if (!d->claude_name || !d->fyai_name || fy_is_invalid(d->args) ||
	    fy_is_invalid(d->input) || !d->tool_use_id) {
		sdk_decision_free(d);
		return NULL;
	}
	d->next = srv->decisions;
	srv->decisions = d;
	return d;
}

static void sdk_gate_before(struct fyai_ctx *ctx, uint64_t id, size_t index,
			    fy_generic call, void *data)
{
	struct sdk_server *srv = data;
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	const struct sdk_rule *rule;
	struct sdk_decision *d;
	struct sdk_pending *p;
	fy_generic input, hook_input;
	size_t i;

	d = sdk_decision_new(srv, id, index, call, false);
	if (!d) {
		fyai_tool_gate_deny(ctx, id, index,
				    "the tool call could not be decided", true);
		return;
	}
	input = sdk_decision_input(d, gb);
	rule = sdk_rules_match(&srv->deny, d->claude_name, d->fyai_name, input);
	if (rule) {
		sdk_deny(srv, d, fy_sprintfa("permission to use %s is denied",
					     d->claude_name), false);
		sdk_decision_release(srv, d);
		return;
	}
	hook_input = fy_assoc(gb, sdk_hook_input(srv, "PreToolUse"),
			      "tool_name", d->claude_name,
			      "tool_input", input,
			      "tool_use_id", d->tool_use_id);
	d->waiting++;		/* the loop below holds the decision */
	for (i = 0; i < srv->nhooks; i++) {
		if (!sdk_hook_matches(&srv->hooks[i], "PreToolUse",
				      d->claude_name))
			continue;
		p = sdk_hook_call(srv, &srv->hooks[i], hook_input,
				  d->tool_use_id, sdk_pre_hook_done);
		if (!p)
			continue;
		p->decision = d;
		d->waiting++;
	}
	if (--d->waiting)
		return;
	sdk_permission(srv, d, false);
	sdk_decision_release(srv, d);
}

static void sdk_post_answer(struct sdk_server *srv, struct sdk_decision *d)
{
	d->answered = true;
	fyai_tool_gate_done(sdk_server_ctx(srv), d->gate_id, d->index,
			    d->stop ? (d->stop_reason ? d->stop_reason :
				       "a hook stopped the turn") : d->context,
			    d->stop);
}

static void sdk_post_hook_done(struct sdk_server *srv, struct sdk_pending *p,
			       fy_generic out, const char *error)
{
	struct sdk_decision *d = p->decision;
	fy_generic specific;

	d->waiting--;
	if (!error) {
		specific = fy_get(out, "hookSpecificOutput", fy_invalid);
		sdk_text_add(&d->context, fy_get(specific, "additionalContext",
						 ""));
		if (fy_equal(fy_get(out, "decision", fy_invalid), "block"))
			sdk_text_add(&d->context, fy_get(out, "reason", ""));
		if (fy_equal(fy_get(out, "continue", fy_invalid), false)) {
			d->stop = true;
			sdk_text_add(&d->stop_reason,
				     fy_get(out, "stopReason", ""));
		}
	} else {
		fyai_warning(sdk_server_ctx(srv), "claude-sdk: a PostToolUse hook failed: "
			     "%s", error);
	}
	if (d->waiting)
		return;
	sdk_post_answer(srv, d);
	sdk_decision_release(srv, d);
}

static void sdk_gate_after(struct fyai_ctx *ctx, uint64_t id, size_t index,
			   fy_generic call, fy_generic result, bool ok,
			   void *data)
{
	struct sdk_server *srv = data;
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	struct sdk_decision *d;
	struct sdk_pending *p;
	fy_generic input;
	const char *event;
	char *cause;
	size_t i;

	event = ok ? "PostToolUse" : "PostToolUseFailure";
	if (!sdk_has_hooks(srv, event)) {
		fyai_tool_gate_done(ctx, id, index, NULL, false);
		return;
	}
	d = sdk_decision_new(srv, id, index, call, true);
	if (!d) {
		fyai_tool_gate_done(ctx, id, index, NULL, false);
		return;
	}
	input = fy_assoc(gb, sdk_hook_input(srv, event),
			 "tool_name", d->claude_name,
			 "tool_input", sdk_decision_input(d, gb),
			 "tool_use_id", d->tool_use_id);
	if (ok) {
		input = fy_assoc(gb, input, "tool_response", result);
	} else {
		cause = fyai_tool_error_cause(result);
		input = fy_assoc(gb, input, "error",
				 cause ? cause : "the tool call failed");
		free(cause);
	}
	d->waiting++;
	for (i = 0; i < srv->nhooks; i++) {
		if (!sdk_hook_matches(&srv->hooks[i], event, d->claude_name))
			continue;
		p = sdk_hook_call(srv, &srv->hooks[i], input, d->tool_use_id,
				  sdk_post_hook_done);
		if (!p)
			continue;
		p->decision = d;
		d->waiting++;
	}
	if (--d->waiting)
		return;
	sdk_post_answer(srv, d);
	sdk_decision_release(srv, d);
}

static const struct fyai_tool_gate_ops sdk_gate_ops = {
	.before = sdk_gate_before,
	.after = sdk_gate_after,
};

/* True when the session decides on tool calls: else they run as they come. */
static bool sdk_gate_needed(const struct sdk_server *srv)
{
	if (strcmp(srv->permission_mode, "bypassPermissions") || srv->deny.n)
		return true;
	return sdk_has_hooks(srv, "PreToolUse") ||
	       sdk_has_hooks(srv, "PostToolUse") ||
	       sdk_has_hooks(srv, "PostToolUseFailure");
}

/* ---- hooks that the front end waits for ----------------------------------- */

static void sdk_wait_free(struct sdk_wait *w)
{
	free(w->reason);
	free(w->context);
	free(w->stop_reason);
	memset(w, 0, sizeof(*w));
}

static void sdk_wait_done(struct sdk_server *srv, struct sdk_pending *p,
			  fy_generic out, const char *error)
{
	struct sdk_wait *w = p->wait;
	fy_generic specific;

	w->waiting--;
	if (error) {
		fyai_warning(sdk_server_ctx(srv), "claude-sdk: a hook failed: %s", error);
		return;
	}
	specific = fy_get(out, "hookSpecificOutput", fy_invalid);
	sdk_text_add(&w->context, fy_get(specific, "additionalContext", ""));
	if (fy_equal(fy_get(out, "decision", fy_invalid), "block")) {
		w->block = true;
		sdk_text_add(&w->reason, fy_get(out, "reason", ""));
	}
	if (fy_equal(fy_get(out, "continue", fy_invalid), false)) {
		w->stop = true;
		sdk_text_add(&w->stop_reason, fy_get(out, "stopReason", ""));
	}
}

/*
 * Call the hooks of @event with @input and wait for their outputs. This
 * runs the event loop: call it only from the loop of the command, between
 * turns.
 */
static int sdk_hooks_wait(struct sdk_server *srv, const char *event,
			  fy_generic input, struct sdk_wait *w)
{
	struct fyai_event_loop *el = fyai_ctx_loop(sdk_server_ctx(srv));
	struct sdk_pending *p;
	size_t i;
	int rc;

	memset(w, 0, sizeof(*w));
	for (i = 0; i < srv->nhooks; i++) {
		if (!sdk_hook_matches(&srv->hooks[i], event, NULL))
			continue;
		p = sdk_hook_call(srv, &srv->hooks[i], input, NULL,
				  sdk_wait_done);
		if (!p)
			continue;
		p->wait = w;
		w->waiting++;
	}
	while (w->waiting && !srv->failed && !fyrpc_conn_closed(srv->conn)) {
		rc = fyai_event_loop_step(el, -1);
		fyai_error_check(sdk_server_ctx(srv), rc >= 0, err,
				 "claude-sdk: the event loop stopped");
	}
	return w->waiting ? -1 : 0;
err:
	return -1;
}

/* ---- MCP servers of the SDK ----------------------------------------------- */

static void sdk_mcp_done(struct sdk_server *srv, struct sdk_pending *p,
			 fy_generic response, const char *error)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(sdk_server_ctx(srv));
	fy_generic reply, id;

	if (!p->tunnel->conn)
		return;
	reply = fy_get(response, "mcp_response", fy_invalid);
	if (error && p->rpc_id_json) {
		/* The request of the server still needs its answer. */
		id = fyut_parse_json_string(gb, p->rpc_id_json);
		reply = fy_mapping(gb, "jsonrpc", "2.0", "id", id,
			"error", fy_mapping(gb, "code", -32603LL,
					    "message", error));
	}
	if (fy_is_mapping(reply))
		fyrpc_conn_tunnel_receive(p->tunnel->conn, reply);
}

/* Carry a frame of fyai to an MCP server of the SDK. */
static int sdk_mcp_send(void *userdata, fy_generic frame)
{
	struct sdk_tunnel *t = userdata;
	struct sdk_server *srv = t->srv;
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(sdk_server_ctx(srv));
	struct sdk_pending *p;
	fy_generic id;
	const char *json;

	p = sdk_request_to(srv, fy_mapping(gb,
		"subtype", "mcp_message",
		"server_name", t->name,
		"message", frame), sdk_mcp_done, t->uplink);
	if (!p)
		return -1;
	p->tunnel = t;
	id = fy_get(frame, "id", fy_invalid);
	if (fy_is_valid(id) && fy_is_valid(fy_get(frame, "method", fy_invalid))) {
		json = fyut_emit_json_string(gb, id);
		p->rpc_id_json = json ? strdup(json) : NULL;
	}
	return 0;
}

#define SDK_REPLY_MAX 80

/* The id of a stored turn on the wire: its arena word, in hexadecimal. */
static void sdk_turn_id(fy_generic turn, char id[SDK_TURN_ID_SIZE])
{
	snprintf(id, SDK_TURN_ID_SIZE, "%llx", (unsigned long long)turn.v);
}

/*
 * The first line of the last reply of @turn, bounded: what the recap of a
 * client says of it. A wire turn carries no assistant message. Null when
 * the turn has no reply.
 */
static fy_generic sdk_turn_reply(struct fyai_ctx *ctx,
				 struct fy_generic_builder *gb, fy_generic turn)
{
	fy_generic msgs = fy_get(turn, "messages", fy_seq_empty), m, text;
	const char *t;
	size_t i, len;

	for (i = fy_len(msgs); i-- > 0;) {
		m = fy_get(msgs, i);
		if (!fy_equal(fy_get(m, "role", fy_invalid), "assistant") &&
		    !fy_equal(fy_get(m, "type", fy_invalid), "message"))
			continue;
		text = fyai_item_text(ctx, m);
		if (!fy_is_string(text))
			return fy_null;
		t = fy_castp(&text, "");
		len = strcspn(t, "\n");
		return fy_stringf(gb, "%.*s", (int)(len > SDK_REPLY_MAX ?
						   SDK_REPLY_MAX : len), t);
	}
	return fy_null;
}

/*
 * Answer `fyai_sync {have, depth}`: the turns of the branch that the client
 * lacks. @have lists the ids of turns the client holds. The turns after the
 * newest of them go, oldest first, each with its id, and @base names that
 * newest turn. When the client holds none of the turns of this chain, or
 * more than SDK_SYNC_MAX turns follow the one it holds, @base is null and
 * the newest @depth turns are sent, extended back to the start of the
 * oldest included exchange, with @more true when older turns exist. An id
 * not in this chain matches nothing.
 */
static fy_generic sdk_model_sync(struct sdk_server *srv, fy_generic req)
{
	struct fyai_ctx *ctx = sdk_server_ctx(srv);
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	struct fyai_turn_stack stack = { 0 };
	long long depth = fy_get(req, "depth", 64LL);
	fy_generic have = fy_get(req, "have", fy_seq_empty), turns = fy_seq_empty;
	fy_generic id_v, base = fy_null, head = fy_null;
	char id[SDK_TURN_ID_SIZE], epoch[24];
	size_t i, begin;
	bool found, more;

	/* A branch with no turn has nothing to send: the client drops what it
	 * held. */
	if (!fy_is_valid(ctx->turn->last_message) ||
	    fy_is_null(ctx->turn->last_message)) {
		snprintf(epoch, sizeof(epoch), "%llx",
			 (unsigned long long)srv->epoch);
		return fy_mapping(gb, "epoch", fy_value(gb, epoch), "head",
				  fy_null, "base", fy_null, "turns",
				  fy_seq_empty, "more", false);
	}
	if (fyai_turn_stack_init(&stack, ctx->turn->last_message, fy_invalid))
		return fy_invalid;
	if (depth < 1)
		depth = 1;
	/* The newest turn the client holds. */
	begin = stack.count > (size_t)depth ? stack.count - (size_t)depth : 0;
	for (i = stack.count; i-- > 0;) {
		sdk_turn_id(stack.items[i], id);
		found = false;
		fy_foreach(id_v, have)
			if (fy_equal(id_v, id)) {
				found = true;
				break;
			}
		if (!found)
			continue;
		if (stack.count - i - 1 <= SDK_SYNC_MAX) {
			base = fy_value(gb, id);
			begin = i + 1;
		}
		break;
	}
	/*
	 * Start the sync window on an exchange boundary: the display output
	 * of an exchange references tool results across all of its turns, so
	 * the client must receive the exchange starting at its user message.
	 */
	if (!fy_is_string(base))
		while (begin > 0 &&
		       !fyai_turn_has_user_message(stack.items[begin]))
			begin--;
	more = !fy_is_string(base) && begin > 0;
	for (i = begin; i < stack.count; i++) {
		fyai_sync_trace(sdk_server_ctx(srv),
				"worker: turn %zu has %zu messages and %zu "
				"display outputs",
				i,
				fy_len(fy_get(stack.items[i], "messages", fy_seq_empty)),
				fy_len(fy_get(stack.items[i], "display_outputs",
				 fy_seq_empty)));
		sdk_turn_id(stack.items[i], id);
		turns = fy_append(gb, turns, fy_assoc(gb,
			fyai_turn_wire(gb, stack.items[i]), "id",
			fy_value(gb, id), "reply",
			sdk_turn_reply(ctx, gb, stack.items[i])));
	}
	if (stack.count) {
		sdk_turn_id(stack.items[stack.count - 1], id);
		head = fy_value(gb, id);
	}
	fyai_sync_trace(sdk_server_ctx(srv),
			"worker: held %zu ids, chain %zu turns, base %s, "
			"sent %zu",
			fy_len(have), stack.count,
			fy_is_string(base) ? "found" : "none",
			stack.count - begin);
	fyai_turn_stack_cleanup(&stack);
	snprintf(srv->client_head, sizeof(srv->client_head), "%s",
		 fy_is_string(head) ? fy_castp(&head, "") : "");
	snprintf(epoch, sizeof(epoch), "%llx",
		 (unsigned long long)srv->epoch);
	return fy_mapping(gb, "epoch", fy_value(gb, epoch), "head", head,
			  "base", base, "turns", turns, "more", more);
}

/*
 * Queue the slash command @line of a remote client behind the inputs before
 * it: it runs between turns, as a typed command does.
 */
/* Keep the command of @id, which ran on @branch, for its output. */
static void sdk_record_add(struct sdk_server *srv, const char *id,
			   const char *branch)
{
	struct sdk_record *r, **link;
	size_t n = 0;

	r = calloc(1, sizeof(*r));
	if (!r)
		return;
	r->id = strdup(id);
	r->branch = strdup(branch);
	if (!r->id || !r->branch) {
		free(r->id);
		free(r->branch);
		free(r);
		return;
	}
	r->turns_run = srv->turns_run;
	/* The oldest go: a command with no output never comes back. */
	for (link = &srv->records; *link; link = &(*link)->next)
		if (++n >= SDK_RECORDS_MAX) {
			struct sdk_record *old = *link;

			*link = old->next;
			free(old->id);
			free(old->branch);
			free(old);
			break;
		}
	for (link = &srv->records; *link; link = &(*link)->next)
		;
	*link = r;
}

static void sdk_record_free(struct sdk_server *srv)
{
	struct sdk_record *r;

	while ((r = srv->records)) {
		srv->records = r->next;
		free(r->id);
		free(r->branch);
		free(r);
	}
}

/*
 * Store the command of @id with @output when no turn ran since: the head is
 * the head of the session now, which the commands before it moved.
 */
static void sdk_record_take(struct sdk_server *srv, const char *id,
			    const char *line, const char *output)
{
	struct fyai_ctx *ctx = sdk_server_ctx(srv);
	struct sdk_record *r, **link;
	char *text;

	for (link = &srv->records; (r = *link); link = &r->next)
		if (!strcmp(r->id, id))
			break;
	if (!r)
		return;
	*link = r->next;
	if (!srv->busy && r->turns_run == srv->turns_run) {
		text = output ? strdup(output) : NULL;
		fyai_command_record(ctx, line, ctx->turn->last_message,
				    r->branch, text);
		free(text);
	}
	free(r->id);
	free(r->branch);
	free(r);
}

static void sdk_model_command_run(struct sdk_server *srv, struct sdk_input *in);
static void sdk_adopt_finish(struct sdk_server *srv);
static void sdk_reg_promote(struct sdk_server *srv);
static void sdk_adopt_swap(struct sdk_server *srv);
static void sdk_turn(struct sdk_server *srv, const struct sdk_input *in);

/* A line of the client waits for its turn: the turn is as good as running. */
static bool sdk_turn_queued(const struct sdk_server *srv)
{
	const struct sdk_input *in;

	for (in = srv->head; in; in = in->next)
		if (!in->command_id)
			return true;
	return false;
}

/*
 * True if the worker has no active turn, queued input or event, open
 * questions, active jobs, scheduled waits, watched members, or open tasks. The server uses this
 * to reap parked workers (doc/fyai-fleet-sdd.md, section 6.2).
 */
static bool sdk_settled(const struct sdk_server *srv)
{
	struct fyai_ctx *ctx = sdk_server_ctx((struct sdk_server *)srv);
	fy_generic open;

	open = fy_get(fyai_uimodel_get(ctx, FYAI_UI_QUESTIONS), "open",
		      fy_seq_empty);
	return !srv->busy && !sdk_turn_queued(srv) && fy_empty(open) &&
	       !fyai_waitq_events_queued(ctx->waitq) &&
	       !fyai_jobs_active(ctx->jobs) && !fyai_waits_scheduled(ctx->waitq) &&
	       !fyai_fleet_watch_live(ctx) && fy_empty(fyai_fleet_tasks_open(ctx)) &&
	       !fyai_mcp_has_sources(ctx->mcp);
}

static void sdk_model_command(struct sdk_server *srv, fy_generic id,
			      const char *line)
{
	struct fyai_ctx *ctx = sdk_server_ctx(srv);
	struct fyai_scratch_state st;
	struct sdk_input *in;

	if (!fy_is_string(id) || fy_str_empty(line) || line[0] != '/') {
		sdk_respond(srv, id, fy_invalid, "a command starts with '/'");
		return;
	}
	in = calloc(1, sizeof(*in));
	if (in) {
		in->text = strdup(line);
		in->command_id = strdup(fy_castp(&id, ""));
	}
	if (!in || !in->text || !in->command_id) {
		if (in) {
			free(in->text);
			free(in->command_id);
			free(in);
		}
		sdk_respond(srv, id, fy_invalid, "cannot queue the command");
		return;
	}
	/* A command that cannot disturb a turn runs beside it, as in a local
	 * session; the others wait for the turn. */
	if ((srv->busy || sdk_turn_queued(srv)) && !ctx->screen->cmd_call &&
	    !fyai_skill_user_line(ctx, line) &&
	    fyai_session_slash_immediate(ctx, line, true)) {
		if (!fyai_scratch_enter(ctx, &st)) {
			sdk_model_command_run(srv, in);
			fyai_scratch_leave(ctx, &st);
			free(in->command_id);
			free(in->text);
			free(in);
			return;
		}
	}
	*srv->tail = in;
	srv->tail = &in->next;
}

/*
 * Run a slash command of a remote client. Its output enters the log store
 * through the span of the command; the answer says only that it ran. An
 * async command answers when it is done.
 */
static void sdk_model_command_run(struct sdk_server *srv, struct sdk_input *in)
{
	struct fyai_ctx *ctx = sdk_server_ctx(srv);
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	bool status, transcript;
	int rc;

	/* The client may store the command with its output: the head says
	 * that nothing moved it meanwhile. */
	status = fyai_cmd_session_is_status(in->text + 1);
	transcript = !status && !fyai_skill_user_line(ctx, in->text) &&
		     !strcmp(ctx->cfg->command_output, "transcript");
	if (transcript)
		sdk_record_add(srv, in->command_id, fyai_ctx_branch(ctx));
	fyai_uilog_request(ctx, in->command_id);
	fyai_uilog_status(ctx, status);
	if (transcript)
		fyai_echo_user_turn(ctx, in->text);
	rc = fyai_session_slash(ctx, in->text);
	fyai_uilog_status(ctx, false);
	fyai_uilog_request(ctx, NULL);
	if (ctx->screen->cmd_call) {
		srv->command_id = in->command_id;
		in->command_id = NULL;
		return;
	}
	sdk_respond(srv, fy_value(gb, in->command_id), fy_invalid,
		    rc == 1 ? "the command ends the session of the client" :
		    rc ? "the command failed" : NULL);
	/* Complete pending /background handoff after queueing response. */
	if (!rc)
		sdk_adopt_finish(srv);
	/* Execute /continue after acknowledging the command. */
	if (!rc && ctx->turn->continue_requested) {
		struct sdk_input run = { .resume = true };

		ctx->turn->continue_requested = false;
		sdk_turn(srv, &run);
	}
}

static void sdk_respond_init(struct sdk_server *srv, fy_generic id);

/* The servers have settled: answer the initialize that waits for them. */
static void sdk_mcp_started(struct sdk_server *srv)
{
	srv->mcp_starting = false;
	if (!srv->init_id)
		return;
	sdk_respond_init(srv, fy_value(fyai_ctx_transient_gb(sdk_server_ctx(srv)),
				       srv->init_id));
	free(srv->init_id);
	srv->init_id = NULL;
}

/* Start the servers of --mcp-config and wait until each has settled. */
static int sdk_mcp_start(struct sdk_server *srv, const char *config)
{
	struct fyai_ctx *ctx = sdk_server_ctx(srv);
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	struct fyai_event_loop *el = fyai_ctx_loop(ctx);
	struct sdk_tunnel *t;
	fy_generic servers, name, server, fconf;
	const char *nm, *type, *why;
	int rc;

	srv->mcp_starting = true;
	servers = sdk_mcp_servers(gb, config, &why);
	fyai_error_check(ctx, fy_is_valid(servers), err,
			 "claude-sdk: --mcp-config: %s", why);
	fy_foreach_key_value(name, server, servers) {
		nm = fy_castp(&name, "");
		type = fy_get(server, "type", "stdio");
		if (!strcmp(type, "sdk")) {
			t = calloc(1, sizeof(*t));
			fyai_error_check(ctx, t, err,
					 "claude-sdk: cannot keep MCP server "
					 "'%s'", nm);
			t->srv = srv;
			t->name = fyai_ctx_keep_str(ctx, nm);
			t->next = srv->tunnels;
			srv->tunnels = t;
			fyai_error_check(ctx, t->name, err,
					 "claude-sdk: cannot keep MCP server "
					 "'%s'", nm);
			rc = fyai_mcp_add_tunnel(ctx->mcp, nm, sdk_mcp_send, t,
						 &t->conn);
		} else if (!strcmp(type, "http")) {
			fconf = fy_mapping(gb,
				"transport", "streamable-http",
				"endpoint", fy_get(server, "url", ""));
			rc = fyai_mcp_add(ctx->mcp, nm, fconf);
		} else {
			fconf = fy_mapping(gb,
				"command", fy_get(server, "command", ""),
				"args", fy_get(server, "args", fy_seq_empty));
			if (fy_is_mapping(fy_get(server, "env", fy_invalid)))
				fconf = fy_assoc(gb, fconf, "env",
						 fy_get(server, "env", fy_invalid));
			rc = fyai_mcp_add(ctx->mcp, nm, fconf);
		}
		if (rc)		/* the MCP client says why */
			goto err;
	}
	while (!fyai_mcp_settled(ctx->mcp) && !srv->failed) {
		rc = fyai_event_loop_step(el, -1);
		fyai_error_check(ctx, rc >= 0, err,
				 "claude-sdk: the event loop stopped");
	}
	fyai_mcp_publish_tools(ctx->mcp);
	rc = fyai_request_state_apply(ctx);
	fyai_error_check(ctx, !rc, err,
			 "claude-sdk: cannot apply the MCP tools");
	sdk_mcp_started(srv);
	return 0;
err:
	sdk_mcp_started(srv);
	return -1;
}

/* The MCP servers as the SDK reports them, in @gb. */
static fy_generic sdk_mcp_status(struct sdk_server *srv,
				 struct fy_generic_builder *gb)
{
	fy_generic rows, row, out;
	const char *state;

	out = fy_seq_empty;
	rows = fyai_mcp_status_data((sdk_server_ctx(srv))->mcp, gb);
	fy_foreach(row, rows) {
		state = fy_get(row, "state", "");
		out = fy_append(gb, out, fy_mapping(gb,
			"name", fy_get(row, "server", ""),
			"status", !strcmp(state, "ready") ? "connected" :
				!strcmp(state, "connecting") ? "pending" :
				"failed"));
	}
	return out;
}

/* ---- the model of the session --------------------------------------------- */

/* Store @model for the session, or the default model for NULL. */
static const char *sdk_set_model(struct sdk_server *srv, const char *model)
{
	struct fyai_ctx *ctx = sdk_server_ctx(srv);
	fy_generic saved;
	bool own;
	int rc;

	if (srv->busy)
		return "a turn is running";
	/* No model is the model that the session started with. */
	if (!model)
		model = srv->model;
	if (!model)
		return "the session has no model to return to";
	/*
	 * The request is in the transient builder: use it, and release only a
	 * builder that this change made.
	 */
	own = !ctx->transient->gb;
	rc = fyai_setup_transient_builder(ctx);
	if (rc)
		return "cannot prepare the change";
	/* As in Claude Code, the model changes for this process alone. */
	saved = ctx->cfg->config_session;
	rc = fyai_config_invocation_set(ctx, "model",
					fy_value(ctx->transient->gb, model));
	if (!rc)
		rc = fyai_auth_resolve(ctx);
	if (!rc)
		rc = fyai_request_state_apply(ctx);
	if (rc) {
		/* A model that cannot be used leaves the session as it was. */
		ctx->cfg->config_session = saved;
		if (fyai_config_rederive(ctx) || fyai_auth_resolve(ctx) ||
		    fyai_request_state_apply(ctx))
			fyai_error(ctx, "claude-sdk: cannot restore the model");
	}
	if (own)
		fyai_cleanup_transient_builder(ctx);
	else
		ctx->transient->autorelease = true;
	if (!rc)
		return NULL;
	return fy_gb_intern_string(ctx->cfg->gb,
			fy_sprintfa("the model '%s' cannot be used", model));
}

/*
 * Make the agents of the SDK personas of the session: the description, the
 * prompt, the tools and the model of each. Returns an error text.
 */
static const char *sdk_agents(struct sdk_server *srv, fy_generic agents)
{
	struct fyai_ctx *ctx = sdk_server_ctx(srv);
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	fy_generic name, agent, persona, tools, tool, allow;
	const char *nm, *model, *word;
	int rc;

	fy_foreach_key_value(name, agent, agents) {
		nm = fy_castp(&name, "");
		persona = fy_mapping(gb,
			"description", fy_get(agent, "description", ""),
			"system_prompt", fy_get(agent, "prompt", ""));
		/* The tools of the agent, by the names of fyai. */
		tools = fy_get(agent, "tools", fy_invalid);
		if (fy_is_sequence(tools)) {
			allow = fy_seq_empty;
			fy_foreach(tool, tools) {
				word = fy_castp(&tool, "");
				allow = sdk_tools_add(gb, allow, word,
						      strlen(word));
			}
			persona = fy_assoc(gb, persona, "tools", allow);
		} else if (fy_is_valid(tools) && !fy_is_null(tools)) {
			return fy_gb_intern_string(gb,
				fy_sprintfa("agent '%s' gives tools that are "
					    "not a list", nm));
		}
		/* A model alias of Claude Code names no model of fyai. */
		model = fy_get(agent, "model", "");
		if (*model && strcmp(model, "inherit") && strcmp(model, "sonnet") &&
		    strcmp(model, "opus") && strcmp(model, "haiku"))
			persona = fy_assoc(gb, persona, "model", model);
		rc = fyai_config_invocation_set(ctx,
			fy_sprintfa("agent/personas/%s", nm), persona);
		if (rc)
			return fy_gb_intern_string(gb,
				fy_sprintfa("agent '%s' is not a valid "
					    "persona", nm));
		srv->agents = fy_append(ctx->cfg->gb, srv->agents,
					fy_value(ctx->cfg->gb, nm));
	}
	/* The agent tool lists the personas of the request. */
	rc = fyai_request_state_apply(ctx);
	return rc ? "the agents cannot be offered" : NULL;
}

/* The context window as the SDK reports it. */
static fy_generic sdk_context_usage(struct sdk_server *srv,
				    struct fy_generic_builder *gb)
{
	struct fyai_ctx *ctx = sdk_server_ctx(srv);
	long long used, window;

	used = ctx->usage->last_call_input + ctx->usage->last_call_output;
	window = fyai_context_window(ctx);
	return fy_mapping(gb,
		"categories", fy_sequence(gb, fy_mapping(gb,
			"name", "Messages", "tokens", used,
			"color", "#808080")),
		"totalTokens", used,
		"maxTokens", window,
		"rawMaxTokens", window,
		"percentage", window > 0 ? 100.0 * (double)used /
				(double)window : 0.0,
		"model", ctx->cfg->model ? ctx->cfg->model : "",
		"isAutoCompactEnabled", false,
		"memoryFiles", fy_seq_empty,
		"mcpTools", fy_seq_empty,
		"agents", fy_seq_empty);
}

/* A frame of the UI model for the client. */
static void sdk_model_frame(void *data, fy_generic frame)
{
	struct sdk_server *srv = data;
	struct fy_generic_builder *gb;
	fy_generic answer, root;
	long long updated;

	if (!srv->model_stream)
		return;
	/*
	 * When the head moves, the turns that follow what the client holds go
	 * to it before the store that names the head: it draws from them as a
	 * local session does, with no round trip.
	 */
	if (srv->client_head[0] &&
	    fy_equal(fy_get(frame, "store", fy_invalid), "session")) {
		root = fy_get(frame, "root", fy_invalid);
		updated = fy_get(fy_get(root, "head", fy_invalid), "updated", 0LL);
		gb = fyai_ctx_transient_gb(sdk_server_ctx(srv));
		if (gb && updated && updated != srv->push_updated) {
			srv->push_updated = updated;
			answer = sdk_model_sync(srv, fy_mapping(gb, "have",
				fy_sequence(gb, srv->client_head),
				"depth", 64LL));
			if (fy_is_valid(answer))
				sdk_send(srv, fy_mapping("type", "fyai",
					"subtype", "history",
					"updated", updated,
					"response", answer));
		}
	}
	sdk_send(srv, frame);
}

/* A frame of the UI model of a sub-agent for the client. */
static void sdk_agent_frame(void *data, fy_generic frame)
{
	struct sdk_server *srv = data;

	if (srv->model_stream)
		sdk_send(srv, frame);
}

/*
 * Stream the UI model to the client that asked for it: each open text whole,
 * then the root of each store, then each change. The texts go first, so a
 * store never names a text the client does not have.
 */
static void sdk_model_start(struct sdk_server *srv, fy_generic id)
{
	struct fyai_ctx *ctx = sdk_server_ctx(srv);
	enum fyai_ui_store store;
	/* Preserve an existing transient builder owned by an in-flight turn. */
	bool own = !ctx->transient->gb;

	if (!srv->model_wanted) {
		srv->model_stream = false;
		fyai_agents_ui_stop(ctx);
		return;
	}
	srv->stream.source = ctx;
	srv->stream.emit = sdk_model_frame;
	srv->stream.data = srv;
	if (!srv->model_stream && fyai_uistream_start(&srv->stream)) {
		fyai_warning(ctx, "claude-sdk: cannot stream the UI model");
		return;
	}
	/* A client that draws the model answers a question of the model: the
	 * tools of a request were made before it came, so make them again. */
	if (!srv->model_stream && fyai_setup_transient_builder(ctx) == 0) {
		ctx->toolspec->spec = fy_invalid;
		(void)fyai_request_state_apply(ctx);
	}
	if (own)
		fyai_cleanup_transient_builder(ctx);
	srv->model_stream = true;
	/* The server of a session sends the snapshot to the client that asked
	 * for it alone: it ends at the second marker. */
	sdk_send(srv, fy_mapping("type", "fyai", "subtype", "snapshot",
				 "phase", "begin", "request_id", id));
	/* The status that the model set stays across a resume. */
	fyai_session_pstatus_restore(ctx);
	/* The state goes first: the client opens its display with it. */
	fyai_uimodel_state_update(ctx);
	fyai_uistream_texts(&srv->stream);
	fyai_uistream_store(&srv->stream, FYAI_UI_STATE);
	/* The terminal of the client reports how to resume this session. */
	fyai_session_resume_publish(ctx);
	for (store = 0; store < FYAI_UI_STORE_COUNT; store++)
		if (store != FYAI_UI_STATE)
			fyai_uistream_store(&srv->stream, store);
	fyai_agents_ui_start(ctx, sdk_agent_frame, srv);
	sdk_send(srv, fy_mapping("type", "fyai", "subtype", "snapshot",
				 "phase", "end", "request_id", id));
	/* The header is written when it changes: write it for the client. */
	fyai_session_banner_update(ctx);
	fyai_catalog_sync_notice(ctx);
}

static void sdk_respond_init(struct sdk_server *srv, fy_generic id)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(sdk_server_ctx(srv));
	fy_generic response, queries = fy_seq_empty;
	const char *const *names;
	size_t i, n;

	names = fyai_query_names(&n);
	for (i = 0; i < n; i++)
		queries = fy_append(gb, queries, fy_value(gb, names[i]));
	response = fy_mapping(gb,
		"commands", fy_seq_empty,
		"output_style", "default",
		"available_output_styles", fy_sequence(gb, "default"),
		"models", fy_seq_empty);
	if (srv->model_wanted) {
		if (!srv->epoch)
			fyai_random(&srv->epoch, sizeof(srv->epoch));
		response = fy_assoc(gb, response, "fyai", fy_mapping(gb,
			"model", 1LL, "epoch", fy_stringf(gb, "%llx",
				(unsigned long long)srv->epoch),
			"queries", queries));
	}
	sdk_respond(srv, id, response, NULL);
	sdk_model_start(srv, id);
}

/*
 * The answer of the client to a set of questions of the questions store:
 * {qid, replies: [{selected: [index...], other}]}, or no replies for none.
 * Returns NULL, or why the answer is not valid.
 */
static const char *sdk_model_answer(struct sdk_server *srv, fy_generic req)
{
	struct fyai_ask_reply replies[FYAI_ASK_FORM_MAX];
	fy_generic values, reply, selected;
	const char *qid = fy_get(req, "qid", "");
	long long index;
	size_t n = 0;

	memset(replies, 0, sizeof(replies));
	values = fy_get(req, "replies", fy_seq_empty);
	if (!fy_is_sequence(values) || fy_len(values) > FYAI_ASK_FORM_MAX)
		return "replies must be a sequence of at most sixteen";
	fy_foreach(reply, values) {
		fy_foreach(selected, fy_get(reply, "selected", fy_seq_empty)) {
			index = fy_number(selected, -1LL);
			if (index < 0 || index >= FYAI_ASK_OPTIONS_MAX)
				return "an option index is not valid";
			replies[n].selected |= 1u << index;
		}
		/* Borrowed from the frame for the settlement. */
		replies[n].other = (char *)fy_get(reply, "other",
						  (const char *)NULL);
		n++;
	}
	fyai_ask_settle(sdk_server_ctx(srv), qid, n ? replies : NULL, n);
	return NULL;
}

/*
 * Attach client-supplied image bytes to the next user message. Accept raw
 * binary strings in @bytes (zero-overhead image-mode connections) or base64 in
 * @data (text-frame connections). Sniff the media type from the bytes when
 * @media_type is omitted. Return NULL on success or an error string on
 * failure.
 */
static const char *sdk_model_attach(struct sdk_server *srv, fy_generic req,
				    fy_generic *outp)
{
	struct fyai_ctx *ctx = sdk_server_ctx(srv);
	fy_generic raw = fy_get(req, "bytes", fy_invalid);
	fy_generic_sized_string szraw = fy_castp(&raw, fy_szstr_empty);
	const char *data = fy_get(req, "data", (const char *)NULL);
	const char *name = fy_get(req, "name", (const char *)NULL);
	const char *type = fy_get(req, "media_type", (const char *)NULL);
	unsigned char *bytes = NULL;
	const void *src;
	size_t len = 0;
	fy_generic pending, part;
	int rc;

	if (szraw.size) {
		src = szraw.data;
		len = szraw.size;
	} else if (data && *data) {
		bytes = fyai_base64_decode(data, &len);
		if (!bytes || !len) {
			free(bytes);
			return "attachment data is not valid base64";
		}
		src = bytes;
	} else {
		return "attachment requires bytes or data";
	}
	rc = fyai_media_attach_bytes(ctx, src, len, type,
				     name && *name ? name : "clipboard");
	free(bytes);
	if (rc)
		return "failed to attach image";
	fyai_media_pending_slot(ctx, (int)fy_get(req, "slot", 0LL));
	pending = ctx->turn->media_pending;
	part = fy_get_at(pending, fy_len(pending) - 1);
	*outp = fy_mapping(fyai_ctx_transient_gb(ctx),
		"media_type", fy_get(part, "media_type", ""),
		"width", fy_get(part, "width", 0LL),
		"height", fy_get(part, "height", 0LL),
		"bytes", fy_get(part, "bytes", 0LL),
		"count", (long long)fy_len(pending));
	return NULL;
}

/*
 * Context for acknowledging a server-delivered supervisor/conversation message.
 */
struct sdk_message_ack {
	struct sdk_server *srv;
	char *id;
};

/* Notify the project server that the turn containing message @id published. */
static void sdk_message_published(struct sdk_server *srv, const char *id)
{
	fy_generic frame = fy_mapping("type", "fyai_event_ack", "id", id);

	/* Only the project server consumes fyai_event_ack; driving clients do not. */
	if (srv->at_server)
		(void)fyrpc_conn_send_frame(srv->conn, frame);
	else
		sdk_reg_send(srv, frame);
}

/*
 * Waitq ack callback for supervisor/conversation messages. Sends
 * fyai_event_ack only on publish; unpublished drops rely on worker disconnect
 * detection so the source retries. @srv is live whenever a turn publishes.
 */
static void sdk_message_acked(void *data, bool published)
{
	struct sdk_message_ack *ack = data;

	if (published)
		sdk_message_published(ack->srv, ack->id);
	free(ack->id);
	free(ack);
}

/*
 * Notify the project server that message @id expired past `events.max_age`
 * without delivery.
 */
static void sdk_message_expired_id(struct sdk_server *srv, const char *id)
{
	fy_generic frame = fy_mapping("type", "fyai_event_ack", "id", id,
				      "expired", true);

	if (srv->at_server)
		(void)fyrpc_conn_send_frame(srv->conn, frame);
	else
		sdk_reg_send(srv, frame);
}

/* Waitq expiry callback for supervisor/conversation messages. */
static void sdk_message_expired(void *data)
{
	struct sdk_message_ack *ack = data;

	sdk_message_expired_id(ack->srv, ack->id);
	free(ack->id);
	free(ack);
}

/* Publish callback for `agents` source messages. */
static void sdk_agents_published(void *data, const char *id)
{
	sdk_message_published(data, id);
}

/* Expiry callback for `agents` source messages. */
static void sdk_agents_expired(void *data, const char *id)
{
	sdk_message_expired_id(data, id);
}

/*
 * Submit an inbound session/user message to the built-in `agents` event source
 * under server-stamped @principal. Returns NULL if accepted, or a reason.
 */
static const char *sdk_agents_message(struct sdk_server *srv, fy_generic req,
				      const char *principal)
{
	const char *text = fy_get(req, "text", ""), *from = fy_get(req, "from", "");
	const char *ack_id = fy_get(req, "ack", "");

	return fyai_agents_source_message(&srv->agents_src, sdk_server_ctx(srv),
					  principal, from, text,
					  fy_str_empty(ack_id) ? NULL : ack_id,
					  sdk_agents_published,
					  sdk_agents_expired, srv);
}

/*
 * Inject a supervisor message as a `[message 'FROM']` event
 * (doc/fyai-fleet-sdd.md, section 7). Starts a turn if idle, or is delivered
 * on the next round if a turn is active. With `ack`, the worker reports the
 * message published with an fyai_event_ack frame that carries that id. A
 * message that the server stamped with a `principal` is an event of the
 * source `agents`; so is one from the client that drives this worker, a
 * supervisor, whose principal is `supervisor`. Only an event that its owner
 * already ran through its own core (a conversation, which the server marks)
 * is queued as it is.
 */
static const char *sdk_supervise_message(struct sdk_server *srv, fy_generic req)
{
	const char *text = fy_get(req, "text", ""), *from = fy_get(req, "from", "");
	const char *ack_id = fy_get(req, "ack", ""), *principal;
	struct sdk_message_ack *ack;
	unsigned long long seq;
	const char *lane;
	char *event;
	const char *why;

	if (fy_str_empty(text))
		return "the message is empty";
	principal = fy_get(req, "principal", "");
	if (!fy_str_empty(principal) || !fy_get(req, "conversation", false)) {
		why = sdk_agents_message(srv, req, fy_str_empty(principal) ?
					 "supervisor" : principal);
		if (!why)
			fyai_waiters_kick(sdk_server_ctx(srv));
		return why;
	}
	/*
	 * Owner already committed the event to this branch's inbox (lane/seq).
	 * Attach the publish ack so advancing the fence acknowledges delivery.
	 */
	lane = fy_get(req, "lane", (const char *)NULL);
	seq = (unsigned long long)fy_get(req, "seq", 0LL);
	if (!fy_str_empty(ack_id) && lane && seq &&
	    fyai_inbox_enabled(sdk_server_ctx(srv))) {
		ack = calloc(1, sizeof(*ack));
		if (ack) {
			ack->srv = srv;
			ack->id = strdup(ack_id);
		}
		if (!ack || !ack->id ||
		    asprintf(&event, "[message '%s']\n%s",
			     fy_str_empty(from) ? "supervisor" : from, text) < 0) {
			if (ack)
				free(ack->id);
			free(ack);
			return "cannot queue the message";
		}
		/* fyai_inbox_conversation() invokes sdk_message_acked on error. */
		if (fyai_inbox_conversation(sdk_server_ctx(srv), event, lane,
					    seq, fy_get(req, "source", ""),
					    fy_get(req, "event", ""),
					    sdk_message_acked,
					    sdk_message_expired, ack))
			return "cannot queue the message";
		fyai_waiters_kick(sdk_server_ctx(srv));
		return NULL;
	}
	if (fy_str_empty(ack_id)) {
		if (fyai_event_injectf(sdk_server_ctx(srv)->waitq,
				       "[message '%s']\n%s",
				       fy_str_empty(from) ? "supervisor" : from,
				       text))
			return "cannot queue the message";
	} else {
		ack = calloc(1, sizeof(*ack));
		if (ack) {
			ack->srv = srv;
			ack->id = strdup(ack_id);
		}
		if (!ack || !ack->id ||
		    asprintf(&event, "[message '%s']\n%s",
			     fy_str_empty(from) ? "supervisor" : from, text) < 0) {
			if (ack)
				free(ack->id);
			free(ack);
			return "cannot queue the message";
		}
		/* fyai_event_inject_acked() invokes sdk_message_acked on error. */
		if (fyai_event_inject_acked(sdk_server_ctx(srv)->waitq, event,
					    sdk_message_acked, ack))
			return "cannot queue the message";
	}
	fyai_waiters_kick(sdk_server_ctx(srv));
	return NULL;
}

/* ---- event-source conversations --------------------------------------- */

/*
 * Conversation routing delegates per-conversation events to member workers via
 * the project server. This owner session retains the event source, receives
 * member publish acks through the server, and proxies member MCP tool calls
 * so bound event arguments are injected from local event records.
 */

/* Return the active uplink connection to the project server, or NULL. */
static struct fyrpc_conn *sdk_uplink(struct sdk_server *srv)
{
	if (!srv->remote_worker || srv->failed)
		return NULL;
	if (srv->at_server)
		return fyrpc_conn_closed(srv->conn) ? NULL : srv->conn;
	if (srv->reg && !srv->reg_lost && !fyrpc_conn_closed(srv->reg))
		return srv->reg;
	return NULL;
}

static struct sdk_conv_member *sdk_conv_member(struct sdk_server *srv,
					       const char *branch, bool make)
{
	struct sdk_conv_member *m;

	for (m = srv->conv_members; m; m = m->next)
		if (!strcmp(m->branch, branch))
			return m;
	if (!make)
		return NULL;
	m = calloc(1, sizeof(*m));
	if (m)
		m->branch = strdup(branch);
	if (!m || !m->branch) {
		free(m);
		return NULL;
	}
	m->next = srv->conv_members;
	srv->conv_members = m;
	return m;
}

/* Record @event as the most recent event dispatched to member @m. */
static void sdk_conv_event_add(struct sdk_conv_member *m, const char *event)
{
	char *copy = strdup(event);
	int i;

	if (!copy)
		return;
	free(m->events[SDK_CONV_EVENTS - 1]);
	for (i = SDK_CONV_EVENTS - 1; i > 0; i--)
		m->events[i] = m->events[i - 1];
	m->events[0] = copy;
}

static bool sdk_conv_event_has(const struct sdk_conv_member *m,
			       const char *event)
{
	int i;

	for (i = 0; i < SDK_CONV_EVENTS; i++)
		if (m->events[i] && !strcmp(m->events[i], event))
			return true;
	return false;
}

static char *sdk_conv_parent(struct sdk_server *srv);

/*
 * Send fyai_conv_send for @a to the project server, which spawns the member
 * on demand and delivers the message. Returns 0 on success, -1 on failure.
 */
static int sdk_conv_frame_send(struct sdk_server *srv, struct sdk_conv_ack *a)
{
	struct fyai_ctx *ctx = sdk_server_ctx(srv);
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	struct fyrpc_conn *conn = sdk_uplink(srv);
	char *config, *parent;
	fy_generic frame;

	if (!conn)
		return -1;
	config = fyai_mcp_source_config(ctx->mcp);
	parent = sdk_conv_parent(srv);
	frame = fy_mapping(gb, "type", "fyai_conv_send", "branch", a->branch,
			   "from", a->source, "text", a->text, "ack", a->id);
	if (config)
		frame = fy_assoc(gb, frame, "mcp_config", config);
	if (parent)
		frame = fy_assoc(gb, frame, "parent", parent);
	/* Include member inbox coordinates when the event was persisted. */
	if (a->lane) {
		frame = fy_assoc(gb, frame, "lane", a->lane);
		frame = fy_assoc(gb, frame, "seq", (long long)a->seq);
		frame = fy_assoc(gb, frame, "source", a->source);
		frame = fy_assoc(gb, frame, "event", a->event);
	}
	free(config);
	free(parent);
	if (fy_is_invalid(frame) || fyrpc_conn_send_frame(conn, frame))
		return -1;
	return 0;
}

/*
 * Handle publish, expiry, or loss of conversation message @id. If persisted
 * in the member inbox, retry dispatch up to SDK_CONV_TRIES times so the server
 * restarts the member; after exhausting retries, leave it in the inbox and
 * nack the source.
 */
static void sdk_conv_acked(struct sdk_server *srv, const char *id,
			   bool published, bool expired)
{
	struct sdk_conv_ack **link, *a;

	for (link = &srv->conv_acks; (a = *link); link = &a->next) {
		if (strcmp(a->id, id))
			continue;
		/* Expired before delivery: do not retry; notify source. */
		if (expired) {
			*link = a->next;
			fyai_evcore_ack_expired(a->data);
			sdk_conv_ack_free(a);
			return;
		}
		if (!published && a->lane && a->tries < SDK_CONV_TRIES) {
			a->tries++;
			if (!sdk_conv_frame_send(srv, a))
				return;
		}
		*link = a->next;
		a->ack(a->data, published);
		sdk_conv_ack_free(a);
		return;
	}
}

/* Nack all pending conversation deliveries after uplink loss. */
static void sdk_conv_lost(struct sdk_server *srv)
{
	struct sdk_conv_ack *a;

	while ((a = srv->conv_acks)) {
		srv->conv_acks = a->next;
		a->ack(a->data, false);
		sdk_conv_ack_free(a);
	}
}

/* Format this session's fleet lineage identifier ("PROJECT:BRANCH"). */
static char *sdk_conv_parent(struct sdk_server *srv)
{
	char *cwd = getcwd(NULL, 0), *root = NULL, *home = NULL, *out = NULL;

	if (cwd) {
		root = fyai_fleet_root_of(cwd);
		home = fyai_fleet_project_of(cwd);
	}
	if (root && home &&
	    asprintf(&out, "%s:%s", strcmp(home, root) ?
		     home + strlen(root) + 1 : ".",
		     fyai_ctx_branch(sdk_server_ctx(srv))) < 0)
		out = NULL;
	free(home);
	free(root);
	free(cwd);
	return out;
}

/* Format the sanitized member inbox lane name "conv.<source>". */
static void sdk_conv_lane(const char *source, char *lane, size_t size)
{
	size_t i, n;

	n = snprintf(lane, size, "conv.");
	for (i = 0; source[i] && n + 1 < size; i++, n++)
		lane[n] = (source[i] >= 'a' && source[i] <= 'z') ||
			  (source[i] >= 'A' && source[i] <= 'Z') ||
			  (source[i] >= '0' && source[i] <= '9') ||
			  source[i] == '-' || source[i] == '_' ?
			  source[i] : '_';
	lane[n] = '\0';
}

/*
 * Conversation route sink (fyai_mcp_conv_sink_fn): create @branch if absent,
 * commit the event to the member's inbox, and dispatch fyai_conv_send to the
 * project server. Acks immediately if a turn on @branch already holds @event.
 * Returns 0 if taken, -1 on failure (ack called with false), or 1 if no uplink
 * is available.
 */
static int sdk_conv_sink(void *data, const char *source, const char *event,
			 const char *branch, const char *from, char *text,
			 void (*ack)(void *, bool), void *ackdata,
			 const struct fyai_event_age *age)
{
	struct sdk_server *srv = data;
	struct fyai_ctx *ctx = sdk_server_ctx(srv);
	struct sdk_conv_member *m;
	struct sdk_conv_ack *a = NULL;
	struct fyai_branch b;
	char lane[96], id[48], *wrapped = NULL;
	unsigned long long seq = 0;
	int rc, state;

	if (!sdk_uplink(srv))
		return 1;
	rc = fyai_branches_refresh(ctx);
	if (!rc && !fyai_branch_lookup(ctx->bstate->branches, branch, &b)) {
		rc = fyai_branch_create_empty(ctx, branch, from);
		if (rc)
			fyai_warning(ctx, "cannot make the branch '%s' of a "
				     "conversation of '%s'", branch, source);
	}
	if (rc)
		goto lost;
	m = sdk_conv_member(srv, branch, true);
	a = calloc(1, sizeof(*a));
	snprintf(id, sizeof(id), "fyai-conv-%ld-%lu", (long)getpid(),
		 ++srv->conv_seq);
	if (a) {
		a->id = strdup(id);
		a->branch = strdup(branch);
		a->source = strdup(source);
		a->event = strdup(event);
		a->text = text;
	}
	if (!m || !a || !a->id || !a->branch || !a->source || !a->event)
		goto lost;
	if (fyai_inbox_enabled(ctx)) {
		sdk_conv_lane(source, lane, sizeof(lane));
		/* Deduplicate against events already queued or published on @branch. */
		state = fyai_inbox_lookup(ctx, branch, lane, source, event, &seq);
		if (state == FYAI_INBOX_DONE) {
			sdk_conv_event_add(m, event);
			sdk_conv_ack_free(a);
			ack(ackdata, true);
			return 0;
		}
		if (state < 0)
			goto lost;
		if (asprintf(&wrapped, "[message '%s']\n%s", source, text) < 0) {
			wrapped = NULL;
			goto lost;
		}
		if (state == FYAI_INBOX_NONE &&
		    fyai_inbox_deliver(ctx, branch, lane, source, event, wrapped,
				       age, &seq))
			goto lost;
		free(wrapped);
		wrapped = NULL;
		a->lane = strdup(lane);
		a->seq = seq;
		if (!a->lane)
			goto lost;
	}
	if (sdk_conv_frame_send(srv, a))
		goto lost_sent;
	a->ack = ack;
	a->data = ackdata;
	a->next = srv->conv_acks;
	srv->conv_acks = a;
	sdk_conv_event_add(m, event);
	return 0;
lost:
	free(wrapped);
	if (a)
		a->text = NULL;
	sdk_conv_ack_free(a);
	free(text);
	ack(ackdata, false);
	return -1;
lost_sent:
	/* Event remains persisted in the member inbox; nack so the source retries. */
	sdk_conv_ack_free(a);
	ack(ackdata, false);
	return -1;
}

/* Build an MCP isError tool result so the model can see and fix the refusal. */
static fy_generic sdk_conv_refusal(struct fy_generic_builder *gb,
				   const char *text)
{
	fy_generic part, content;

	part = fy_mapping(gb, "type", "text", "text", text);
	content = fy_sequence(gb, part);
	return fy_mapping(gb, "content", content, "isError", true);
}

/* Send an MCP control response for server request @rid. */
static void sdk_conv_answer(struct sdk_server *srv, fy_generic rid,
			    fy_generic msg)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(sdk_server_ctx(srv));

	sdk_respond(srv, rid, fy_is_valid(msg) ?
		    fy_mapping(gb, "mcp_response", msg) : fy_invalid, NULL);
}

/* Return true if tool @tool of source @name accepts an `event` parameter. */
static bool sdk_conv_takes_event(struct fyai_ctx *ctx,
				 struct fy_generic_builder *gb,
				 const char *name, const char *tool)
{
	fy_generic list = fyai_mcp_server_tools(ctx->mcp, gb, name), item;

	fy_foreach(item, list)
		if (fy_equal(fy_get(item, "name", fy_invalid), tool))
			return fy_is_valid(fy_get(fy_get(fy_get(item,
				"inputSchema", fy_invalid), "properties",
				fy_invalid), "event", fy_invalid));
	return false;
}

/* Completion callback for a relayed member tool call; reaped by the loop. */
static void sdk_conv_call_done(struct fyai_mcp_call_request *req, void *data)
{
	struct sdk_conv_call *call = data;
	struct sdk_server *srv = call->srv;
	struct fy_generic_builder *gb;
	fy_generic result, id;
	const char *text;
	bool ok = false;
	fy_generic part, content, answer;

	call->done = true;
	if (!srv)
		return;
	gb = fyai_ctx_transient_gb(sdk_server_ctx(srv));
	result = fyai_mcp_call_collect(req, &ok);
	text = fy_is_string(result) ? fy_castp(&result, "") :
	       fy_is_valid(result) ? fyut_emit_json_string(gb, result) : "";
	id = fyut_parse_json_string(gb, call->rpc_id);
	part = fy_mapping(gb, "type", "text", "text", text ? text : "");
	content = fy_sequence(gb, part);
	answer = fy_mapping(gb, "content", content, "isError", !ok);
	sdk_conv_answer(srv, fy_value(gb, call->rid),
			fyai_mcp_server_result(gb, id, answer, call->modern));
}

/* Reap completed member tool calls; if @all is true, cancel active ones first. */
static void sdk_conv_calls_reap(struct sdk_server *srv, bool all)
{
	struct sdk_conv_call **link = &srv->conv_calls, *call;

	while ((call = *link)) {
		if (all && !call->done) {
			call->srv = NULL;
			fyai_mcp_call_cancel(call->req);
			call->done = true;
		}
		if (!call->done) {
			link = &call->next;
			continue;
		}
		*link = call->next;
		fyai_mcp_call_destroy(call->req);
		free(call->rid);
		free(call->rpc_id);
		free(call);
	}
}

/* What the server module needs to answer one relayed MCP request. */
struct sdk_conv_req {
	struct sdk_server *srv;
	fy_generic rid;
	const char *branch;
	const char *name;
};

static fy_generic sdk_conv_tools(void *data, struct fy_generic_builder *gb)
{
	struct sdk_conv_req *q = data;

	return fyai_mcp_server_tools(sdk_server_ctx(q->srv)->mcp, gb, q->name);
}

/* Run a tool of the source for member @q->branch; the answer may be deferred. */
static fy_generic sdk_conv_tool_call(void *data, struct fy_generic_builder *gb,
				     fy_generic id, fy_generic params,
				     bool *is_error, bool *deferred)
{
	struct sdk_conv_req *q = data;
	struct sdk_server *srv = q->srv;
	struct fyai_ctx *ctx = sdk_server_ctx(srv);
	fy_generic args = fy_get(params, "arguments", fy_map_empty);
	const char *tool = fy_get(params, "name", ""), *event, *json;
	struct sdk_conv_member *m = sdk_conv_member(srv, q->branch, false);
	struct sdk_conv_call *call;
	char full[256];

	if (!*tool || snprintf(full, sizeof(full), "mcp__%s__%s", q->name,
			       tool) >= (int)sizeof(full)) {
		*is_error = true;
		return fy_mapping(gb, "code", -32601LL,
				  "message", "method not found");
	}
	/*
	 * Restrict bound-action tool calls to events dispatched to this member
	 * so it cannot access another conversation's records. Default omitted
	 * `event` to the member's most recent event.
	 */
	if (sdk_conv_takes_event(ctx, gb, q->name, tool)) {
		event = fy_get(args, "event", (const char *)NULL);
		if (fy_is_valid(fy_get(args, "event", fy_invalid)) &&
		    (!event || !m || !sdk_conv_event_has(m, event)))
			return sdk_conv_refusal(gb,
				"that event is not of this conversation");
		if (!event && (!m || !m->events[0]))
			return sdk_conv_refusal(gb,
				"this conversation has no event to answer");
		if (!event)
			args = fy_assoc(gb, args, "event", m->events[0]);
	}
	call = calloc(1, sizeof(*call));
	json = fyut_emit_json_string(gb, id);
	if (call) {
		call->srv = srv;
		call->rid = strdup(fy_castp(&q->rid, ""));
		call->rpc_id = json ? strdup(json) : NULL;
		call->modern = fy_is_valid(fy_get(fy_get(params, "_meta"),
						  FYMCP_META_VERSION, fy_invalid));
	}
	if (call && call->rid && call->rpc_id)
		call->req = fyai_mcp_call_submit(ctx->mcp, full, args,
						 sdk_conv_call_done, call);
	if (!call || !call->req) {
		if (call) {
			free(call->rid);
			free(call->rpc_id);
		}
		free(call);
		*is_error = true;
		return fy_mapping(gb, "code", -32603LL,
				  "message", "cannot call the tool");
	}
	call->next = srv->conv_calls;
	srv->conv_calls = call;
	*deferred = true;
	return fy_invalid;
}

static const struct fyai_mcp_server_ops sdk_conv_ops = {
	.tools_list = sdk_conv_tools,
	.tools_call = sdk_conv_tool_call,
};

/*
 * Handle an MCP request relayed by the project server from conversation member
 * @branch to a source owned by this session (configured as a type=sdk server
 * via --mcp-config on the member).
 */
static void sdk_conv_mcp(struct sdk_server *srv, fy_generic rid,
			 fy_generic req)
{
	struct fyai_ctx *ctx = sdk_server_ctx(srv);
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	fy_generic msg = fy_get(req, "message", fy_invalid);
	fy_generic id = fy_get(msg, "id", fy_invalid), reply;
	struct sdk_conv_req q = {
		.srv = srv,
		.rid = rid,
		.branch = fy_get(req, "branch", ""),
		.name = fy_get(req, "server_name", ""),
	};
	struct fyai_mcp_server *mcp;

	/* JSON-RPC notifications have no payload, but the control request expects a reply. */
	if (fy_is_invalid(id)) {
		sdk_conv_answer(srv, rid, fy_invalid);
		return;
	}
	if (!fyai_mcp_is_source(ctx->mcp, q.name)) {
		sdk_conv_answer(srv, rid, fyai_mcp_server_error(gb, id,
			-32602LL, "no such event source"));
		return;
	}
	mcp = fyai_mcp_server_create(q.name, "1", NULL, &sdk_conv_ops, &q);
	if (!mcp) {
		sdk_conv_answer(srv, rid, fyai_mcp_server_error(gb, id,
			-32603LL, "out of memory"));
		return;
	}
	reply = fyai_mcp_server_handle(mcp, gb, msg);
	fyai_mcp_server_destroy(mcp);
	/* A deferred tool call is answered when its result is in. */
	if (fy_is_valid(reply))
		sdk_conv_answer(srv, rid, reply);
}

/* ---- attached event sources ------------------------------------------ */

/*
 * Attached event sources relayed by the project server
 * (doc/event-attach-sdd.md): attach requests arrive as control requests,
 * bidirectional MCP traffic uses fyai_source_mcp frames, and disconnects
 * arrive as fyai_source_detach.
 */

/* Send an owner MCP frame to the attached generator via the project server. */
static int sdk_source_send(void *userdata, fy_generic frame)
{
	struct sdk_source *t = userdata;
	struct fyrpc_conn *conn = sdk_uplink(t->srv);
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(sdk_server_ctx(t->srv));

	if (!conn)
		return -1;
	return fyrpc_conn_send_frame(conn, fy_mapping(gb,
		"type", "fyai_source_mcp", "name", t->name,
		"message", frame));
}

/*
 * Ping timeout callback: ask the project server to close the unresponsive
 * generator connection so it triggers reconnect.
 */
static void sdk_source_lost(void *userdata)
{
	struct sdk_source *t = userdata;
	struct fyrpc_conn *conn = sdk_uplink(t->srv);
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(sdk_server_ctx(t->srv));

	if (conn)
		(void)fyrpc_conn_send_frame(conn, fy_mapping(gb,
			"type", "fyai_source_close", "name", t->name));
}

/* Tell the project server that attached source @name has its tools. */
static void sdk_source_ready(void *data, const char *name)
{
	struct sdk_server *srv = data;
	struct fyrpc_conn *conn = sdk_uplink(srv);

	if (conn)
		(void)fyrpc_conn_send_frame(conn, fy_mapping(
			fyai_ctx_transient_gb(sdk_server_ctx(srv)),
			"type", "fyai_source_ready", "name", name));
}

/* Handle a server-relayed fyai_source_attach control request. */
static void sdk_source_attach(struct sdk_server *srv, fy_generic id,
			      fy_generic req)
{
	struct fyai_ctx *ctx = sdk_server_ctx(srv);
	const char *name = fy_get(req, "name", ""), *why = NULL;
	struct sdk_source *t;
	fy_generic reply;

	if (!ctx->mcp || fy_str_empty(name)) {
		sdk_respond(srv, id, fy_invalid, "this session runs no sources");
		return;
	}
	t = calloc(1, sizeof(*t));
	if (t) {
		t->srv = srv;
		t->name = strdup(name);
	}
	if (!t || !t->name) {
		if (t)
			free(t->name);
		free(t);
		sdk_respond(srv, id, fy_invalid, "out of memory");
		return;
	}
	if (fyai_mcp_attach(ctx->mcp, name, sdk_source_send, sdk_source_lost, t,
			    &why)) {
		free(t->name);
		free(t);
		sdk_respond(srv, id, fy_invalid, why ? why :
			    "the source cannot attach");
		return;
	}
	t->next = srv->sources;
	srv->sources = t;
	/*
	 * Send attach response (including resume cursor) before MCP initialize.
	 */
	reply = fyai_source_attach_reply(ctx, name);
	sdk_respond(srv, id, reply, NULL);
	fyai_mcp_attach_begin(ctx->mcp, name);
}

/* Dispatch an inbound fyai_source_mcp or fyai_source_detach frame. */
static void sdk_source_frame(struct sdk_server *srv, fy_generic frame)
{
	struct fyai_ctx *ctx = sdk_server_ctx(srv);
	const char *name = fy_get(frame, "name", "");

	if (!ctx->mcp || fy_str_empty(name))
		return;
	if (fy_equal(fy_get(frame, "type", ""), "fyai_source_detach"))
		fyai_mcp_detach(ctx->mcp, name);
	else
		fyai_mcp_attach_receive(ctx->mcp, name,
					fy_get(frame, "message", fy_invalid));
}

/* Tear down conversation ownership state on session exit. */
static void sdk_conv_free(struct sdk_server *srv)
{
	struct sdk_conv_member *m;
	int i;

	if (sdk_server_ctx(srv) && sdk_server_ctx(srv)->mcp &&
	    sdk_server_ctx(srv)->mcp_conv_sink == sdk_conv_sink) {
		sdk_server_ctx(srv)->mcp_conv_sink = NULL;
		sdk_server_ctx(srv)->mcp->source_ready = NULL;
	}
	sdk_conv_calls_reap(srv, true);
	sdk_conv_lost(srv);
	while ((m = srv->conv_members)) {
		srv->conv_members = m->next;
		for (i = 0; i < SDK_CONV_EVENTS; i++)
			free(m->events[i]);
		free(m->branch);
		free(m);
	}
}

/*
 * Record fleet lineage {parent, task} on adoption by a root session
 * (doc/fyai-fleet-sdd.md, section 9). Defers persistence to the next publish
 * while busy or unstored; publishes immediately when idle.
 */
static const char *sdk_supervise_lineage(struct sdk_server *srv, fy_generic req)
{
	struct fyai_ctx *ctx = sdk_server_ctx(srv);
	const char *parent = fy_get(req, "parent", "");
	long long task = fy_get(req, "task", 0LL);
	fy_generic lineage;
	char *cwd;

	if (fy_str_empty(parent) || task <= 0)
		return "the lineage needs a parent and a task";
	cwd = getcwd(NULL, 0);
	lineage = cwd ? fyai_fleet_lineage(ctx->arena->gb, cwd, parent, task) :
			fy_invalid;
	free(cwd);
	if (fy_is_invalid(lineage))
		return "cannot make the lineage";
	ctx->bstate->fleet = lineage;
	if (srv->busy || ctx->bstate->session_unstored)
		return NULL;
	fyai_branch_op_set(ctx, FYAI_BRANCH_OP_CONFIG, NULL);
	return fyai_publish_state(ctx) ? "cannot store the lineage" : NULL;
}

/*
 * Settle an open single-question prompt from a supervisor using a 1-based
 * option index or free-text answer: the one that `request` names (PID:QID,
 * as sdk_question() gives it), or the first open one without it. Refuse a
 * request that names a question that is no longer open, so that an answer
 * for a question that another client answered settles nothing else. Rejects
 * multi-question batches.
 */
static const char *sdk_supervise_answer(struct sdk_server *srv, fy_generic req)
{
	struct fyai_ask_reply reply;
	fy_generic open, item = fy_invalid, it, question, options, qid;
	const char *answer = fy_get(req, "answer", ""), *p;
	const char *request = fy_get(req, "request", "");
	char pid[32];
	long long n = 0;
	size_t len;

	open = fy_get(fyai_uimodel_get(sdk_server_ctx(srv), FYAI_UI_QUESTIONS),
		      "open", fy_seq_empty);
	if (*request) {
		len = (size_t)snprintf(pid, sizeof(pid), "%ld:", (long)getpid());
		fy_foreach(it, open)
			if (!strncmp(request, pid, len) &&
			    !strcmp(request + len, fy_get(it, "qid", "")))
				item = it;
		if (fy_is_invalid(item))
			return "that question is no longer open";
	} else if (fy_empty(open))
		return "no question waits for an answer";
	else
		item = fy_get_at(open, 0);
	if (fy_len(fy_get(item, "questions", fy_seq_empty)) != 1)
		return "the question is a set of several; answer it in the session";
	if (fy_str_empty(answer))
		return "the answer is empty";
	question = fy_get_at(fy_get(item, "questions", fy_seq_empty), 0);
	/* The sender can be the model of another session. */
	if (fy_get(question, "person", false))
		return "the question asks a person for an approval; answer it in "
		       "the session (fyai fleet attach)";
	options = fy_get(question, "options", fy_seq_empty);
	memset(&reply, 0, sizeof(reply));
	for (p = answer; *p >= '0' && *p <= '9' && n <= FYAI_ASK_OPTIONS_MAX; p++)
		n = n * 10 + (*p - '0');
	if (!*p && n >= 1 && n <= (long long)fy_len(options) &&
	    n <= FYAI_ASK_OPTIONS_MAX)
		reply.selected = 1u << (n - 1);
	else
		reply.other = (char *)answer;	/* borrowed for settle */
	qid = fy_get(item, "qid", fy_invalid);
	fyai_ask_settle(sdk_server_ctx(srv), fy_castp(&qid, ""), &reply, 1);
	return NULL;
}

/*
 * An interrupt returns the lines that the client holds in its queue to its
 * prompt, as it does in a local session: the worker drops the same lines, so
 * none of them runs as well.
 */
static void sdk_queued_drop(struct sdk_server *srv)
{
	struct sdk_input **link = &srv->head;
	struct sdk_input *in;

	while ((in = *link)) {
		if (!in->queued || in->command_id || in->event || in->images ||
		    in->origin_json) {
			link = &in->next;
			continue;
		}
		*link = in->next;
		free(in->text);
		free(in);
	}
	srv->tail = &srv->head;
	for (in = srv->head; in; in = in->next)
		srv->tail = &in->next;
}

/*
 * The client of a worker that records a session takes the markers that tell
 * what the worker did: its trace records and the start of a turn.
 */
static void sdk_marker(const char *label, void *data)
{
	struct sdk_server *srv = data;

	if (srv->marking)
		return;
	srv->marking = true;
	sdk_send(srv, fy_mapping("type", "fyai", "subtype", "marker",
				 "label", label));
	srv->marking = false;
}

static void sdk_trace_tap(const char *kind, const char *text, void *user)
{
	static const char *const quiet[] = {
		"sinkunit", "flowfence", "page", "workpane", "sync",
	};
	size_t i;

	for (i = 0; i < ARRAY_SIZE(quiet); i++)
		if (!strcmp(kind, quiet[i]))
			return;
	sdk_marker(fy_sprintfa("%s: %.200s", kind, text), user);
}

static void sdk_marks(struct sdk_server *srv, fy_generic req)
{
	struct fyai_ctx *ctx = sdk_server_ctx(srv);

	if (!srv->remote_worker ||
	    !fy_get(fy_get(req, "fyai", fy_invalid), "cast", false))
		return;
	fyai_uistores_set_marker(ctx, sdk_marker, srv);
	/* A plain asciicast holds the starts of the turns and no more. */
	if (fy_get(fy_get(req, "fyai", fy_invalid), "cast_trace", false))
		fyai_diag_trace_tap(fyai_ctx_diag(sdk_server_ctx(srv)),
				    sdk_trace_tap, srv);
}

static void sdk_control(struct sdk_server *srv, fy_generic frame)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(sdk_server_ctx(srv));
	fy_generic id, req, model;
	const char *subtype, *mode, *why;

	id = fy_get(frame, "request_id", fy_invalid);
	req = fy_get(frame, "request", fy_invalid);
	subtype = fy_get(req, "subtype", "");
	if (!fy_is_string(id)) {
		fyai_warning(sdk_server_ctx(srv), "claude-sdk: a control request has no ID");
		return;
	}
	if (!strcmp(subtype, "fyai_marks") && srv->remote_worker) {
		/* The client starts or stops a recording while it runs. */
		if (fy_get(fy_get(req, "fyai", fy_invalid), "cast", false)) {
			sdk_marks(srv, req);
		} else {
			fyai_uistores_set_marker(sdk_server_ctx(srv), NULL, NULL);
			fyai_diag_trace_tap(fyai_ctx_diag(sdk_server_ctx(srv)),
					    NULL, NULL);
		}
		sdk_respond(srv, id, fy_invalid, NULL);
		return;
	}
	if (!strcmp(subtype, "initialize")) {
		if (srv->initialized) {
			/* A client of a worker reattaches with its own
			 * initialize; the session goes on. */
			if (srv->remote_worker) {
				srv->model_wanted = fy_get(fy_get(req, "fyai",
					fy_invalid), "model", 0LL) == 1;
				sdk_marks(srv, req);
				sdk_respond_init(srv, id);
			}
			else
				sdk_respond(srv, id, fy_invalid,
					    "already initialized");
			return;
		}
		if (fy_is_mapping(fy_get(req, "hooks", fy_invalid))) {
			why = sdk_hooks_parse(srv, fy_get(req, "hooks",
							  fy_invalid));
			if (why) {
				sdk_hooks_free(srv);
				sdk_respond(srv, id, fy_invalid, why);
				return;
			}
		}
		if (fy_is_mapping(fy_get(req, "agents", fy_invalid))) {
			why = sdk_agents(srv, fy_get(req, "agents", fy_invalid));
			if (why) {
				sdk_respond(srv, id, fy_invalid, why);
				return;
			}
		}
		srv->forward_text = fy_get(req, "forwardSubagentText", false);
		srv->model_wanted = fy_get(fy_get(req, "fyai", fy_invalid),
					   "model", 0LL) == 1;
		sdk_marks(srv, req);
		srv->initialized = true;
		/* As Claude Code, answer once the MCP servers have connected. */
		if (srv->mcp_starting) {
			srv->init_id = strdup(fy_castp(&id, ""));
			if (!srv->init_id)
				sdk_respond(srv, id, fy_invalid,
					    "cannot keep the request");
			return;
		}
		sdk_respond_init(srv, id);
		return;
	}
	/* A command of the user runs at once, beside a turn, as typed. */
	if (!strcmp(subtype, "fyai_bang") && srv->model_stream) {
		why = fy_str_empty(fy_get(req, "command", "")) ?
			"the command of the user is empty" :
			fyai_tools_bang(sdk_server_ctx(srv), fy_get(req, "command", ""),
					fy_get(req, "rows", 0),
					fy_get(req, "cols", 0)) ?
			"the command of the user could not start" : NULL;
		sdk_respond(srv, id, fy_invalid, why);
		return;
	}
	if (!strcmp(subtype, "fyai_terminal_size") && srv->model_stream &&
	    fy_get(req, "agent", 0LL)) {
		sdk_respond(srv, id, fy_invalid, fyai_agents_terminal_size(
			sdk_server_ctx(srv), fy_get(req, "agent", 0LL),
			fy_get(req, "name", ""), fy_get(req, "rows", 0),
			fy_get(req, "cols", 0)) ?
			"no live sub-agent has the number" : NULL);
		return;
	}
	if (!strcmp(subtype, "fyai_terminal_size") && srv->model_stream) {
		sdk_respond(srv, id, fy_invalid, fyai_tools_session_resize(
			sdk_server_ctx(srv), fy_get(req, "name", ""),
			fy_get(req, "rows", 0),
			fy_get(req, "cols", 0)) ?
			"no live terminal session has the name and the size" :
			NULL);
		return;
	}
	if (!strcmp(subtype, "fyai_agent_input") && srv->model_stream) {
		model = fy_get(req, "text", fy_invalid);
		sdk_respond(srv, id, fy_invalid, fyai_agents_send(
			sdk_server_ctx(srv), fy_get(req, "agent", 0LL),
			fy_castp(&model, "")) ?
			"no live sub-agent has the number" : NULL);
		return;
	}
	if (!strcmp(subtype, "fyai_agent_interrupt") && srv->model_stream) {
		sdk_respond(srv, id, fy_invalid, fyai_agents_send(
			sdk_server_ctx(srv), fy_get(req, "agent", 0LL), NULL) ?
			"no live sub-agent has the number" : NULL);
		return;
	}
	if (!strcmp(subtype, "fyai_terminal_focus") && srv->model_stream) {
		sdk_respond(srv, id, fy_invalid, fyai_tools_session_focus(
			sdk_server_ctx(srv), fy_get(req, "name", ""),
			fy_get(req, "focused", false)) ?
			"no sub-agent has the name" : NULL);
		return;
	}
	/* A shell of a sub-agent: the agent has it. */
	if ((!strcmp(subtype, "fyai_terminal_input") ||
	     !strcmp(subtype, "fyai_terminal_close")) && srv->model_stream &&
	    fy_get(req, "agent", 0LL)) {
		model = fy_get(req, "data", fy_invalid);
		sdk_respond(srv, id, fy_invalid, fyai_agents_terminal(
			sdk_server_ctx(srv), fy_get(req, "agent", 0LL),
			fy_get(req, "name", ""),
			!strcmp(subtype, "fyai_terminal_input") ?
				fy_castp(&model, "") : NULL) ?
			"no live sub-agent has the number" : NULL);
		return;
	}
	if (!strcmp(subtype, "fyai_terminal_close") && srv->model_stream) {
		sdk_respond(srv, id, fy_invalid, fyai_tools_session_close(
			sdk_server_ctx(srv), fy_get(req, "name", ""),
			fy_get(req, "force", false)) ?
			"no terminal session has the name" : NULL);
		return;
	}
	if (!strcmp(subtype, "fyai_terminal_dismiss") && srv->model_stream) {
		sdk_respond(srv, id, fy_invalid, fyai_tools_session_dismiss(
			sdk_server_ctx(srv), fy_get(req, "name", "")) ?
			"no ended terminal session has the name" : NULL);
		return;
	}
		if (!strcmp(subtype, "fyai_terminal_input") && srv->model_stream) {
		model = fy_get(req, "data", fy_invalid);
		sdk_respond(srv, id, fy_invalid, fyai_tools_session_input(
			sdk_server_ctx(srv), fy_get(req, "name", ""), fy_castp(&model, ""),
			strlen(fy_castp(&model, ""))) ?
			"no live terminal session has the name" : NULL);
		return;
	}
		if (!strcmp(subtype, "fyai_import") && srv->model_stream) {
		/* A session of another program, which the client chose in its
		 * picker, becomes a branch that it resumes next. */
		const char *path = fy_get(req, "path", "");
		const char *title = fy_get(req, "title", "");
		struct fyai_cfg *cfg = sdk_server_ctx(srv)->cfg;
		bool explicit = cfg->branch_explicit;
		int rc = -1;

		/* The branch of the session is not the destination: the import
		 * names its own. */
		if (!srv->busy && *path) {
			fyai_ui_pane_begin(sdk_server_ctx(srv));
			cfg->branch_explicit = false;
			rc = fyai_foreign_import_view(sdk_server_ctx(srv), path,
				(enum fyai_foreign_source)fy_get(req, "source", 0LL),
				*title ? title : NULL);
			cfg->branch_explicit = explicit;
			if (!rc)
				rc = fyai_branches_refresh(sdk_server_ctx(srv));
			fyai_ui_pane_end(sdk_server_ctx(srv), "import", rc, true);
		}
		sdk_respond(srv, id, fy_invalid, rc ? "cannot import the session" : NULL);
		return;
	}
		/*
		 * The command and its output, as the client drew them. A
		 * worker that restarts reads the records sent to the one before
		 * it, before its stream starts: it has no such command and
		 * drops them.
		 */
		if (!strcmp(subtype, "fyai_record")) {
		sdk_record_take(srv, fy_get(req, "command", ""),
				fy_get(req, "line", ""),
				fy_get(req, "output", (const char *)NULL));
		sdk_respond(srv, id, fy_invalid, NULL);
		return;
	}
		if (!strcmp(subtype, "fyai_command") && srv->model_stream) {
		sdk_model_command(srv, id, fy_get(req, "line",
						  (const char *)NULL));
		return;
	}
		if (!strcmp(subtype, "fyai_quit") && srv->model_stream) {
		/* Explicit user quit; distinguishes clean exit from hangup. */
		srv->quit_asked = true;
		return;
	}
		if (!strcmp(subtype, "fyai_sync") && srv->model_stream) {
		model = sdk_model_sync(srv, req);
		sdk_respond(srv, id, model, fy_is_valid(model) ? NULL :
			    "cannot read the stored turns");
		return;
	}
		if (!strcmp(subtype, "fyai_query") && srv->model_stream) {
		/* A failed query returns an `error` with a code. */
		fyai_query_trace(sdk_server_ctx(srv), "worker: %s %s",
				 fy_castp(&id, ""),
				 (const char *)fy_get(req, "what", ""));
		model = fyai_query(sdk_server_ctx(srv), gb, req);
		sdk_respond(srv, id, model, NULL);
		return;
	}
	if (!strcmp(subtype, "fyai_attach") && srv->model_stream) {
		model = fy_invalid;
		why = sdk_model_attach(srv, req, &model);
		sdk_respond(srv, id, model, why);
		return;
	}
		if (!strcmp(subtype, "fyai_answer") && srv->model_stream) {
		why = sdk_model_answer(srv, req);
		sdk_respond(srv, id, fy_invalid, why);
		return;
	}
	if (!strcmp(subtype, "fyai_message")) {
		sdk_respond(srv, id, fy_invalid, sdk_supervise_message(srv, req));
		return;
	}
	if (!strcmp(subtype, "fyai_conv_mcp")) {
		sdk_conv_mcp(srv, id, req);
		return;
	}
	if (!strcmp(subtype, "fyai_source_attach")) {
		sdk_source_attach(srv, id, req);
		return;
	}
	if (!strcmp(subtype, "fyai_idle")) {
		sdk_respond(srv, id, fy_mapping(fyai_ctx_transient_gb(
				sdk_server_ctx(srv)), "settled",
				sdk_settled(srv)), NULL);
		return;
	}
	if (!strcmp(subtype, "fyai_fleet_lineage")) {
		sdk_respond(srv, id, fy_invalid, sdk_supervise_lineage(srv, req));
		return;
	}
	if (!strcmp(subtype, "fyai_supervise_answer")) {
		sdk_respond(srv, id, fy_invalid, sdk_supervise_answer(srv, req));
		return;
	}
	if (!strcmp(subtype, "fyai_fleet_tile")) {
		why = NULL;
		model = fyai_fleet_tile_request(sdk_server_ctx(srv), gb, req,
						&why);
		sdk_respond(srv, id, why ? fy_invalid : model, why);
		return;
	}
		if (!strcmp(subtype, "interrupt")) {
		if (srv->busy) {
			sdk_queued_drop(srv);
			fyai_loop_set_interrupted(sdk_server_ctx(srv)->loop, true);
			/* A wait on the loop looks at it now. */
			fyai_waiters_kick(sdk_server_ctx(srv));
		}
		sdk_respond(srv, id, fy_invalid, NULL);
		return;
	}
	if (!strcmp(subtype, "set_permission_mode")) {
		mode = fy_get(req, "mode", "");
		if (!sdk_mode_valid(mode)) {
			sdk_respond(srv, id, fy_invalid,
				    fy_sprintfa("fyai does not support "
						"permission mode '%s'", mode));
			return;
		}
		srv->permission_mode = fy_gb_intern_string(sdk_server_ctx(srv)->cfg->gb,
							   mode);
		sdk_respond(srv, id, fy_invalid, NULL);
		return;
	}
	if (!strcmp(subtype, "set_model")) {
		model = fy_get(req, "model", fy_invalid);
		why = sdk_set_model(srv, fy_is_string(model) ?
				    fy_castp(&model, "") : NULL);
		sdk_respond(srv, id, fy_invalid, why);
		return;
	}
	if (!strcmp(subtype, "get_context_usage")) {
		sdk_respond(srv, id, sdk_context_usage(srv, gb), NULL);
		return;
	}
	if (!strcmp(subtype, "mcp_status")) {
		sdk_respond(srv, id, fy_mapping(gb,
			"mcpServers", sdk_mcp_status(srv, gb)), NULL);
		return;
	}
	sdk_respond(srv, id, fy_invalid,
		    fy_sprintfa("fyai does not support the control request '%s'",
				subtype));
}

static void sdk_images_free(struct sdk_image *images)
{
	struct sdk_image *img;

	while ((img = images)) {
		images = img->next;
		free(img->media_type);
		free(img->name);
		free(img->data);
		free(img);
	}
}

/*
 * Keep the image blocks of the content of a user message, as the Claude
 * Agent SDK sends them: {type: image, source: {type: base64, media_type,
 * data}}. A block of another source is reported and left out. Return 0, or -1
 * after a report.
 */
static int sdk_user_images(struct sdk_server *srv, fy_generic content,
			   struct sdk_image **headp)
{
	struct sdk_image **tail = headp, *img;
	fy_generic block, source;
	const char *type, *data;

	if (!fy_is_sequence(content))
		return 0;
	fy_foreach(block, content) {
		if (!fy_equal(fy_get(block, "type", fy_invalid), "image"))
			continue;
		source = fy_get(block, "source", fy_invalid);
		type = fy_get(source, "type", "");
		data = fy_get(source, "data", (const char *)NULL);
		if (strcmp(type, "base64") || !data) {
			fyai_warning(sdk_server_ctx(srv), "claude-sdk: an image block with "
				     "the source '%s' is not supported; it is "
				     "left out", *type ? type : "?");
			continue;
		}
		img = calloc(1, sizeof(*img));
		fyai_error_check(sdk_server_ctx(srv), img, err,
				 "claude-sdk: cannot keep an image");
		img->data = fyai_base64_decode(data, &img->len);
		img->media_type = strdup(fy_get(source, "media_type", ""));
		img->name = strdup(fy_get(block, "name", "image"));
		fyai_error_check(sdk_server_ctx(srv), img->data && img->media_type &&
				 img->name, err_free,
				 "claude-sdk: an image block holds no valid "
				 "base64 data");
		*tail = img;
		tail = &img->next;
	}
	return 0;
err_free:
	sdk_images_free(img);
err:
	return -1;
}

/* The text of the content of a user message, or NULL. Owned by the caller. */
static char *sdk_user_text(struct sdk_server *srv, fy_generic content)
{
	struct fyai_buf out = { 0 };
	fy_generic block, type;
	const char *s;

	if (fy_is_string(content))
		return strdup(fy_castp(&content, ""));
	if (!fy_is_sequence(content))
		return NULL;
	fy_foreach(block, content) {
		type = fy_get(block, "type", fy_invalid);
		if (fy_equal(type, "image"))	/* see sdk_user_images() */
			continue;
		if (!fy_equal(type, "text")) {
			fyai_warning(sdk_server_ctx(srv),
				     "claude-sdk: a '%s' block of a user message "
				     "is not supported; it is left out",
				     fy_str(type) ? fy_str(type) : "?");
			continue;
		}
		s = fy_get(block, "text", "");
		if ((out.len && fyai_buf_append_data(&out, "\n", 1)) ||
		    fyai_buf_append_data(&out, s, strlen(s))) {
			free(out.data);
			return NULL;
		}
	}
	return out.data ? out.data : strdup("");
}

/*
 * The regular file that the mention @PATH at @start names, owned by the
 * caller, or NULL. A mention can end with punctuation of the sentence.
 */
static char *sdk_mention_path(const char *start, size_t len)
{
	const char *home = getenv("HOME");
	struct stat st;
	char *path;

	for (; len; len--) {
		if (len > 1 && start[0] == '~' && start[1] == '/' && home)
			path = strdup(fy_sprintfa("%s%.*s", home,
						  (int)len - 1, start + 1));
		else
			path = strndup(start, len);
		if (!path)
			return NULL;
		if (!stat(path, &st) && S_ISREG(st.st_mode))
			return path;
		free(path);
		if (!strchr(".,;:!?)'\"", start[len - 1]))
			break;
	}
	return NULL;
}

/*
 * As Claude Code, add the content of each file that the prompt names as
 * @PATH, as a call of Read and its result. The result is in the transient
 * builder, or @prompt when it names no file.
 */
static const char *sdk_mentions(struct sdk_server *srv, const char *prompt)
{
	struct fyai_ctx *ctx = sdk_server_ctx(srv);
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	const struct fyai_tool_def *read = fyai_tool_find("read_file");
	struct fyai_buf out = { 0 };
	const char *p, *json, *head, *content, *res = prompt;
	char *path;
	fy_generic result;
	size_t len;
	bool ok;
	int rc;

	if (!read || !read->run)
		return prompt;
	rc = fyai_buf_append_data(&out, prompt, strlen(prompt));
	for (p = prompt; !rc && (p = strchr(p, '@')); p++) {
		if (p != prompt && !strchr(" \t\r\n", p[-1]))
			continue;
		len = strcspn(p + 1, " \t\r\n");
		path = len ? sdk_mention_path(p + 1, len) : NULL;
		if (!path)
			continue;
		result = read->run(ctx, fy_mapping(gb, "path", path), &ok);
		content = fy_castp(&result, (const char *)NULL);
		json = fyut_emit_json_string(gb, fy_mapping(gb, "file_path", path));
		head = json ? fy_gb_intern_string(gb, fy_sprintfa(
			"\n\nCalled the Read tool with the following input: "
			"%s\n\nResult of calling the Read tool:\n", json)) :
			NULL;
		if (content && ok && head)
			rc = fyai_buf_append_data(&out, head,
							 strlen(head)) ||
			     fyai_buf_append_data(&out, content,
							 strlen(content));
		else
			fyai_warning(ctx, "claude-sdk: cannot read %s, which "
				     "the prompt names", path);
		free(path);
	}
	if (rc)
		fyai_error(ctx, "claude-sdk: cannot add the files that the "
			   "prompt names");
	else if (out.len != strlen(prompt))
		res = fy_gb_intern_string(gb, out.data);
	free(out.data);
	return res ? res : prompt;
}

static void sdk_user(struct sdk_server *srv, fy_generic frame)
{
	struct sdk_input *in;
	struct sdk_image *images = NULL;
	fy_generic origin, content;
	const char *json;
	char *text;

	content = fy_get_at_path(frame, "message", "content");
	text = sdk_user_text(srv, content);
	if (sdk_user_images(srv, content, &images)) {
		sdk_images_free(images);
		free(text);
		return;
	}
	if ((!text || !*text) && !images) {
		fyai_warning(sdk_server_ctx(srv), "claude-sdk: a user message has no text");
		free(text);
		return;
	}
	in = calloc(1, sizeof(*in));
	if (!in) {
		fyai_error(sdk_server_ctx(srv), "claude-sdk: cannot queue a user message");
		sdk_images_free(images);
		free(text);
		srv->failed = true;
		return;
	}
	in->text = text ? text : strdup("");
	in->images = images;
	if (!in->text) {
		fyai_error(sdk_server_ctx(srv), "claude-sdk: cannot queue a user message");
		sdk_images_free(images);
		free(in);
		free(text);
		srv->failed = true;
		return;
	}
	in->composed = fy_get(frame, "client_composed", false);
	in->queued = fy_get(frame, "queued", false);
	/* A line for an attached agent, or the answer to its question, is not
	 * a message of the conversation. */
	if (srv->remote_worker && !in->images &&
	    fyai_agents_input(sdk_server_ctx(srv), in->text)) {
		if (in->queued)
			fyai_session_queued_set(sdk_server_ctx(srv),
						++srv->queued_taken);
		free(in->text);
		free(in);
		return;
	}
	/* Deliver line to a running command waiting for stdin (e.g., login). */
	if (srv->remote_worker && !in->images &&
	    fyai_cmd_session_input(sdk_server_ctx(srv), in->text)) {
		if (in->queued)
			fyai_session_queued_set(sdk_server_ctx(srv),
						++srv->queued_taken);
		free(in->text);
		free(in);
		return;
	}
	origin = fy_get(frame, "origin", fy_invalid);
	if (fy_is_mapping(origin)) {
		json = fyut_emit_json_string(fyai_ctx_transient_gb(sdk_server_ctx(srv)), origin);
		in->origin_json = json ? strdup(json) : NULL;
	}
	*srv->tail = in;
	srv->tail = &in->next;
}

/*
 * A line that the client typed during a turn joins the turn at its next tool
 * boundary, as a line of a local session does. Only a plain line that the
 * client holds in its queue is taken; the client drops it when it sees the
 * count.
 */
static struct sdk_input *sdk_queued_head(struct sdk_server *srv)
{
	struct sdk_input *in = srv->head;

	if (!in || !in->queued || in->command_id || in->event || in->images ||
	    in->origin_json)
		return NULL;
	return in;
}

static const char *sdk_line_peek(struct fyai_ctx *ctx, void *data)
{
	struct sdk_input *in = sdk_queued_head(data);

	(void)ctx;
	return in ? in->text : NULL;
}

static char *sdk_line_take(struct fyai_ctx *ctx, void *data)
{
	struct sdk_server *srv = data;
	struct sdk_input *in = sdk_queued_head(srv);
	char *text;

	if (!in)
		return NULL;
	srv->head = in->next;
	if (!srv->head)
		srv->tail = &srv->head;
	text = in->text;
	free(in);
	fyai_session_queued_set(ctx, ++srv->queued_taken);
	return text;
}

static void sdk_source_tunnel(struct sdk_server *srv, const char *name);

/* The server names a source that attached to the root session. */
static void sdk_sources_frame(struct sdk_server *srv, fy_generic frame)
{
	fy_generic name;

	fy_foreach(name, fy_get(frame, "sources", fy_seq_empty))
		sdk_source_tunnel(srv, fy_castp(&name, ""));
}

static void sdk_frame(struct fyrpc_conn *conn, fy_generic frame, void *data)
{
	struct sdk_server *srv = data;
	fy_generic type;

	(void)conn;
	type = fy_get(frame, "type", fy_invalid);
	if (fy_equal(type, "control_request"))
		sdk_control(srv, frame);
	else if (fy_equal(type, "user"))
		sdk_user(srv, frame);
	else if (fy_equal(type, "control_response"))
		sdk_response(srv, frame);
	else if (fy_equal(type, "fyai_event_ack"))
		sdk_conv_acked(srv, fy_get(frame, "id", ""),
			       fy_get(frame, "published", false),
			       fy_get(frame, "expired", false));
	else if (fy_equal(type, "fyai_sources"))
		sdk_sources_frame(srv, frame);
	else if (fy_equal(type, "fyai_source_mcp") ||
		 fy_equal(type, "fyai_source_detach"))
		sdk_source_frame(srv, frame);
	else if (!fy_equal(type, "control_cancel_request"))
		fyai_debug(sdk_server_ctx(srv), "claude-sdk: a '%s' frame is ignored",
			   fy_str(type) ? fy_str(type) : "?");
}

/* A new UUID in the transient builder: a frame takes it at once. */
static const char *sdk_new_uuid(struct sdk_server *srv)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(sdk_server_ctx(srv));
	const char *s;
	char id[40];

	if (!gb || !sdk_uuid(id, sizeof(id)))
		return "";
	s = fy_gb_intern_string(gb, id);
	return s ? s : "";
}

/* Usage as an Anthropic usage object, from fyai usage counts. */
static fy_generic sdk_usage(struct fy_generic_builder *gb, long long input,
			    long long output, long long cached,
			    long long cache_write)
{
	return fy_mapping(gb,
		"input_tokens", input,
		"output_tokens", output,
		"cache_read_input_tokens", cached,
		"cache_creation_input_tokens", cache_write);
}

/* Keep the text blocks of an answer as the text of the result. */
static void sdk_keep_text(struct sdk_server *srv, fy_generic content)
{
	struct fyai_buf out = { 0 };
	fy_generic block;
	const char *s;

	fy_foreach(block, content) {
		if (!fy_equal(fy_get(block, "type", fy_invalid), "text"))
			continue;
		s = fy_get(block, "text", "");
		if (fyai_buf_append_data(&out, s, strlen(s))) {
			free(out.data);
			return;
		}
	}
	if (!out.data)
		return;
	free(srv->result_text);
	srv->result_text = out.data;
}

static void sdk_stream_event(struct sdk_server *srv, fy_generic event)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(sdk_server_ctx(srv));

	sdk_send(srv, fy_mapping(gb,
		"type", "stream_event",
		"uuid", sdk_new_uuid(srv),
		"session_id", srv->session_id,
		"event", event,
		"parent_tool_use_id", fy_null));
}

/*
 * Stream a chunk of answer text as the events of an Anthropic message: the
 * first chunk of a response opens the message and its text block.
 */
static void sdk_text(struct fyai_ctx *ctx, const char *text, size_t len,
		     void *data)
{
	struct sdk_server *srv = data;
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	char msgid[48];

	if (!srv->stream_open) {
		snprintf(msgid, sizeof(msgid), "msg_%s", sdk_new_uuid(srv));
		sdk_stream_event(srv, fy_mapping(gb,
			"type", "message_start",
			"message", fy_mapping(gb,
				"id", msgid,
				"type", "message",
				"role", "assistant",
				"model", ctx->cfg->model ? ctx->cfg->model : "",
				"content", fy_seq_empty,
				"stop_reason", fy_null,
				"stop_sequence", fy_null,
				"usage", sdk_usage(gb, 0, 0, 0, 0))));
		sdk_stream_event(srv, fy_mapping(gb,
			"type", "content_block_start",
			"index", 0LL,
			"content_block", fy_mapping(gb, "type", "text",
						    "text", "")));
		srv->stream_open = true;
	}
	sdk_stream_event(srv, fy_mapping(gb,
		"type", "content_block_delta",
		"index", 0LL,
		"delta", fy_mapping(gb, "type", "text_delta",
				    "text", fy_sprintfa("%.*s", (int)len, text))));
}

/* Close the streamed message of a response that has ended. */
static void sdk_stream_close(struct sdk_server *srv, bool tools,
			     long long output)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(sdk_server_ctx(srv));

	if (!srv->stream_open)
		return;
	srv->stream_open = false;
	sdk_stream_event(srv, fy_mapping(gb,
		"type", "content_block_stop", "index", 0LL));
	sdk_stream_event(srv, fy_mapping(gb,
		"type", "message_delta",
		"delta", fy_mapping(gb,
			"stop_reason", tools ? "tool_use" : "end_turn",
			"stop_sequence", fy_null),
		"usage", fy_mapping(gb, "output_tokens", output)));
	sdk_stream_event(srv, fy_mapping(gb, "type", "message_stop"));
}

static bool sdk_has_tool_use(fy_generic content)
{
	fy_generic block;

	fy_foreach(block, content)
		if (fy_equal(fy_get(block, "type", fy_invalid), "tool_use"))
			return true;
	return false;
}

/* Only the tool_use and tool_result blocks of @content. */
static fy_generic sdk_blocks_tools(struct fy_generic_builder *gb,
				   fy_generic content)
{
	fy_generic out, block;

	out = fy_seq_empty;
	fy_foreach(block, content)
		if (fy_any_equal(fy_get(block, "type", fy_invalid),
				 "tool_use", "tool_result"))
			out = fy_append(gb, out, block);
	return out;
}

/*
 * Send the messages of one step: of the turn, or, with @parent, of the
 * sub-agent that the tool use @parent started. A sub-agent shows its text
 * only when the SDK asked for it.
 */
static void sdk_send_step(struct sdk_server *srv, fy_generic messages,
			  fy_generic usage, const char *model,
			  const char *parent)
{
	struct fyai_ctx *ctx = sdk_server_ctx(srv);
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	fy_generic blocks, m, content, parent_id;
	char msgid[48];
	const char *role;

	blocks = fyai_messages_blocks(ctx, messages);
	if (fy_is_invalid(blocks)) {
		fyai_error(ctx, "claude-sdk: cannot convert a step of the turn");
		if (!parent)
			srv->failed = true;
		return;
	}
	parent_id = parent ? fy_value(gb, parent) : fy_null;
	fy_foreach(m, blocks) {
		role = fy_get(m, "role", "");
		content = sdk_blocks_view(gb, fy_get(m, "content", fy_seq_empty));
		if (parent && !srv->forward_text) {
			content = sdk_blocks_tools(gb, content);
			if (fy_empty(content))
				continue;
		}
		if (!strcmp(role, "assistant")) {
			if (!parent) {
				srv->num_turns++;
				sdk_stream_close(srv, sdk_has_tool_use(content),
						 fy_get(usage, "output", 0LL));
				sdk_keep_text(srv, content);
			}
			snprintf(msgid, sizeof(msgid), "msg_%s",
				 sdk_new_uuid(srv));
			sdk_send(srv, fy_mapping(gb,
				"type", "assistant",
				"message", fy_mapping(gb,
					"id", msgid,
					"type", "message",
					"role", "assistant",
					"model", model,
					"content", content,
					"stop_reason", fy_null,
					"stop_sequence", fy_null,
					"usage", sdk_usage(gb,
						fy_get(usage, "input", 0LL),
						fy_get(usage, "output", 0LL),
						fy_get(usage, "cached", 0LL),
						fy_get(usage, "cache_write", 0LL))),
				"parent_tool_use_id", parent_id,
				"session_id", srv->session_id,
				"uuid", sdk_new_uuid(srv)));
		} else {
			sdk_send(srv, fy_mapping(gb,
				"type", "user",
				"message", fy_mapping(gb,
					"role", "user",
					"content", content),
				"parent_tool_use_id", parent_id,
				"session_id", srv->session_id,
				"uuid", sdk_new_uuid(srv)));
		}
	}
}

static void sdk_observe(struct fyai_ctx *ctx, fy_generic turn, void *data)
{
	sdk_send_step(data, fy_get(turn, "messages", fy_seq_empty),
		      fy_get(fyai_turn_meta(turn), "usage", fy_invalid),
		      ctx->cfg->model ? ctx->cfg->model : "", NULL);
}

/* A step of a sub-agent belongs to the tool use that started it. */
static void sdk_agent_observe(struct fyai_ctx *ctx, fy_generic call,
			      fy_generic step, void *data)
{
	fy_generic model;
	const char *id;

	id = fyai_tool_call_id(ctx, call);
	if (!id || !*id)
		return;
	model = fy_get(step, "model", fy_invalid);
	sdk_send_step(data, fy_get(step, "messages", fy_seq_empty),
		      fy_get(step, "usage", fy_invalid), fy_castp(&model, ""),
		      id);
}

static void sdk_send_init(struct sdk_server *srv)
{
	struct fyai_ctx *ctx = sdk_server_ctx(srv);
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	fy_generic tools, tool, names, input;
	const char *name;
	char cwd[PATH_MAX];

	names = fy_seq_empty;
	tools = ctx->cfg->enable_tools ? make_tools_filtered(ctx) :
		fy_seq_empty;
	fy_foreach(tool, tools) {
		name = fy_get(fy_get(tool, "function", fy_invalid), "name", "");
		names = fy_append(gb, names,
				  sdk_tool_view(gb, name, fy_invalid, &input));
	}
	fy_foreach(tool, fyai_mcp_tools(ctx->mcp))
		names = fy_append(gb, names,
			fy_get(fy_get(tool, "function", fy_invalid), "name", ""));
	sdk_send(srv, fy_mapping(gb,
		"type", "system",
		"subtype", "init",
		"cwd", getcwd(cwd, sizeof(cwd)) ? cwd : "",
		"session_id", srv->session_id,
		"tools", names,
		"mcp_servers", sdk_mcp_status(srv, gb),
		"model", ctx->cfg->model ? ctx->cfg->model : "",
		"permissionMode", srv->permission_mode,
		"slash_commands", fy_seq_empty,
		"apiKeySource", "none",
		"claude_code_version", FYAI_CLAUDE_SDK_VERSION,
		"output_style", "default",
		"agents", srv->agents,
		"skills", fy_seq_empty,
		"plugins", fy_seq_empty,
		"uuid", sdk_new_uuid(srv)));
}

static long long sdk_elapsed_ms(const struct timespec *start)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (long long)(now.tv_sec - start->tv_sec) * 1000 +
	       (now.tv_nsec - start->tv_nsec) / 1000000;
}

/* Add a user message of @text to the conversation and store it. */
static int sdk_add_user(struct sdk_server *srv, const char *text)
{
	struct fyai_ctx *ctx = sdk_server_ctx(srv);
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	fy_generic user, turn, skill;
	const char *shown, *body;
	int rc;

	/*
	 * The images that the user message carries are pending. They go with
	 * this message and no other; a message that the program writes carries
	 * none. A line "/NAME ARGS" that names a skill sends the skill, and
	 * the transcript shows the line.
	 */
	shown = fyai_media_pending_display(ctx, text);
	skill = fyai_skill_user_message(ctx, gb, text);
	body = fy_is_string(skill) ? fy_castp(&skill, text) : text;
	user = fyai_media_pending_any(ctx) ?
		fyai_make_user_message(ctx, body) :
		fyai_make_instruction_message(ctx, body);
	turn = fyai_turn_append(ctx, ctx->turn->last_message, fy_sequence(gb, user));
	turn = fyai_output_record(ctx, turn, FYAI_OUTPUT_USER,
				  shown ? shown : text);
	fyai_error_check(ctx, fy_is_valid(turn), err,
			 "claude-sdk: cannot add the user message");
	ctx->turn->last_message = fy_gb_internalize(ctx->arena->gb, turn);
	fyai_error_check(ctx, fy_is_valid(ctx->turn->last_message), err,
			 "claude-sdk: cannot keep the user message");
	rc = fyai_publish_state(ctx);
	fyai_error_check(ctx, !rc, err,
			 "claude-sdk: cannot store the user message");
	return 0;
err:
	return -1;
}

/* Add the queued event @ev to the conversation and store it. */
static int sdk_add_event(struct sdk_server *srv,
			 const struct fyai_event_input *ev)
{
	struct fyai_ctx *ctx = sdk_server_ctx(srv);
	fy_generic turn;
	int rc;

	turn = fyai_turn_append_event(ctx, ctx->turn->last_message, ev);
	fyai_error_check(ctx, fy_is_valid(turn), err,
			 "claude-sdk: cannot add the event");
	ctx->turn->last_message = fy_gb_internalize(ctx->arena->gb, turn);
	fyai_error_check(ctx, fy_is_valid(ctx->turn->last_message), err,
			 "claude-sdk: cannot keep the event");
	rc = fyai_publish_state(ctx);
	fyai_error_check(ctx, !rc, err, "claude-sdk: cannot store the event");
	return 0;
err:
	return -1;
}

/*
 * Run the model on the conversation and store what it did. Returns the cause
 * of a turn that stopped, owned by the caller, or NULL.
 */
static char *sdk_run(struct sdk_server *srv, bool *okp)
{
	struct fyai_ctx *ctx = sdk_server_ctx(srv);
	fy_generic turn, diag, value;
	char *cause = NULL;
	int rc;

	*okp = false;
	ctx->turn->stop = FYAI_TURN_STOP_NONE;
	ctx->turn->gate = sdk_gate_needed(srv) ? &sdk_gate_ops : NULL;
	ctx->turn->gate_data = srv;
	srv->busy = true;
	fyai_session_turn_set(ctx, true);
	turn = fyai_run_turn(ctx, ctx->turn->last_message);
	fyai_session_turn_set(ctx, false);
	srv->busy = false;
	ctx->turn->gate = NULL;
	ctx->turn->gate_data = NULL;
	/* A response that streamed and failed still ends its message. */
	sdk_stream_close(srv, false, 0);
	diag = fy_generic_get_diag(turn);
	if (fy_is_valid(diag) && !fy_is_null(diag)) {
		cause = strdup(fy_castp(&diag, ""));
		fyai_error(ctx, "%s", cause ? cause : "the turn stopped");
		value = fy_generic_indirect_get_value(turn);
	} else {
		value = turn;
	}
	if (fy_is_valid(value)) {
		ctx->turn->last_message = value;
		rc = fyai_publish_state(ctx);
		fyai_error_check(ctx, !rc, out,
				 "claude-sdk: cannot store the turn");
	}
	*okp = fy_is_valid(value) && !cause;
out:
	return cause;
}

/* A model that answers in prose is reminded of the structured output. */
#define SDK_OUTPUT_RETRIES	3

/* Run one turn for the user message @in and send its result. */
static void sdk_turn(struct sdk_server *srv, const struct sdk_input *in)
{
	const char *text = in->text;
	const struct sdk_image *img;
	struct fyai_ctx *ctx = sdk_server_ctx(srv);
	struct fyai_cfg *cfg = ctx->cfg;
	struct fy_generic_builder *gb;
	struct timespec start;
	struct sdk_wait w;
	fy_generic input, frame;
	long long in0, out0, cached0, write0, ms;
	const char *prompt, *subtype = NULL, *reason;
	double cost0;
	char *cause = NULL;
	bool ok, again, api_error;
	long status;
	int rc, retries;

	srv->turns_run++;
	clock_gettime(CLOCK_MONOTONIC, &start);
	in0 = ctx->usage->input;
	out0 = ctx->usage->output;
	cached0 = ctx->usage->cached;
	write0 = ctx->usage->cache_write;
	cost0 = ctx->usage->cost;
	srv->num_turns = 0;
	free(srv->result_text);
	srv->result_text = NULL;
	srv->denials = fy_seq_empty;
	ctx->turn->structured_output = fy_invalid;
	memset(&w, 0, sizeof(w));

	ok = false;
	rc = fyai_setup_transient_builder(ctx);
	fyai_error_check(ctx, !rc, done, "claude-sdk: cannot prepare the turn");
	gb = fyai_ctx_transient_gb(ctx);
	sdk_send_init(srv);

	if (in->resume) {
		fyai_error_check(ctx, fyai_turn_continuable(ctx->turn->last_message), done,
				 "claude-sdk: the conversation does not end with a tool "
				 "result or a message to answer");
		goto run;
	}
	/* The turn starts from what the branch holds now. */
	rc = fyai_session_follow(ctx);
	if (rc)		/* fyai_session_follow() says why */
		goto done;
	fyai_error_check(ctx, fyai_credential_available(ctx), done,
			 "no API key or ChatGPT login is available for provider '%s'",
			 ctx->cfg->provider ? ctx->cfg->provider : "?");
	if (in->event) {
		rc = sdk_add_event(srv, &in->ev);
		if (rc)		/* sdk_add_event() says why */
			goto done;
		goto run;
	}
	prompt = text;
	if (sdk_has_hooks(srv, "UserPromptSubmit")) {
		input = fy_assoc(gb, sdk_hook_input(srv, "UserPromptSubmit"),
				 "prompt", text);
		rc = sdk_hooks_wait(srv, "UserPromptSubmit", input, &w);
		fyai_error_check(ctx, !rc, done,
				 "claude-sdk: the hooks of the prompt did not "
				 "answer");
		if (w.block || w.stop) {
			cause = strdup(fy_sprintfa("a hook blocked the prompt%s%s",
				w.reason || w.stop_reason ? ": " : "",
				w.reason ? w.reason :
				w.stop_reason ? w.stop_reason : ""));
			goto done;
		}
		if (w.context)
			prompt = fy_sprintfa("%s\n\n%s", text, w.context);
		sdk_wait_free(&w);
	}
	if (!in->composed)
		prompt = sdk_mentions(srv, prompt);
	/* The attachments of the message wait for sdk_add_user(). A client of
	 * a worker attached its own with a command: they stay. */
	if (!srv->remote_worker)
		fyai_media_pending_clear(ctx);
	for (img = in->images; img; img = img->next) {
		rc = fyai_media_attach_bytes(ctx, img->data, img->len,
					     *img->media_type ?
						img->media_type : NULL,
					     img->name);
		if (rc) {	/* the attach says why */
			fyai_media_pending_clear(ctx);
			cause = strdup("an image of the message cannot be "
				       "attached");
			goto done;
		}
	}
	rc = sdk_add_user(srv, prompt);
	if (rc)		/* sdk_add_user() says why */
		goto done;

run:
	for (again = false, retries = 0; ; ) {
		cause = sdk_run(srv, &ok);
		if (!ok)
			break;
		if (fy_is_mapping(ctx->turn->output_schema) &&
		    !fy_is_valid(ctx->turn->structured_output) &&
		    retries < SDK_OUTPUT_RETRIES) {
			retries++;
			rc = sdk_add_user(srv, "Give the answer now: call the "
					  "structured_output tool with the "
					  "answer as its arguments.");
			if (rc) {	/* sdk_add_user() says why */
				ok = false;
				break;
			}
			continue;
		}
		if (!sdk_has_hooks(srv, "Stop"))
			break;
		input = fy_assoc(gb, sdk_hook_input(srv, "Stop"),
				 "stop_hook_active", (_Bool)again,
				 "last_assistant_message",
				 srv->result_text ? srv->result_text : "");
		rc = sdk_hooks_wait(srv, "Stop", input, &w);
		/* A Stop hook that blocks gives the model a reason to go on. */
		if (rc || w.stop || !w.block) {
			sdk_wait_free(&w);
			break;
		}
		rc = sdk_add_user(srv, w.reason ? w.reason : "Continue.");
		sdk_wait_free(&w);
		if (rc) {	/* sdk_add_user() says why */
			ok = false;
			break;
		}
		again = true;
	}

done:
	sdk_wait_free(&w);
	/* A turn that asked for structured output ends with it. */
	if (ok && fy_is_mapping(ctx->turn->output_schema) &&
	    !fy_is_valid(ctx->turn->structured_output)) {
		ok = false;
		cause = strdup("the model gave no structured output");
		subtype = "error_max_structured_output_retries";
	}
	/*
	 * A failed provider request ends a loop that itself completed: the
	 * result has subtype success, the reason in its text, and no errors.
	 */
	api_error = !ok && !subtype &&
		    ctx->turn->stop == FYAI_TURN_STOP_REQUEST;
	if (api_error) {
		free(cause);
		cause = fyai_diag_string(fyai_cfg_diag(cfg));
		subtype = "success";
	}
	if (!ok && !cause)
		cause = fyai_diag_string(fyai_cfg_diag(cfg));
	if (!ok && !subtype)
		subtype = ctx->turn->stop == FYAI_TURN_STOP_LIMIT ?
				"error_max_turns" :
			  ctx->turn->stop == FYAI_TURN_STOP_COST ?
				"error_max_budget_usd" :
				"error_during_execution";
	reason = ok ? "completed" : api_error ? "api_error" :
		 ctx->turn->stop == FYAI_TURN_STOP_LIMIT ? "max_turns" : NULL;
	ms = sdk_elapsed_ms(&start);
	gb = fyai_ctx_transient_gb(ctx);
	frame = fy_mapping(gb,
		"type", "result",
		"subtype", ok ? "success" : subtype,
		"is_error", (_Bool)!ok,
		"duration_ms", ms,
		"duration_api_ms", ms,
		"num_turns", srv->num_turns,
		"result", ok ? (srv->result_text ? srv->result_text : "") :
			(cause && *cause ? cause : "the turn did not complete"),
		"stop_reason", ok ? fy_value(gb, "end_turn") : fy_null,
		"session_id", srv->session_id,
		"total_cost_usd", ctx->usage->cost - cost0,
		"usage", sdk_usage(gb,
			ctx->usage->input - in0, ctx->usage->output - out0,
			ctx->usage->cached - cached0,
			ctx->usage->cache_write - write0),
		"permission_denials", fy_is_valid(srv->denials) ?
			srv->denials : fy_seq_empty,
		"uuid", sdk_new_uuid(srv));
	if (reason)
		frame = fy_assoc(gb, frame, "terminal_reason", reason);
	status = fyai_xfer_last_status(ctx);
	if (api_error && status >= 400)
		frame = fy_assoc(gb, frame, "api_error_status", status);
	if (api_error)
		frame = fy_assoc(gb, frame, "errors", fy_seq_empty);
	else if (!ok)
		frame = fy_assoc(gb, frame, "errors", fy_sequence(gb,
			cause && *cause ? cause : "the turn did not complete"));
	if (ok && fy_is_valid(ctx->turn->structured_output))
		frame = fy_assoc(gb, frame, "structured_output",
				 ctx->turn->structured_output);
	/* The origin of the prompt marks the result that answers it. */
	if (in->origin_json)
		frame = fy_assoc(gb, frame, "origin",
				 fyut_parse_json_string(gb, in->origin_json));
	sdk_send(srv, frame);
	srv->last_error = !ok;
	free(cause);
	/* The client of a worker shows what the turn raised in its panel. */
	if (srv->remote_worker)
		fyai_ui_diag_drain(ctx, "error");
	else
		fyai_diag_drain(fyai_cfg_diag(cfg));
	fyai_cleanup_transient_builder(ctx);
}

/*
 * Start the conversation of a session that has no exchange with the system
 * prompt of the configuration and the text of --append-system-prompt.
 */
static int sdk_system_seed(struct sdk_server *srv)
{
	struct fyai_ctx *ctx = sdk_server_ctx(srv);
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	const char *text = ctx->cfg->system_prompt;
	fy_generic turn;

	if (srv->append && *srv->append)
		text = fy_sprintfa("%s\n\n%s", text, srv->append);
	turn = fyai_turn_append(ctx, fy_invalid,
		fy_sequence(gb, fyai_make_system_message(ctx, text)));
	turn = fyai_output_record(ctx, turn, FYAI_OUTPUT_SYSTEM, text);
	ctx->turn->last_message = fy_gb_internalize(ctx->arena->gb, turn);
	fyai_error_check(ctx, fy_is_valid(ctx->turn->last_message), err,
			 "claude-sdk: cannot keep the system prompt");
	return 0;
err:
	return -1;
}

/*
 * Append --append-system-prompt to the system prompt of a session that has
 * no exchange. The setup made that prompt, from the configuration, before
 * this runs.
 */
static int sdk_system_append(struct sdk_server *srv)
{
	struct fyai_ctx *ctx = sdk_server_ctx(srv);
	int rc;

	if (!srv->append || !*srv->append)
		return 0;
	if (!ctx->bstate->session_unstored) {
		fyai_warning(ctx, "claude-sdk: a resumed session keeps its "
			     "system prompt");
		return 0;
	}
	rc = fyai_setup_transient_builder(ctx);
	fyai_error_check(ctx, !rc, err,
			 "claude-sdk: cannot prepare the system prompt");
	rc = sdk_system_seed(srv);
	fyai_cleanup_transient_builder(ctx);
	return rc;
err:
	return -1;
}

/*
 * /clear starts a new session, as in Claude Code: the conversation_reset
 * frame names the session that ends, and the result the one that starts.
 */
static void sdk_clear(struct sdk_server *srv)
{
	struct fyai_ctx *ctx = sdk_server_ctx(srv);
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	const char *name;
	char *old, *sid;
	int rc;

	sid = strdup(sdk_new_uuid(srv));
	fyai_error_check(ctx, sid && *sid, err,
			 "claude-sdk: cannot name a new session");
	name = fy_sprintfa("%s%s", SDK_BRANCH_PREFIX, sid);
	rc = fyai_ctx_set_branch(ctx, name);
	fyai_error_check(ctx, !rc, err,
			 "claude-sdk: cannot select the new session");
	/* The configuration goes with it; the conversation does not. */
	ctx->bstate->session_unstored = fyai_ctx_keep_str(ctx, name);
	fyai_error_check(ctx, ctx->bstate->session_unstored, err,
			 "claude-sdk: cannot keep the new session name");
	ctx->bstate->desc = fy_invalid;
	ctx->bstate->agent = fy_invalid;
	fyai_ctx_branch_prev_set(ctx, fy_invalid);
	old = srv->session_id;
	srv->session_id = sid;
	sid = NULL;
	rc = sdk_system_seed(srv);
	sdk_send(srv, fy_mapping(gb,
		"type", "conversation_reset",
		"new_conversation_id", srv->session_id,
		"uuid", sdk_new_uuid(srv),
		"session_id", old));
	free(old);
	sdk_send(srv, fy_mapping(gb,
		"type", "result",
		"subtype", rc ? "error_during_execution" : "success",
		"is_error", (_Bool)!!rc,
		"duration_ms", 0LL,
		"duration_api_ms", 0LL,
		"num_turns", 0LL,
		"result", "",
		"stop_reason", fy_null,
		"session_id", srv->session_id,
		"total_cost_usd", 0.0,
		"usage", sdk_usage(gb, 0, 0, 0, 0),
		"permission_denials", fy_seq_empty,
		"uuid", sdk_new_uuid(srv)));
	srv->last_error = !!rc;
	fyai_diag_drain(fyai_ctx_diag(ctx));
	fyai_cleanup_transient_builder(ctx);
	return;
err:
	free(sid);
	srv->failed = true;
	fyai_cleanup_transient_builder(ctx);
}

/* True for a prompt that is the command /clear. */
static bool sdk_is_clear(const char *text)
{
	while (*text == ' ' || *text == '\t' || *text == '\n')
		text++;
	if (strncmp(text, "/clear", 6))
		return false;
	for (text += 6; *text == ' ' || *text == '\t' || *text == '\n'; )
		text++;
	return !*text;
}

/* Take the session, the settings, the rules and the system prompt. */
static int sdk_cmd_setup(struct fyai_cmd_call *call, struct sdk_server *srv)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	struct fyai_event_loop *el = fyai_ctx_loop(ctx);
	const char *branch, *mode, *text, *session_type;
	bool found;
	int rc;

	srv->remote_worker = fyai_cmd_arg_bool(call, "remote_worker");
	if (srv->remote_worker) {
		ctx->turn->line_peek = sdk_line_peek;
		ctx->turn->line_take = sdk_line_take;
		ctx->turn->line_data = srv;
	}
	ctx->cfg->reload_worker = srv->remote_worker &&
				  fyai_cmd_arg_bool(call, "local_session");
	/* Server-spawned workers already communicate through a server. */
	srv->at_server = srv->remote_worker && !ctx->cfg->reload_worker;
	/*
	 * A worker presents nothing: its sink gives the client Markdown and
	 * bands, which the client renders at its own width. The invocation
	 * layer keeps it over each change of the configuration.
	 */
	if (srv->remote_worker) {
		fyai_uistores_set_draw_off(ctx, true);
		ctx->cfg->markdown_unshown = !ctx->cfg->markdown;
		rc = fyai_config_invocation_set(ctx, "display/markdown",
						fy_true);
		if (!rc)
			rc = fyai_config_rederive(ctx);
		if (!rc)
			rc = fyai_auth_resolve(ctx);
		if (!rc)
			rc = fyai_request_state_apply(ctx);
		fyai_error_check(ctx, !rc, out,
				 "claude-sdk: cannot render for a remote client");
	}
	srv->ctx = ctx;
	ctx->agents_src = &srv->agents_src;
	srv->tail = &srv->head;
	/* Standalone sessions open their own attached-source listener if configured. */
	if (!srv->at_server && !fyai_agent_delegated(ctx) &&
	    fyai_source_listen_path(ctx) &&
	    fyai_source_listen_start(ctx, fyai_source_listen_path(ctx)) &&
	    ctx->cfg->listen_sources) {
		rc = -1;
		goto out;
	}
	/* Server-managed workers route event-source conversations via the server. */
	if (srv->remote_worker) {
		ctx->mcp_conv_sink = sdk_conv_sink;
		ctx->mcp_conv_sink_data = srv;
		ctx->mcp->source_ready = sdk_source_ready;
		ctx->mcp->source_ready_data = srv;
	}
	srv->denials = fy_seq_empty;
	srv->agents = fy_seq_empty;
	fyai_error_check(ctx, el, out, "claude-sdk: no event loop");

	branch = fyai_ctx_branch(ctx);
	/* The ID of an sdk/ branch is its name below the prefix. */
	found = !strncmp(branch, SDK_BRANCH_PREFIX, strlen(SDK_BRANCH_PREFIX));
	srv->session_id = strdup(found ? branch + strlen(SDK_BRANCH_PREFIX) :
				branch);
	fyai_error_check(ctx, srv->session_id, out,
			 "claude-sdk: cannot keep the session ID");
	/*
	 * The session of a fyai client runs as a local session does: the sandbox
	 * and the gates of fyai decide, and no tool call asks for permission.
	 */
	mode = fyai_cmd_arg_str(call, "permission_mode");
	session_type = fyai_cmd_arg_str(call, "session_type");
	/*
	 * fyai guarantees the containment, so the bridge asks no one unless
	 * the client chose a mode or brings a prompt tool to answer.
	 */
	srv->permission_mode = mode ? mode :
			      (session_type && !strcmp(session_type, "fyai")) ||
			      !fyai_cmd_arg_str(call, "permission_prompt_tool") ?
			      "bypassPermissions" : "default";
	/* A change of the configuration during the session keeps them. */
	rc = fyai_setup_transient_builder(ctx);
	if (!rc)
		rc = sdk_settings(ctx->transient->gb, call->args,
				  sdk_session_setting, ctx);
	fyai_cleanup_transient_builder(ctx);
	if (rc)		/* the setter says why */
		goto out;
	srv->model = fy_get(ctx->cfg->config_doc, "model", (const char *)NULL);
	if (srv->model)
		srv->model = fy_gb_intern_string(ctx->cfg->gb, srv->model);
	srv->can_use_tool = fyai_cmd_arg_str(call, "permission_prompt_tool") !=
			   NULL;
	text = fyai_cmd_arg_str(call, "allowed_tools");
	rc = text ? sdk_rules_parse(text, &srv->allow) : 0;
	fyai_error_check(ctx, !rc, out, "claude-sdk: cannot keep the rules");
	text = fyai_cmd_arg_str(call, "disallowed_tools");
	rc = text ? sdk_rules_parse(text, &srv->deny) : 0;
	fyai_error_check(ctx, !rc, out, "claude-sdk: cannot keep the rules");

	srv->append = fyai_cmd_arg_str(call, "append_system_prompt");
	rc = sdk_system_append(srv);
	if (rc)		/* sdk_system_append() says why */
		goto out;
	return 0;
out:
	return -1;
}

/*
 * The channel of a worker closed: the client is gone, and nobody can answer a
 * question or read a result. A worker that is not retained by a server ends,
 * so what waits is ended with no answer, and the turn is interrupted.
 */
static void sdk_channel_closed(void *data)
{
	struct sdk_server *srv = data;
	struct fyai_ctx *ctx = sdk_server_ctx(srv);

	/*
	 * On unexpected client hangup while work is active, hand off the local
	 * worker to the project server (as in /background) instead of exiting.
	 * Idle workers terminate with their client.
	 */
	if (srv->remote_worker && !srv->at_server && srv->adopt_fd < 0 &&
	    !srv->quit_asked && fyai_session_working(ctx)) {
		if (srv->reg && !srv->reg_lost && !fyrpc_conn_closed(srv->reg)) {
			sdk_reg_promote(srv);
			if (srv->at_server)
				return;
		} else if (!fyai_remote_adopt(ctx, fyai_ctx_branch(ctx), srv->busy,
					      !srv->busy, &srv->adopt_fd,
					      &srv->adopt_image)) {
			sdk_adopt_swap(srv);
			return;
		}
	}
	srv->channel_lost = true;
	fyai_loop_set_interrupted(ctx->loop, true);
	fyai_loop_set_terminating(ctx->loop, true);
	fyai_ask_settle_all(ctx);
	/* A wait of the model sees the interrupt when it is asked to look. */
	fyai_waiters_kick(ctx);
}

/* Callback reporting whether a turn is currently in flight. */
static bool sdk_working(struct fyai_ctx *ctx, void *data)
{
	const struct sdk_server *srv = data;

	(void)ctx;
	return srv->busy;
}

/*
 * Stage a /background handoff to the project server. The actual channel swap
 * runs in sdk_adopt_finish() after the command response is flushed to the
 * client.
 */
static int sdk_background_request(struct fyai_ctx *ctx, void *data)
{
	struct sdk_server *srv = data;
	int rc;

	fyai_error_check(ctx, srv->adopt_fd < 0 && !srv->release_client &&
			 !srv->promote, err,
			 "background: the session is moving already");
	free(srv->next);
	srv->next = ctx->turn->background_next ?
		    strdup(ctx->turn->background_next) : NULL;
	srv->has_next = ctx->turn->background_next != NULL;
	fyai_error_check(ctx, !srv->has_next || srv->next, err,
			 "background: cannot keep the next session");
	/* Already server-backed: just detach the current client. */
	if (srv->at_server) {
		srv->release_client = true;
		return 0;
	}
	/* Registered worker: promote existing server conn over adopting. */
	if (srv->reg && !srv->reg_lost && !fyrpc_conn_closed(srv->reg)) {
		srv->promote = true;
		return 0;
	}
	rc = fyai_remote_adopt(ctx, fyai_ctx_branch(ctx), srv->busy, !srv->busy,
			       &srv->adopt_fd, &srv->adopt_image);
	fyai_error_check(ctx, !rc, err,
			 "background: the server did not take the session");
	return 0;
err:
	return -1;
}

/* No-op frame handler for a retired client channel awaiting teardown. */
static void sdk_retired_frame(struct fyrpc_conn *conn, fy_generic frame,
			      void *data)
{
	(void)conn;
	(void)frame;
	(void)data;
}

/* Destroy the retired client channel outside frame dispatch. */
static void sdk_retired_free(struct sdk_server *srv)
{
	if (!srv->retired)
		return;
	fyrpc_conn_destroy(srv->retired);
	srv->retired = NULL;
	close(srv->retired_in);
	close(srv->retired_out);
}

/*
 * Notify the client via `backgrounded`, flush the outbound buffer, and switch
 * the primary channel to the server connection (retiring the client channel).
 */
static void sdk_adopt_finish(struct sdk_server *srv)
{
	struct fyai_ctx *ctx = sdk_server_ctx(srv);
	struct fyai_event_loop *el = fyai_ctx_loop(ctx);
	fy_generic frame;

	if (srv->adopt_fd < 0 && !srv->release_client && !srv->promote)
		return;
	frame = fy_mapping(fyai_ctx_transient_gb(ctx), "type", "fyai",
			   "subtype", "backgrounded",
			   "branch", fyai_ctx_branch(ctx),
			   "parked", (_Bool)!srv->busy);
	/* Optional next session target for client exec ("" = new session). */
	if (srv->has_next)
		frame = fy_assoc(fyai_ctx_transient_gb(ctx), frame, "next",
				 srv->next);
	srv->has_next = false;
	sdk_send(srv, frame);
	while (fyrpc_conn_has_output(srv->conn) &&
	       !fyrpc_conn_closed(srv->conn))
		if (fyai_event_loop_step(el, 1000) <= 0)
			break;
	if (srv->release_client) {
		srv->release_client = false;
		return;
	}
	if (srv->promote) {
		srv->promote = false;
		sdk_reg_promote(srv);
		return;
	}
	sdk_adopt_swap(srv);
}

/*
 * Wrap server socket @fd (consumed) in a fyrpc_conn dispatching to
 * sdk_frame(). Stores duplicated fds in *@inp and *@outp; caller closes them
 * after destroying the connection. Returns NULL on error.
 */
static struct fyrpc_conn *sdk_server_conn(struct sdk_server *srv, int fd,
					  bool image, void (*closed)(void *),
					  int *inp, int *outp)
{
	struct fyai_ctx *ctx = sdk_server_ctx(srv);
	struct fyrpc_conn *conn = NULL;
	int in, out, rc;

	in = fcntl(fd, F_DUPFD_CLOEXEC, 10);
	out = fcntl(fd, F_DUPFD_CLOEXEC, 10);
	close(fd);
	fyai_error_check(ctx, in >= 0 && out >= 0, err,
			 "claude-sdk: cannot keep the channel to the server: %s",
			 strerror(errno));
	conn = fyrpc_conn_stdio(fyai_jsonrpc_cfg(ctx), out, in, 0, "claude-sdk", NULL);
	fyai_error_check(ctx, conn, err,
			 "claude-sdk: cannot open the channel to the server");
	if (image)
		(void)fyrpc_conn_set_image(conn);
	fyrpc_conn_on_close(conn, closed, srv);
	rc = fyrpc_conn_frames(conn, sdk_frame, srv);
	fyai_error_check(ctx, !rc, err,
			 "claude-sdk: cannot read the channel to the server");
	*inp = in;
	*outp = out;
	return conn;
err:
	fyrpc_conn_destroy(conn);
	if (in >= 0)
		close(in);
	if (out >= 0)
		close(out);
	return NULL;
}

/* Swap srv->conn to server @conn/@in/@out and defer teardown of old conn. */
static void sdk_channel_swap(struct sdk_server *srv, struct fyrpc_conn *conn,
			     int in, int out)
{
	struct fyrpc_conn *old = srv->conn;

	fyrpc_conn_on_close(old, NULL, NULL);
	(void)fyrpc_conn_frames(old, sdk_retired_frame, srv);
	srv->conn = conn;
	srv->retired = old;
	srv->retired_in = srv->chan_in;
	srv->retired_out = srv->chan_out;
	srv->chan_in = in;
	srv->chan_out = out;
	srv->at_server = true;
}

static void sdk_adopt_swap(struct sdk_server *srv)
{
	struct fyrpc_conn *conn;
	int in = -1, out = -1;

	conn = sdk_server_conn(srv, srv->adopt_fd, srv->adopt_image,
			       sdk_channel_closed, &in, &out);
	srv->adopt_fd = -1;
	if (!conn) {
		srv->failed = true;
		return;
	}
	sdk_channel_swap(srv, conn, in, out);
	/* Force state re-announcement so server learns waiting/busy state. */
	free(srv->reported_branch);
	srv->reported_branch = NULL;
	sdk_report_branch(srv);
}

/*
 * Watch `.fyai/unix` (falling back to `.fyai` if absent) for this project and
 * each ancestor so we detect when a server starts and publishes its socket
 * record (doc/fyai-fleet-sdd.md, section 5.1).
 */
static void sdk_watch_paths(struct sdk_server *srv)
{
	char *root, *parent, *dir;

	root = fyai_discover_project_root();
	while (root) {
		dir = fy_sprintfa("%s/.fyai/unix", root);
		if (fyai_host_dir_watch_add(srv->watch_fd, dir))
			(void)fyai_host_dir_watch_add(srv->watch_fd,
						      fy_sprintfa("%s/.fyai", root));
		parent = fyai_fleet_parent(root);
		free(root);
		root = parent;
	}
}

static enum fyai_event_action sdk_watch_event(const struct fyai_event *ev)
{
	struct sdk_server *srv = ev->userdata;

	fyai_host_dir_watch_drain(srv->watch_fd);
	srv->reg_retry = true;
	return FYAIEA_CONTINUE;
}

/*
 * A host with no directory watch cannot hear a server start: look for one
 * while the worker has no registration, also while a turn is in flight.
 */
static enum fyai_event_action sdk_reg_poll_cb(const struct fyai_event *ev)
{
	struct sdk_server *srv = ev->userdata;

	if (!srv->at_server && !srv->reg)
		sdk_register(srv);
	return FYAIEA_CONTINUE;
}

static void sdk_watch_stop(struct sdk_server *srv)
{
	fyai_event_source_remove(srv->watch_src);
	srv->watch_src = NULL;
	if (srv->watch_fd >= 0)
		close(srv->watch_fd);
	srv->watch_fd = -1;
	fyai_event_source_remove(srv->reg_timer);
	srv->reg_timer = NULL;
	srv->reg_retry = false;
}

/*
 * Start watching socket directories for server startup if supported, else
 * look again on a timer.
 */
static void sdk_watch_start(struct sdk_server *srv)
{
	struct fyai_ctx *ctx = sdk_server_ctx(srv);
	int rc;

	if (srv->watch_fd >= 0 || srv->at_server)
		return;
	srv->watch_fd = fyai_host_dir_watch_open();
	if (srv->watch_fd < 0) {
		if (!srv->reg_timer)
			(void)fyai_event_add_timer(fyai_ctx_loop(ctx),
					SDK_REG_POLL_MS, SDK_REG_POLL_MS,
					sdk_reg_poll_cb, srv, &srv->reg_timer);
		return;
	}
	sdk_watch_paths(srv);
	rc = fyai_event_add_fd(fyai_ctx_loop(ctx), srv->watch_fd, FYAIEV_READ,
			       sdk_watch_event, srv, &srv->watch_src);
	if (rc) {
		fyai_fleet_trace(sdk_server_ctx(srv),
				 "cannot watch for a server");
		sdk_watch_stop(srv);
	}
}

/* Mark lost registration on server EOF without terminating the session. */
static void sdk_reg_closed(void *data)
{
	struct sdk_server *srv = data;

	srv->reg_lost = true;
}

/* Tear down closed registration outside frame dispatch and resume watching. */
static void sdk_reg_free(struct sdk_server *srv)
{
	if (!srv->reg || (!srv->reg_lost && !fyrpc_conn_closed(srv->reg)))
		return;
	/* Project server disconnected: nack pending member events for retry. */
	if (!srv->at_server)
		sdk_conv_lost(srv);
	fyrpc_conn_destroy(srv->reg);
	srv->reg = NULL;
	close(srv->reg_in);
	close(srv->reg_out);
	srv->reg_lost = false;
	srv->snapshot_route = SDK_ROUTE_BOTH;
	sdk_watch_start(srv);
}

/*
 * Reach the event source @name of the root session as a conversation member
 * does: a tunnel server whose requests the project server relays to the root.
 * A server that exists already is kept.
 */
static void sdk_source_tunnel(struct sdk_server *srv, const char *name)
{
	struct fyai_ctx *ctx = sdk_server_ctx(srv);
	struct fyrpc_conn *conn;
	struct sdk_tunnel *t;

	if (fyai_mcp_has_server(ctx->mcp, name) ||
	    fyai_setup_transient_builder(ctx))
		return;
	t = calloc(1, sizeof(*t));
	if (!t)
		goto out;
	t->srv = srv;
	t->name = fyai_ctx_keep_str(ctx, name);
	t->uplink = true;
	if (!t->name || fyai_mcp_add_tunnel(ctx->mcp, name, sdk_mcp_send, t,
					    &conn)) {
		fyai_warning(ctx, "claude-sdk: cannot reach the source '%s'",
			     name);
		free(t);
		goto out;
	}
	t->conn = conn;
	t->next = srv->tunnels;
	srv->tunnels = t;
out:
	fyai_cleanup_transient_builder(ctx);
}

/* Reach the sources named in @names, separated by spaces. */
static void sdk_source_tunnels(struct sdk_server *srv, const char *names)
{
	char *copy = strdup(names), *save, *name;

	if (!copy)
		return;
	for (name = strtok_r(copy, " ", &save); name;
	     name = strtok_r(NULL, " ", &save))
		sdk_source_tunnel(srv, name);
	free(copy);
}

/*
 * Register a client-driven worker with the project or nearest ancestor server
 * so it is visible in the fleet and watchable. Starts a directory watch if no
 * server is running; registration refusal is non-fatal and traced.
 */
static void sdk_register(struct sdk_server *srv)
{
	struct fyai_ctx *ctx = sdk_server_ctx(srv);
	struct fyrpc_conn *conn;
	bool image = false;
	int fd = -1, in, out, rc;
	char *why, *sources = NULL;

	if (!srv->remote_worker || srv->at_server)
		return;
	/* Skip registration when branch_on_conflict=fork: branch may change. */
	if (!strcmp(ctx->cfg->branch_on_conflict, "fork"))
		return;
	rc = fyai_remote_register(ctx, fyai_ctx_branch(ctx), srv->busy, &fd, &image,
				  &sources);
	if (!rc) {
		conn = sdk_server_conn(srv, fd, image, sdk_reg_closed, &in, &out);
		rc = conn ? 0 : -1;
	}
	if (rc > 0) {
		sdk_watch_start(srv);
		return;
	}
	/* Non-fatal refusal (e.g., another worker already owns this branch). */
	if (rc < 0) {
		why = fyai_diag_string(fyai_ctx_diag(ctx));
		fyai_diag_reset(fyai_ctx_diag(ctx));
		fyai_fleet_trace(sdk_server_ctx(srv), "not registered: %s",
				 why && *why ? why : "the registration failed");
		free(why);
		free(sources);
		return;
	}
	sdk_watch_stop(srv);
	srv->reg = conn;
	srv->reg_in = in;
	srv->reg_out = out;
	free(srv->reported_branch);
	srv->reported_branch = NULL;
	sdk_report_branch(srv);
	if (sources && *sources)
		sdk_source_tunnels(srv, sources);
	free(sources);
}

/*
 * Promote the registration connection to the primary server channel when the
 * driving client detaches (/background or hangup).
 */
static void sdk_reg_promote(struct sdk_server *srv)
{
	struct fyai_ctx *ctx = sdk_server_ctx(srv);
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	struct fyrpc_conn *conn = srv->reg;
	fy_generic frame, question;
	int rc;

	frame = fy_mapping(gb, "type", "fyai_worker", "branch", fyai_ctx_branch(ctx),
		"waiting", srv->reported_waiting, "busy", srv->busy,
		"driven", false, "keep", (_Bool)!srv->busy);
	/* The server keeps the question that the frame names, or none. */
	question = srv->reported_waiting ? sdk_question(srv, gb) : fy_invalid;
	if (fy_is_valid(question))
		frame = fy_assoc(gb, frame, "question", question);
	rc = fyrpc_conn_send_frame(conn, frame);
	if (rc) {
		fyai_warning(ctx, "fleet: the server did not take the session");
		srv->reg_lost = true;
		return;
	}
	srv->reg = NULL;
	sdk_channel_swap(srv, conn, srv->reg_in, srv->reg_out);
	fyrpc_conn_on_close(conn, sdk_channel_closed, srv);
	srv->snapshot_route = SDK_ROUTE_BOTH;
}

/* Open the channel of the session and the observers of the turns. */
static int sdk_cmd_channel(struct sdk_server *srv)
{
	struct fyai_ctx *ctx = sdk_server_ctx(srv);
	int chan_out, chan_in, devnull;
	int rc;

	rc = -1;
	/*
	 * The channel of a worker is a private descriptor: a stray write to
	 * standard output goes nowhere, and cannot break the framing of an
	 * image, and nothing else reads the channel from standard input.
	 */
	chan_out = STDOUT_FILENO;
	chan_in = STDIN_FILENO;
	if (srv->remote_worker) {
		chan_out = fcntl(STDOUT_FILENO, F_DUPFD_CLOEXEC, 10);
		chan_in = fcntl(STDIN_FILENO, F_DUPFD_CLOEXEC, 10);
		devnull = open("/dev/null", O_RDWR | O_CLOEXEC);
		fyai_error_check(ctx, chan_out >= 0 && chan_in >= 0 && devnull >= 0,
				 out, "claude-sdk: cannot keep the channel: %s",
				 strerror(errno));
		rc = dup2(devnull, STDOUT_FILENO) < 0 ||
		     dup2(devnull, STDIN_FILENO) < 0;
		close(devnull);
		fyai_error_check(ctx, !rc, out,
				 "claude-sdk: cannot free the standard descriptors");
		rc = -1;
		srv->chan_in = chan_in;
		srv->chan_out = chan_out;
	}
	srv->conn = fyrpc_conn_stdio(fyai_jsonrpc_cfg(ctx), chan_out, chan_in, 0,
				      "claude-sdk", NULL);
	fyai_error_check(ctx, srv->conn, out,
			 "claude-sdk: cannot open standard input and output");
	/* The server of a remote session speaks images to its worker. */
	if (srv->remote_worker) {
		(void)fyrpc_conn_set_image(srv->conn);
		fyrpc_conn_on_close(srv->conn, sdk_channel_closed, srv);
		ctx->turn->background = sdk_background_request;
		ctx->turn->background_data = srv;
		ctx->turn->working = sdk_working;
	}
	rc = fyrpc_conn_frames(srv->conn, sdk_frame, srv);
	fyai_error_check(ctx, !rc, out,
			 "claude-sdk: cannot read standard input");
	ctx->turn->observe = sdk_observe;
	ctx->turn->observe_data = srv;
	ctx->turn->agent_observe = sdk_agent_observe;
	ctx->turn->agent_observe_data = srv;
	return 0;
out:
	return -1;
}

/* Start the MCP servers, limit the tools and take the schema and the budget. */
static int sdk_cmd_tools(struct fyai_cmd_call *call, struct sdk_server *srv)
{
	struct fyai_ctx *ctx = sdk_server_ctx(srv);
	fy_generic allowed, names, tool;
	const char *text;
	double budget;
	int rc;

	/*
	 * Start configured MCP servers after installing the conversation sink
	 * and opening the server uplink so early conversation events route to
	 * their member branches instead of waking this worker locally.
	 */
	if (ctx->cfg->mcp_deferred && ctx->cfg->mcp_enabled) {
		rc = fyai_setup_transient_builder(ctx);
		if (!rc)
			rc = fyai_mcp_refresh(ctx->mcp);
		if (!rc)
			rc = fyai_request_state_apply(ctx);
		fyai_cleanup_transient_builder(ctx);
		fyai_error_check(ctx, !rc, out,
				 "claude-sdk: could not initialize MCP servers");
	}
	/* The servers of the SDK answer through the connection, which reads. */
	text = fyai_cmd_arg_str(call, "mcp_config");
	if (text) {
		rc = fyai_setup_transient_builder(ctx);
		fyai_error_check(ctx, !rc, out,
				 "claude-sdk: cannot prepare the MCP servers");
		rc = sdk_mcp_start(srv, text);
		fyai_cleanup_transient_builder(ctx);
		if (rc)		/* sdk_mcp_start() says why */
			goto out;
	}
	names = fy_seq_empty;
	fy_foreach(tool, fyai_mcp_tools(ctx->mcp))
		names = fy_append(ctx->cfg->gb, names,
			fy_get(fy_get(tool, "function", fy_invalid), "name", ""));
	allowed = sdk_tools_allowed(ctx->cfg->gb,
				    fyai_cmd_arg_str(call, "tools"),
				    fyai_cmd_arg_str(call, "disallowed_tools"),
				    names);
	if (fy_is_sequence(allowed) && !fy_empty(allowed)) {
		/* The tools of a request were made at setup: make them again. */
		ctx->toolspec->allow = fy_gb_internalize(ctx->cfg->gb, allowed);
		rc = fyai_setup_transient_builder(ctx);
		if (!rc) {
			ctx->toolspec->spec = fy_invalid;
			rc = fyai_request_state_apply(ctx);
		}
		fyai_cleanup_transient_builder(ctx);
		fyai_error_check(ctx, !rc, out,
				 "claude-sdk: cannot limit the tools");
	}

	/* The structured_output tool takes the schema of the answer. */
	text = fyai_cmd_arg_str(call, "json_schema");
	if (text) {
		ctx->turn->output_schema = fyut_parse_json_string(ctx->cfg->gb, text);
		rc = fyai_setup_transient_builder(ctx);
		if (!rc) {
			ctx->toolspec->spec = fy_invalid;
			rc = fyai_request_state_apply(ctx);
		}
		fyai_cleanup_transient_builder(ctx);
		fyai_error_check(ctx, !rc && fy_is_mapping(ctx->turn->output_schema),
				 out, "claude-sdk: cannot ask for the structured "
				 "output");
	}
	/* The budget is of the whole invocation, as of a query of the SDK. */
	budget = fy_get(call->args, "max_budget_usd", 0.0);
	if (budget > 0)
		ctx->turn->cost_limit = ctx->usage->cost + budget;
	if (fyai_cmd_arg_bool(call, "include_partial_messages")) {
		srv->partial = true;
		ctx->turn->text_observe = sdk_text;
		ctx->turn->text_observe_data = srv;
	}
	return 0;
out:
	return -1;
}

/* How often an idle worker looks whether its branch moved. */
#define SDK_FOLLOW_MS	500

/* An idle worker takes what another invocation stored on its branch. */
static enum fyai_event_action sdk_follow_cb(const struct fyai_event *ev)
{
	struct sdk_server *srv = ev->userdata;
	struct fyai_ctx *ctx = sdk_server_ctx(srv);

	/* A turn, a waiting input or a command owns the state. */
	if (srv->busy || srv->head || ctx->screen->cmd_call ||
	    fyai_session_working(ctx))
		return FYAIEA_CONTINUE;
	/*
	 * What came meanwhile shows now, not with the next command: the
	 * warning of a server that started or a source that went down.
	 */
	(void)fyai_session_follow(ctx);
	fyai_ui_diag_drain(ctx, "error");
	return FYAIEA_CONTINUE;
}

/* Serve the inputs of the client until the channel closes. */
static int sdk_cmd_serve(struct sdk_server *srv)
{
	struct fyai_ctx *ctx = sdk_server_ctx(srv);
	struct fyai_event_loop *el = fyai_ctx_loop(ctx);
	struct sdk_input *in;
	int rc;

	/*
	 * A session that starts again on a new view is a new worker on the
	 * channel of the old one. The client has to initialize it again.
	 */
	if (getenv("FYAI_SESSION_RESTART")) {
		unsetenv("FYAI_SESSION_RESTART");
		sdk_send(srv, fy_mapping("type", "fyai", "subtype", "restarted"));
	}
	sdk_register(srv);
	if (srv->remote_worker)
		fyai_fleet_watch_restore(ctx);
	/* Without a timer the worker follows when a turn starts. */
	if (srv->remote_worker)
		(void)fyai_event_add_timer(el, SDK_FOLLOW_MS, SDK_FOLLOW_MS,
					   sdk_follow_cb, srv,
					   &srv->follow_timer);
	if (srv->remote_worker && fyai_pending_restore(ctx))
		fyai_warning(ctx, "durable: the pending work was not restored");
	/* SIGTERM ends client-driven sessions (used by `session kill`). */
	while (!srv->failed && !srv->session_failed && !srv->channel_lost &&
	       !ctx->screen->quit && !fyai_loop_terminating(ctx->loop) &&
	       !ctx->cfg->reload_branch) {
		/* An edit that the user finished in a tile applies between
		 * turns, as it does in a local session. */
		if (ctx->screen->config_edit &&
		    fyai_interactive_config_edit_step(ctx))
			srv->session_failed = true;
		if (ctx->screen->catalog_update &&
		    fyai_catalog_update_done(ctx->screen->catalog_update)) {
			/* Its result is an entry of the log of the client. */
			fyai_ui_pane_begin(ctx);
			fyai_interactive_catalog_update_step(ctx);
			fyai_ui_pane_end(ctx, "catalog", false, true);
		}
		/* An async command holds the inputs behind it. */
		if (ctx->screen->cmd_call) {
			/*
			 * The entry of the log names the command, as the entry
			 * of a command that ends at once does: the client
			 * stores the output that it drew with the command.
			 */
			fyai_uilog_request(ctx, srv->command_id);
			rc = fyai_cmd_session_step(ctx);
			fyai_uilog_request(ctx, NULL);
			if (rc) {
				sdk_respond(srv, fy_value(fyai_ctx_transient_gb(
					ctx), srv->command_id), fy_invalid, NULL);
				free(srv->command_id);
				srv->command_id = NULL;
				continue;
			}
			if (fyrpc_conn_closed(srv->conn))
				break;
			rc = fyai_event_loop_step(el, -1);
			fyai_error_check(ctx, rc >= 0, out,
					 "claude-sdk: the event loop stopped");
			continue;
		}
		sdk_retired_free(srv);
		sdk_reg_free(srv);
		sdk_conv_calls_reap(srv, false);
		fyai_fleet_watch_reap(ctx);
		/* Retry server registration between turns on dir-watch. */
		if (srv->reg_retry) {
			srv->reg_retry = false;
			sdk_watch_paths(srv);
			sdk_register(srv);
		}
		if (srv->head) {
			in = srv->head;
			srv->head = in->next;
			if (!srv->head)
				srv->tail = &srv->head;
			if (in->queued)
				fyai_session_queued_set(ctx,
							++srv->queued_taken);
			if (in->resume) {
				sdk_turn(srv, in);
			} else if (in->command_id && fyai_skill_user_line(ctx, in->text)) {
				/* A skill that the user runs is a turn. */
				sdk_respond(srv, fy_value(
					fyai_ctx_transient_gb(ctx),
					in->command_id), fy_invalid, NULL);
				sdk_turn(srv, in);
			} else if (in->command_id)
				sdk_model_command_run(srv, in);
			else if (sdk_is_clear(in->text))
				sdk_clear(srv);
			else
				sdk_turn(srv, in);
			free(in->command_id);
			free(in->text);
			fyai_event_input_clear(&in->ev);
			sdk_images_free(in->images);
			free(in->origin_json);
			free(in);
			continue;
		}
		if (fyrpc_conn_closed(srv->conn))
			break;
		/* A worker takes an event that arrives between turns, as a
		 * local session does: the report of a background agent. */
		in = srv->remote_worker && fyai_event_queued(ctx->waitq) ?
		     calloc(1, sizeof(*in)) : NULL;
		if (in && fyai_inbox_take(ctx, &in->ev)) {
			in->event = true;
			in->text = strdup(in->ev.text);
			in->next = srv->head;
			srv->head = in;
			if (!in->next)
				srv->tail = &in->next;
			continue;
		}
		free(in);
		rc = fyai_event_loop_step(el, -1);
		fyai_error_check(ctx, rc >= 0, out,
				 "claude-sdk: the event loop stopped");
	}
	while (fyrpc_conn_has_output(srv->conn))
		if (fyai_event_loop_step(el, 1000) <= 0)
			break;
	/* The replacement worker uses the channel as standard I/O. */
	if (ctx->cfg->reload_branch && srv->remote_worker &&
	    (dup2(srv->chan_in, STDIN_FILENO) < 0 ||
	     dup2(srv->chan_out, STDOUT_FILENO) < 0)) {
		fyai_error(ctx, "claude-sdk: cannot keep the channel for the restart: %s",
			   strerror(errno));
		ctx->cfg->reload_branch = NULL;
		srv->failed = true;
	}
	ctx->cfg->exit_status = srv->session_failed ? FYAI_WORKER_EXIT_SESSION :
				fyai_loop_terminating(ctx->loop) && !srv->channel_lost ?
				FYAI_WORKER_EXIT_ENDED :
				srv->last_error || srv->failed ? 1 : 0;
	rc = 0;
out:
	fyai_event_source_remove(srv->follow_timer);
	srv->follow_timer = NULL;
	return rc ? -1 : 0;
}

/* Release what the session took: the observers, the queues and the channel. */
static void sdk_cmd_cleanup(struct fyai_ctx *ctx, struct sdk_server *srv)
{
	struct sdk_input *in;
	struct sdk_pending *p;
	struct sdk_decision *d;
	struct sdk_tunnel *t;
	struct sdk_source *src;

	sdk_retired_free(srv);
	if (ctx->screen->config_edit) {
		fyai_config_edit_cancel(ctx->screen->config_edit);
		fyai_config_edit_destroy(ctx->screen->config_edit);
		ctx->screen->config_edit = NULL;
	}
	ctx->turn->observe = NULL;
	ctx->turn->observe_data = NULL;
	ctx->turn->agent_observe = NULL;
	ctx->turn->agent_observe_data = NULL;
	ctx->turn->text_observe = NULL;
	ctx->turn->text_observe_data = NULL;
	ctx->turn->cost_limit = 0;
	ctx->turn->gate = NULL;
	ctx->turn->gate_data = NULL;
	/* The servers of the SDK reach it through this frame: stop them first. */
	if (srv->tunnels || srv->sources)
		fyai_mcp_cleanup(ctx->mcp);
	for (t = srv->tunnels; t; t = t->next)
		t->conn = NULL;
	fyai_cmd_session_cancel(ctx);
	free(srv->command_id);
	sdk_record_free(srv);
	while ((in = srv->head)) {
		srv->head = in->next;
		free(in->command_id);
		free(in->text);
		sdk_images_free(in->images);
		free(in->origin_json);
		free(in);
	}
	while ((p = srv->pending)) {
		srv->pending = p->next;
		sdk_pending_free(p);
	}
	fyai_uistream_stop(&srv->stream);
	fyai_agents_ui_stop(ctx);
	free(srv->next);
	free(srv->reported_branch);
	free(srv->session_id);
	while ((d = srv->decisions)) {
		srv->decisions = d->next;
		sdk_decision_free(d);
	}
	while ((t = srv->tunnels)) {
		srv->tunnels = t->next;
		free(t);
	}
	while ((src = srv->sources)) {
		srv->sources = src->next;
		free(src->name);
		free(src);
	}
	sdk_conv_free(srv);
	fyai_agents_source_release(&srv->agents_src);
	if (sdk_server_ctx(srv) &&
	    sdk_server_ctx(srv)->agents_src == &srv->agents_src)
		sdk_server_ctx(srv)->agents_src = NULL;
	sdk_hooks_free(srv);
	sdk_rules_free(&srv->allow);
	sdk_rules_free(&srv->deny);
	free(srv->init_id);
	free(srv->result_text);
	srv->at_server = true;		/* suppress watch restart in reg_free */
	if (srv->reg) {
		srv->reg_lost = true;
		sdk_reg_free(srv);
	}
	sdk_watch_stop(srv);
	fyrpc_conn_destroy(srv->conn);
}

int fyai_cmd_claude_sdk(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	struct sdk_server srv;
	int rc;

	(void)result;
	memset(&srv, 0, sizeof(srv));
	srv.adopt_fd = -1;
	srv.watch_fd = -1;
	rc = sdk_cmd_setup(call, &srv) || sdk_cmd_channel(&srv) ||
	     sdk_cmd_tools(call, &srv) || sdk_cmd_serve(&srv);
	sdk_cmd_cleanup(ctx, &srv);
	return rc ? -1 : 0;
}
