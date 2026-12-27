/*
 * fyai_mcp_elicit_test.c - tests for the form elicitation of MCP servers
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdlib.h>
#include <string.h>

#include <libfyaml.h>

#include "fyai_ask_types.h"
#include "fyai_buf.h"
#include "fyai_mcp_elicit.h"
#include "fyai_test.h"
#include "fyai_test_registry.h"

FYAI_TEST_ENTRY(mcp_elicit, questions, mcp_elicit_questions_test)
FYAI_TEST_ENTRY(mcp_elicit, results, mcp_elicit_results_test)
FYAI_TEST_ENTRY(mcp_elicit, refused, mcp_elicit_refused_test)

static struct fy_generic_builder *new_gb(void)
{
	struct fy_generic_builder_cfg cfg = {
		.flags = FYGBCF_SCHEMA_AUTO | FYGBCF_SCOPE_LEADER,
	};

	return fy_generic_builder_create(&cfg);
}

static fy_generic parse(struct fy_generic_builder *gb, const char *text)
{
	return fy_parse(gb, text, FYOPPF_DISABLE_DIRECTORY | FYOPPF_MODE_YAML_1_2 |
			FYOPPF_INPUT_TYPE_STRING,
			NULL);
}

static const char *const form =
	"{type: object, required: [name], properties: {"
	"name: {type: string, title: Name, description: Your name},"
	"color: {type: string, enum: [red, green, blue]},"
	"ok: {type: boolean},"
	"age: {type: integer, default: 7}}}";

int mcp_elicit_questions_test(void)
{
	struct fy_generic_builder *gb = new_gb();
	fy_generic q;
	char why[128];

	FYAI_TCHECK(gb);
	q = fymcp_elicit_questions(gb, "srv", "Tell me", parse(gb, form), why,
				   sizeof(why));
	FYAI_TCHECK(fy_is_sequence(q) && fy_len(q) == 4);
	FYAI_TCHECK(strstr(fy_get(fy_get_at(q, 0), "question", ""),
			   "MCP server srv asks: Tell me"));
	FYAI_TCHECK(fy_len(fy_get(fy_get_at(q, 1), "options")) == 3);
	FYAI_TCHECK(fy_len(fy_get(fy_get_at(q, 2), "options")) == 2);
	fy_generic_builder_destroy(gb);
	return 0;
}

static fy_generic result(struct fy_generic_builder *gb, unsigned int s0,
			 const char *t0, unsigned int s1, unsigned int s2,
			 unsigned int s3, const char *t3, char *why)
{
	struct fyai_ask_reply r[4] = {
		{ s0, t0 ? strdup(t0) : NULL }, { s1, NULL }, { s2, NULL },
		{ s3, t3 ? strdup(t3) : NULL },
	};
	fy_generic out;
	size_t i;

	out = fymcp_elicit_result(gb, parse(gb, form), r, 4, why, 128);
	for (i = 0; i < 4; i++)
		free(r[i].other);
	return out;
}

int mcp_elicit_results_test(void)
{
	struct fy_generic_builder *gb = new_gb();
	fy_generic r, c;
	char why[128];

	FYAI_TCHECK(gb);
	/* name typed, green (option 1), yes (option 0), age 42 typed. */
	r = result(gb, 0, "Ada", 2, 1, 0, "42", why);
	FYAI_TCHECK(!strcmp(fy_get(r, "action", ""), "accept"));
	c = fy_get(r, "content");
	FYAI_TCHECK(!strcmp(fy_get(c, "name", ""), "Ada"));
	FYAI_TCHECK(!strcmp(fy_get(c, "color", ""), "green"));
	FYAI_TCHECK(fy_get(c, "ok", false) == true);
	FYAI_TCHECK(fy_get(c, "age", 0LL) == 42);

	/* The default of age, and ok is No. */
	r = result(gb, 0, "Ada", 1, 2, 1, NULL, why);
	FYAI_TCHECK(!strcmp(fy_get(r, "action", ""), "accept"));
	FYAI_TCHECK(fy_get(fy_get(r, "content"), "ok", true) == false);
	FYAI_TCHECK(fy_get(fy_get(r, "content"), "age", 0LL) == 7);

	/* A name left empty breaks "required": decline, with the cause. */
	r = result(gb, 2, NULL, 1, 1, 1, NULL, why);
	FYAI_TCHECK(!strcmp(fy_get(r, "action", ""), "decline"));
	FYAI_TCHECK(*why);

	/* Text that is not an integer. */
	r = result(gb, 0, "Ada", 1, 1, 0, "many", why);
	FYAI_TCHECK(!strcmp(fy_get(r, "action", ""), "decline"));
	FYAI_TCHECK(strstr(why, "not an integer"));

	fy_generic_builder_destroy(gb);
	return 0;
}

int mcp_elicit_refused_test(void)
{
	struct fy_generic_builder *gb = new_gb();
	char why[128];
	struct fyai_buf many = { 0 };
	int i;

	FYAI_TCHECK(gb);
	/* A form can have more fields than a call of ask_user, to a limit. */
	FYAI_TCHECK(!fyai_buf_append(&many, "{type: object, properties: {"));
	for (i = 0; i <= FYAI_ASK_FORM_MAX; i++)
		FYAI_TCHECK(!fyai_buf_appendf(&many, "f%d: {type: string},", i));
	FYAI_TCHECK(!fyai_buf_append(&many, "}}"));
	FYAI_TCHECK(fy_is_invalid(fymcp_elicit_questions(gb, "s", "m",
		parse(gb, many.data), why, sizeof(why))));
	FYAI_TCHECK(strstr(why, "more than"));
	fyai_buf_free(&many);
	FYAI_TCHECK(fy_len(fymcp_elicit_questions(gb, "s", "m",
		parse(gb, "{type: object, properties: {a: {type: string}, "
			  "b: {type: string}, c: {type: string}, "
			  "d: {type: string}, e: {type: string}}}"),
		why, sizeof(why))) == 5);
	FYAI_TCHECK(fy_is_invalid(fymcp_elicit_questions(gb, "s", "m",
		parse(gb, "{type: object, properties: {a: {type: array}}}"),
		why, sizeof(why))));
	FYAI_TCHECK(strstr(why, "not a primitive"));
	FYAI_TCHECK(fy_is_invalid(fymcp_elicit_questions(gb, "s", "m",
		parse(gb, "{type: object, properties: {}}"), why, sizeof(why))));
	fy_generic_builder_destroy(gb);
	return 0;
}
