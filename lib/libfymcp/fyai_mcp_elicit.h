/*
 * fyai_mcp_elicit.h - form elicitation of MCP servers
 *
 * A server asks the user for a flat form (a requestedSchema). This module
 * turns the form into the questions of ask_user, and the answers back into
 * the content of the elicitation result. It does not talk to the user.
 * doc/mcp-modern-plan.md, section 5.3.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_MCP_ELICIT_H
#define FYAI_MCP_ELICIT_H

#include <stddef.h>

#include <libfyaml.h>
#include <libfyaml/libfyaml-generic.h>

#include "fyai_ask_types.h"

/*
 * Make the normalized questions of @schema, one for each property. The first
 * question carries the text of @server and @message. Returns fy_invalid and
 * writes the cause in @why for a form that fyai cannot show: more than
 * FYAI_ASK_FORM_MAX properties, or a property that is not a primitive.
 */
fy_generic fymcp_elicit_questions(struct fy_generic_builder *gb,
				  const char *server, const char *message,
				  fy_generic schema, char *why, size_t why_size);

/*
 * Make the result of elicitation/create from the @n replies to the questions
 * of fymcp_elicit_questions(). Returns a mapping {action, content?}. A value
 * that does not fit its type, or a missing required property, gives
 * {action: "decline"} and the cause in @why.
 */
fy_generic fymcp_elicit_result(struct fy_generic_builder *gb, fy_generic schema,
			       const struct fyai_ask_reply *replies, size_t n,
			       char *why, size_t why_size);

#endif
