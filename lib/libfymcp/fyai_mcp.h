/*
 * fyai_mcp.h - the MCP client
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_MCP_H
#define FYAI_MCP_H

#include <stdbool.h>
#include <stddef.h>

#include <libfyaml.h>
#include <libfyaml/libfyaml-generic.h>

#include "fyai_mcp_state.h"
#include <libfyaml/libfyaml-util.h>

struct fyrpc_conn;
struct fyai_mcp_call_request;

/*
 * A result with images is a sequence of parts {type, ...}; the host makes the
 * image parts, and the client makes the text parts, of this type.
 */
#define FYAI_MCP_PART_TEXT	"text"

typedef void (*fyai_mcp_call_complete_fn)(
		struct fyai_mcp_call_request *request, void *userdata);

int fyai_mcp_refresh(struct fyai_mcp *mc)
	FY_EXPORT;
/* Return true if MCP server @name is registered as an event source. */
/* True if a server named @name is configured, running or not. */
bool fyai_mcp_has_server(struct fyai_mcp *mc, const char *name)
	FY_EXPORT;
bool fyai_mcp_is_source(struct fyai_mcp *mc, const char *name)
	FY_EXPORT;
/*
 * Inject a synthetic event of @kind with @data into MCP source @name, using
 * @id or generating one (returned in *@idp). Validates and routes the event
 * locally without notifying the server. Returns 0, or -1 with a diagnostic
 * if the source is inactive or rejects the event.
 */
int fyai_mcp_event_inject(struct fyai_mcp *mc, const char *name,
			  const char *kind, const char *id, fy_generic data,
			  const char **idp)
	FY_EXPORT;
/* Return true if any MCP server in @mc acts as an event source. */
bool fyai_mcp_has_sources(const struct fyai_mcp *mc)
	FY_EXPORT;
/* Build a malloc'd --mcp-config JSON string exposing event sources to workers. */
char *fyai_mcp_source_config(const struct fyai_mcp *mc)
	FY_EXPORT;
/* Return the MCP tool list for server @name, allocated in @gb. */
fy_generic fyai_mcp_server_tools(struct fyai_mcp *mc,
				 struct fy_generic_builder *gb, const char *name)
	FY_EXPORT;
/* Fire concurrent server startup without waiting; observe fyai_mcp_settled()
 * then call fyai_mcp_publish_tools(). fyai_mcp_refresh() is the sync wrapper. */
int fyai_mcp_start(struct fyai_mcp *mc)
	FY_EXPORT;
bool fyai_mcp_settled(struct fyai_mcp *mc)
	FY_EXPORT;
/*
 * Start server @name of @config for this invocation, beside the servers of
 * the configuration. Its tools are published as theirs are.
 */
int fyai_mcp_add(struct fyai_mcp *mc, const char *name, fy_generic config)
	FY_EXPORT;
/*
 * Start server @name whose frames the caller carries: @send takes each
 * frame, and the caller gives each frame of the server to
 * fyrpc_conn_tunnel_receive() on *@connp. The connection lives until MCP
 * stops.
 */
int fyai_mcp_add_tunnel(struct fyai_mcp *mc, const char *name,
			int (*send)(void *userdata, fy_generic frame),
			void *userdata, struct fyrpc_conn **connp)
	FY_EXPORT;
/*
 * Register an externally attached event source (doc/event-attach-sdd.md).
 * Fails with a reason in *@whyp if @name is already claimed. Outbound frames
 * use @send; call fyai_mcp_attach_begin() to start the handshake and feed
 * inbound frames via fyai_mcp_attach_receive().
 */
int fyai_mcp_attach(struct fyai_mcp *mc, const char *name,
		    int (*send)(void *userdata, fy_generic frame),
		    void (*lost)(void *userdata), void *userdata,
		    const char **whyp)
	FY_EXPORT;
/* Return a malloc'd copy of the persisted cursor for source @name, or NULL. */
char *fyai_mcp_attach_cursor(struct fyai_mcp *mc, const char *name)
	FY_EXPORT;
void fyai_mcp_attach_begin(struct fyai_mcp *mc, const char *name)
	FY_EXPORT;
void fyai_mcp_attach_receive(struct fyai_mcp *mc, const char *name,
			     fy_generic frame)
	FY_EXPORT;
void fyai_mcp_detach(struct fyai_mcp *mc, const char *name)
	FY_EXPORT;
/* True when MCP is on: by the configuration, or by an added server. */
bool fyai_mcp_enabled(const struct fyai_mcp *mc)
	FY_EXPORT;
void fyai_mcp_publish_tools(struct fyai_mcp *mc)
	FY_EXPORT;
/* Whether a server that is ready has resources. */
bool fyai_mcp_has_resources(struct fyai_mcp *mc)
	FY_EXPORT;
/* Send the schema of @name, of a large catalogue, in later requests. */
void fyai_mcp_tool_activate(struct fyai_mcp *mc, const char *name)
	FY_EXPORT;
