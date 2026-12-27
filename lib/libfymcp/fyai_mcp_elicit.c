/*
 * fyai_mcp_elicit.c - form elicitation of MCP servers
 *
 * SPDX-License-Identifier: MIT
 */

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "fyai_mcp_elicit.h"
#include "fyai_schema.h"
#include "fyai_utf8.h"

#define ELICIT_OPT_UNSET	"unset"
#define ELICIT_OPT_DEFAULT	"default"
#define ELICIT_OPT_CANCEL	"cancel"

/* The type of a property: a primitive name, or NULL when none is given. */
static const char *elicit_type(fy_generic prop)
{
	return fy_get(prop, "type", (const char *)NULL);
}

/*
 * A header of at most FYAI_ASK_HEADER_MAX characters, made of the key. NULL
 * when there is no memory.
 */
static const char *elicit_header(struct fy_generic_builder *gb, const char *key)
{
	size_t len = fyai_utf8_prefix(key, FYAI_ASK_HEADER_MAX);

	if (!key[len])
		return key;
	return fy_gb_intern_string(gb, fy_sprintfa("%.*s", (int)len, key));
}

/* The options of a choice property: its enum, or oneOf with titles. */
static fy_generic elicit_choices(struct fy_generic_builder *gb, fy_generic prop)
{
	fy_generic list, item, out = fy_sequence(gb), v, t;
	const char *value, *title;

	list = fy_get(prop, "enum", fy_invalid);
	if (fy_is_sequence(list)) {
		fy_foreach(item, list) {
			if (!fy_is_string(item))
				return fy_invalid;
			value = fy_castp(&item, "");
			out = fy_append(gb, out, fy_mapping(gb, "id", value,
							    "label", value));
		}
		return out;
	}
	list = fy_get(prop, "oneOf", fy_invalid);
	if (!fy_is_sequence(list))
		return fy_invalid;
	fy_foreach(item, list) {
		v = fy_get(item, "const", fy_invalid);
		t = fy_get(item, "title", fy_invalid);
		if (!fy_is_string(v))
			return fy_invalid;
		value = fy_castp(&v, "");
		title = fy_is_string(t) ? fy_castp(&t, "") : value;
		out = fy_append(gb, out, fy_mapping(gb, "id", value,
						    "label", title));
	}
	return out;
}

/* The two options that a property without a fixed set of values has. */
static fy_generic elicit_free_options(struct fy_generic_builder *gb,
				      fy_generic prop, bool required)
{
	fy_generic def = fy_get(prop, "default", fy_invalid);

	return fy_sequence(gb,
		fy_is_valid(def) ?
		fy_mapping(gb, "id", ELICIT_OPT_DEFAULT,
			   "label", "Use the default value") :
		fy_mapping(gb, "id", ELICIT_OPT_CANCEL,
			   "label", "Cancel the form"),
		fy_mapping(gb, "id", ELICIT_OPT_UNSET,
			   "label", required ? "Leave it empty" :
					       "Leave it unset"));
}

fy_generic fymcp_elicit_questions(struct fy_generic_builder *gb,
				  const char *server, const char *message,
				  fy_generic schema, char *why, size_t why_size)
{
	fy_generic props = fy_get(schema, "properties", fy_invalid);
	fy_generic required = fy_get(schema, "required", fy_seq_empty);
	fy_generic key, prop, options, out = fy_sequence(gb), choices;
	const char *name, *type, *title, *desc, *text, *header;
	bool is_required, first = true;
	size_t n = 0;
	fy_generic r;

	if (!fy_is_mapping(props) || !fy_len(props)) {
		snprintf(why, why_size, "the form has no properties");
		return fy_invalid;
	}
	if (fy_len(props) > FYAI_ASK_FORM_MAX) {
		snprintf(why, why_size, "the form has more than %d properties",
			 FYAI_ASK_FORM_MAX);
		return fy_invalid;
	}
	fy_foreach_key_value(key, prop, props) {
		name = fy_gb_intern_string(gb, fy_castp(&key, ""));
		if (!name)
			goto no_memory;
		type = elicit_type(prop);
		if (!type || (strcmp(type, "string") && strcmp(type, "number") &&
			      strcmp(type, "integer") && strcmp(type, "boolean"))) {
			snprintf(why, why_size,
				 "property '%s' is not a primitive", name);
			return fy_invalid;
		}
		is_required = false;
		fy_foreach(r, required)
			if (fy_is_string(r) && !strcmp(fy_castp(&r, ""), name))
				is_required = true;
		title = fy_get(prop, "title", name);
		desc = fy_get(prop, "description", "");
		choices = !strcmp(type, "boolean") ? fy_invalid :
			  elicit_choices(gb, prop);
		if (!strcmp(type, "boolean"))
			options = fy_sequence(gb,
				fy_mapping(gb, "id", "true", "label", "Yes"),
				fy_mapping(gb, "id", "false", "label", "No"));
		else if (fy_is_valid(choices) && fy_len(choices) >= 2 &&
			 fy_len(choices) <= FYAI_ASK_OPTIONS_MAX)
			options = choices;
		else
			options = elicit_free_options(gb, prop, is_required);
		text = *desc ? fy_sprintfa("%s: %s", title, desc) : title;
		if (first)
			text = fy_sprintfa("MCP server %s asks: %s\n\n%s",
					   server, message, text);
		first = false;
		header = elicit_header(gb, name);
		if (!header)
			goto no_memory;
		out = fy_append(gb, out, fy_mapping(gb,
			"id", name, "header", header,
			"question", fy_gb_intern_string(gb, text),
			"multi_select", false, "options", options));
		n++;
	}
	return out;

no_memory:
	snprintf(why, why_size, "out of memory");
	return fy_invalid;
}

