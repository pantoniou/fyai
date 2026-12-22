/*
 * fyai_mcp_skills.h - skills of MCP servers
 *
 * The host side of the extension io.modelcontextprotocol/skills. The client
 * (fyai_mcp.c) lists the entries of each server; this module checks them,
 * names them SERVER:NAME, asks the person to approve them, reads and
 * verifies their files, and imports one into the branch.
 * doc/mcp-skills-plan.md.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_MCP_SKILLS_H
#define FYAI_MCP_SKILLS_H

#include <stdbool.h>
#include <stddef.h>

#include "fyai.h"

struct fyai_mcp;
struct fyai_mcp_skill_op;

/* The limits of one skill that the extension fixes. */
#define MCP_SKILL_RESOURCES_MAX	512
#define MCP_SKILL_BYTES_MAX	(16 * 1024 * 1024)

typedef void (*fyai_mcp_skill_done_fn)(void *userdata);

/* Whether @name has the form SERVER:NAME of a skill of a server. */
bool fyai_mcp_skill_name(const char *name);

/*
 * Keep the entries of @skills, the member of one page of skills/list of
 * @server, that are well formed; append them to @list, built in @gb. A
 * refused entry gives a warning.
 */
fy_generic fyai_mcp_skills_collect(struct fyai_ctx *ctx,
				   struct fy_generic_builder *gb,
				   const char *server, fy_generic list,
				   fy_generic skills);

/*
 * The skills of the connected servers as a sequence, built in @gb, of
 * {name, server, uri, frontmatter, resources, approval, enabled, dynamic,
 * directory_read}. `frontmatter` is what applies: that of the server with the
 * settings of the user over it.
 */
fy_generic fyai_mcp_skill_catalog(struct fyai_ctx *ctx,
				  struct fy_generic_builder *gb);

/* The entry of @name in the catalog, or fy_invalid. */
fy_generic fyai_mcp_skill_find(struct fyai_ctx *ctx,
			       struct fy_generic_builder *gb, const char *name);

/*
 * Whether the skill of @entry can load with no question: an override of the
 * user, or an approval of the branch or of this invocation for this set of
 * files.
 */
bool fyai_mcp_skill_approved(struct fyai_ctx *ctx, fy_generic entry);

/*
 * Whether @entry was approved while the calls of the current response run.
 * A call is made an agent call, or not, one time for a response, so such an
 * approval lets the skill fork from the next request.
 */
bool fyai_mcp_skill_held(struct fyai_ctx *ctx, fy_generic entry);

/* A new request to the model: the approvals of the last response apply. */
void fyai_mcp_skills_round(struct fyai_ctx *ctx);

/*
 * Load skill @name with @args, or with @file read one of its files (a path
 * that ends in "/" lists a directory). The work can need the person and the
 * server: @done runs when it ends, unless it ended in this call, which
 * fyai_mcp_skill_op_done() says. NULL on allocation failure.
 */
struct fyai_mcp_skill_op *
fyai_mcp_skill_start(struct fyai_ctx *ctx, const char *name, const char *args,
		     const char *file, fyai_mcp_skill_done_fn done,
		     void *userdata);

/*
 * Whether an mcp_resource read with @args needs the person: a skill of
 * another server is in the context.
 */
bool fyai_mcp_skill_gates_resource(struct fyai_ctx *ctx, fy_generic args);

/* Ask for the read of @args, and when the person agrees, do it. */
struct fyai_mcp_skill_op *
fyai_mcp_skill_resource_start(struct fyai_ctx *ctx, fy_generic args,
			      fyai_mcp_skill_done_fn done, void *userdata);

bool fyai_mcp_skill_op_done(const struct fyai_mcp_skill_op *op);
/* The result of a finished @op, borrowed until the destroy. */
fy_generic fyai_mcp_skill_op_result(const struct fyai_mcp_skill_op *op,
				    bool *okp);
void fyai_mcp_skill_op_destroy(struct fyai_mcp_skill_op *op);

/* Run a load on the loop until it ends; the result is built in @gb. */
fy_generic fyai_mcp_skill_run(struct fyai_ctx *ctx,
			      struct fy_generic_builder *gb, const char *name,
			      const char *args, const char *file, bool *okp);

/*
 * Store skill @name as a skill of the branch, under its short name. Sets
 * *@namesp to the imported names, built in @gb. 0, or -1 with a diagnostic.
 */
int fyai_mcp_skill_import(struct fyai_ctx *ctx, struct fy_generic_builder *gb,
			  const char *name, bool force, fy_generic *namesp);

/* Forget the approvals and loads of this invocation. */
void fyai_mcp_skills_release(struct fyai_ctx *ctx);

#endif