bool fyai_mcp_server_name_valid(const char *name)
	FY_EXPORT;
/* Hold the scope of the exchange while the source @name lives. */
void fyai_mcp_source_hold(struct fyai_mcp *mc, const char *name)
	FY_EXPORT;
/*
 * The tools of the live servers (of @server only when not NULL) as rows:
 * server, tool, title, hints and the first line of the description. The
 * hints are "!" for destructiveHint without readOnlyHint, "ro", "idem" and
 * "open"; they do not change what the model may call.
 */
fy_generic fyai_mcp_tools_data(struct fyai_mcp *mc,
			       struct fy_generic_builder *gb,
			       const char *server)
	FY_EXPORT;

/*
 * The live MCP connections: server, state, transport, auth, tools, expiry,
 * endpoint, and last error, in @gb. An empty sequence with none.
 */
fy_generic fyai_mcp_status_data(struct fyai_mcp *mc,
				struct fy_generic_builder *gb)
	FY_EXPORT;
/*
 * The event sources, the servers configured with events: name, state
 * (starting, up, down, failed, no-events), credits, the counts of received,
 * delivered, rejected and resent events, the number of kinds, and the last
 * event as one line.
 */
fy_generic fyai_mcp_sources_rows(struct fyai_mcp *mc,
				 struct fy_generic_builder *gb)
	FY_EXPORT;
/* Whether @name is a server configured with events. */
bool fyai_mcp_source_known(struct fyai_mcp *mc, const char *name)
	FY_EXPORT;
/* Whether the source @name starts or is up, so it can still send an event. */
bool fyai_mcp_source_up(struct fyai_mcp *mc, const char *name)
	FY_EXPORT;
/*
 * Stop the source @name that the model started: false when there is no
 * such source, with the reason in *@whyp when it is one that cancel does
 * not stop (a configured source).
 */
bool fyai_mcp_source_stop(struct fyai_mcp *mc, const char *name,
			  const char **whyp)
	FY_EXPORT;
/*
 * The lines of the live panel for the MCP servers: {title, mark, last,
 * quiet}, mark one of running, ok, failed. A server that starts or is down
 * always has one; a source that is up has one, quiet, when @sources. The
 * client puts them in the panels store of the UI model as "mcp".
 */
fy_generic fyai_mcp_live_rows(struct fyai_mcp *mc,
			      struct fy_generic_builder *gb, bool sources)
	FY_EXPORT;
int fyai_mcp_login(struct fyai_mcp *mc, const char *name)
	FY_EXPORT;
int fyai_mcp_logout(struct fyai_mcp *mc, const char *name)
	FY_EXPORT;
fy_generic fyai_mcp_tools(struct fyai_mcp *mc)
	FY_EXPORT;
bool fyai_mcp_deferred(struct fyai_mcp *mc)
	FY_EXPORT;
bool fyai_mcp_tool_active(struct fyai_mcp *mc, const char *name)
	FY_EXPORT;
bool fyai_mcp_tool_name(const char *name)
	FY_EXPORT;
struct fyai_mcp_call_request *
fyai_mcp_call_submit(struct fyai_mcp *mc, const char *name,
		     fy_generic args, fyai_mcp_call_complete_fn complete,
		     void *userdata)
	FY_EXPORT;
/*
 * A request of the skills extension to @server, answered with the result as
 * it is, at most @max bytes of JSON. @method must be a string that stays.
 */
struct fyai_mcp_call_request *
fyai_mcp_request_submit(struct fyai_mcp *mc, const char *server,
			const char *method, fy_generic params, size_t max,
			fyai_mcp_call_complete_fn complete, void *userdata)
	FY_EXPORT;
/*
 * {server, config, directory_read, entries} of each ready server that has
 * skills, built in @gb.
 */
fy_generic fyai_mcp_skill_servers(struct fyai_mcp *mc,
				  struct fy_generic_builder *gb)
	FY_EXPORT;
struct fyai_mcp_call_request *
fyai_mcp_resource_submit(struct fyai_mcp *mc, fy_generic args,
			 fyai_mcp_call_complete_fn complete, void *userdata)
	FY_EXPORT;
void fyai_mcp_call_cancel(struct fyai_mcp_call_request *request)
	FY_EXPORT;
bool fyai_mcp_call_done(const struct fyai_mcp_call_request *request)
	FY_EXPORT;
fy_generic fyai_mcp_call_collect(struct fyai_mcp_call_request *request,
				 bool *okp)
	FY_EXPORT;
void fyai_mcp_call_destroy(struct fyai_mcp_call_request *request)
	FY_EXPORT;
void fyai_mcp_cleanup(struct fyai_mcp *mc)
	FY_EXPORT;
int fyai_mcp_stop(struct fyai_mcp *mc)
	FY_EXPORT;
bool fyai_mcp_stop_done(const struct fyai_mcp *mc)
	FY_EXPORT;
void fyai_mcp_stop_finish(struct fyai_mcp *mc)
	FY_EXPORT;

#endif