/* The value of a property for @reply, or fy_invalid to leave it unset. */
static fy_generic elicit_value(struct fy_generic_builder *gb, fy_generic prop,
			       fy_generic question,
			       const struct fyai_ask_reply *reply,
			       bool *cancel, char *why, size_t why_size)
{
	fy_generic options = fy_get(question, "options", fy_invalid), o, def;
	const char *type = elicit_type(prop), *id = NULL, *text;
	long long ival;
	double dval;
	char *end;
	size_t i;

	fy_foreach_idx_item(i, o, options)
		if (reply->selected & (1u << i))
			id = fy_get(o, "id", "");
	text = reply->other && *reply->other ? reply->other : NULL;
	if (id && !strcmp(id, ELICIT_OPT_CANCEL)) {
		*cancel = true;
		return fy_invalid;
	}
	if (id && !strcmp(id, ELICIT_OPT_UNSET))
		return fy_invalid;
	if (id && !strcmp(id, ELICIT_OPT_DEFAULT)) {
		def = fy_get(prop, "default", fy_invalid);
		return def;
	}
	if (!strcmp(type, "boolean")) {
		if (id)
			return fy_value(gb, (bool)!strcmp(id, "true"));
		if (text && (!strcasecmp(text, "true") || !strcasecmp(text, "yes")))
			return fy_value(gb, true);
		if (text && (!strcasecmp(text, "false") || !strcasecmp(text, "no")))
			return fy_value(gb, false);
		if (text)
			snprintf(why, why_size, "'%s' is not a boolean", text);
		return fy_invalid;
	}
	if (id && fy_is_valid(fy_get(prop, "enum", fy_invalid)))
		return fy_value(gb, fy_gb_intern_string(gb, id));
	if (id && fy_is_valid(fy_get(prop, "oneOf", fy_invalid))) {
		fy_foreach(o, fy_get(prop, "oneOf", fy_seq_empty))
			if (!strcmp(fy_get(o, "const", ""), id))
				return fy_get(o, "const", fy_invalid);
	}
	if (!text)
		return fy_invalid;
	if (!strcmp(type, "string"))
		return fy_value(gb, fy_gb_intern_string(gb, text));
	errno = 0;
	if (!strcmp(type, "integer")) {
		ival = strtoll(text, &end, 10);
		if (errno || *end) {
			snprintf(why, why_size, "'%s' is not an integer", text);
			return fy_invalid;
		}
		return fy_value(gb, ival);
	} else {
		dval = strtod(text, &end);
		if (errno || *end) {
			snprintf(why, why_size, "'%s' is not a number", text);
			return fy_invalid;
		}
		return fy_value(gb, dval);
	}
}

fy_generic fymcp_elicit_result(struct fy_generic_builder *gb, fy_generic schema,
			       const struct fyai_ask_reply *replies, size_t n,
			       char *why, size_t why_size)
{
	fy_generic props = fy_get(schema, "properties", fy_map_empty);
	fy_generic key, prop, content = fy_map_empty, v, report;
	fy_generic questions;
	bool cancel = false;
	size_t i = 0;
	char *text;

	why[0] = '\0';
	questions = fymcp_elicit_questions(gb, "", "", schema, why, why_size);
	if (fy_is_invalid(questions) || fy_len(questions) != n)
		goto decline;
	fy_foreach_key_value(key, prop, props) {
		v = elicit_value(gb, prop, fy_get_at(questions, i), &replies[i],
				 &cancel, why, why_size);
		if (cancel)
			return fy_mapping(gb, "action", "cancel");
		if (*why)
			goto decline;
		if (fy_is_valid(v))
			content = fy_assoc(gb, content,
				fy_gb_intern_string(gb, fy_castp(&key, "")), v);
		i++;
	}
	report = fyai_schema_validate(gb, schema, content);
	if (!fyai_schema_valid(report)) {
		text = fyai_schema_report_string(report);
		snprintf(why, why_size, "%s", text ? text : "invalid answer");
		free(text);
		goto decline;
	}
	return fy_mapping(gb, "action", "accept", "content", content);
decline:
	return fy_mapping(gb, "action", "decline");
}
