/*
 * fyai_cmdline_test.c - libfycmd with a small definitions document of its own
 *
 * The test takes nothing of fyai, so it can move with the library.
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#include <stdlib.h>
#include <string.h>

#include <libfyaml.h>

#include "fyai_cmdline.h"
#include "fyai_test.h"
#include "fyai_test_registry.h"

FYAI_TEST_ENTRY(cmdline, split, cmdline_split)
FYAI_TEST_ENTRY(cmdline, parse, cmdline_parse)
FYAI_TEST_ENTRY(cmdline, slash_lines, cmdline_slash_lines)
FYAI_TEST_ENTRY(cmdline, completion, cmdline_completion)

static const char definitions[] =
"commands:\n"
"- command: box\n"
"  commands:\n"
"  - command: open\n"
"    status: true\n"
"    while_busy: run\n"
"    arguments:\n"
"      properties:\n"
"        name: {type: string, x-fy-positional: 0, x-fy-complete: box}\n"
"        times: {type: integer, x-fy-short: t, default: 1}\n"
"      required: [name]\n"
"- command: quit\n"
"  aliases: [bye]\n"
"  ends_session: true\n";

static fy_generic load(struct fy_generic_builder **gbp)
{
	struct fy_generic_builder_cfg cfg = {
		.flags = FYGBCF_SCOPE_LEADER,
	};
	fy_generic_sized_string text = {
		.data = definitions,
		.size = sizeof(definitions) - 1,
	};

	fy_generic reg;

	*gbp = fy_generic_builder_create(&cfg);
	FYAI_TCHECK(*gbp);
	reg = fy_parse(*gbp, text, FYOPPF_DISABLE_DIRECTORY |
		       FYOPPF_MODE_YAML_1_2 | FYOPPF_INPUT_TYPE_STRING, NULL);
	return reg;
}

int cmdline_split(void)
{
	char **words;
	size_t *offs;
	int n;

	n = fyai_cmd_split("a 'b c' \"d \\\"e\\\"\" f\\ g", false, &words,
			   &offs);
	FYAI_TCHECK(n == 4);
	FYAI_TCHECK(!strcmp(words[0], "a"));
	FYAI_TCHECK(!strcmp(words[1], "b c"));
	FYAI_TCHECK(!strcmp(words[2], "d \"e\""));
	FYAI_TCHECK(!strcmp(words[3], "f g"));
	FYAI_TCHECK(offs[1] == 2);
	fyai_cmd_split_free(words, n, offs);

	/* A trailing blank is the empty word that completion fills. */
	n = fyai_cmd_split("branch ", true, &words, &offs);
	FYAI_TCHECK(n == 2 && !*words[1] && offs[1] == 7);
	fyai_cmd_split_free(words, n, offs);

	n = fyai_cmd_split("branch", true, &words, &offs);
	FYAI_TCHECK(n == 1);
	fyai_cmd_split_free(words, n, offs);
	return 0;
}

int cmdline_parse(void)
{
	const char *const words[] = { "box", "open", "-t", "3", "red" };
	struct fyai_cmd_parsed parsed;
	struct fy_generic_builder *gb;
	fy_generic reg = load(&gb);
	char *usage;
	int rc;

	rc = fyai_cmd_parse(reg, NULL, gb, FYAI_CMD_CLI, 5, words, NULL, NULL,
			    &parsed);
	FYAI_TCHECK(!rc);
	FYAI_TCHECK(!strcmp(parsed.path, "box open"));
	FYAI_TCHECK(!strcmp(fy_get(parsed.args, "name", ""), "red"));
	FYAI_TCHECK(fy_get(parsed.args, "times", 0LL) == 3);

	usage = fyai_cmd_usage(parsed.def, parsed.path, FYAI_CMD_SESSION);
	FYAI_TCHECK(usage);
	FYAI_TCHECK(!strcmp(usage, "/box open [-t VALUE] VALUE"));
	free(usage);

	/* A missing argument and an unknown command fail. */
	rc = fyai_cmd_parse(reg, NULL, gb, FYAI_CMD_CLI, 2, words, NULL, NULL,
			    &parsed);
	FYAI_TCHECK(rc == -1);
	rc = fyai_cmd_parse(reg, NULL, gb, FYAI_CMD_CLI, 1, words + 4, NULL,
			    NULL, &parsed);
	FYAI_TCHECK(rc == -1);
	fy_generic_builder_destroy(gb);
	return 0;
}

int cmdline_slash_lines(void)
{
	struct fy_generic_builder *gb;
	fy_generic reg = load(&gb);

	FYAI_TCHECK(fyai_cmd_line_exact(reg, "bye", 3));
	FYAI_TCHECK(!fyai_cmd_line_exact(reg, "qu", 2));
	FYAI_TCHECK(fyai_cmd_line_prefix(reg, "qu", 2) == 1);
	FYAI_TCHECK(fyai_cmd_line_ends(reg, "qu"));
	FYAI_TCHECK(!fyai_cmd_line_ends(reg, "box open red"));
	FYAI_TCHECK(fyai_cmd_line_is_status(reg, "box open red"));
	FYAI_TCHECK(fyai_cmd_line_immediate(reg, "box open red"));
	FYAI_TCHECK(!fyai_cmd_line_immediate(reg, "quit"));
	FYAI_TCHECK(fyai_cmd_session_word("/box open r") == 10);
	fy_generic_builder_destroy(gb);
	return 0;
}

struct seen {
	char text[256];
};

static void collect(void *arg, const char *value, const char *desc)
{
	struct seen *s = arg;
	size_t len = strlen(s->text);

	(void)desc;
	snprintf(s->text + len, sizeof(s->text) - len, "%s;", value);
}

static void box_names(void *user, struct fyai_cmd_completion *c,
		      const char *kind, const char *prev)
{
	(void)user;
	(void)prev;
	FYAI_TCHECK(!strcmp(kind, "box"));
	fyai_cmd_completion_add(c, "red", NULL);
	fyai_cmd_completion_add(c, "blue", NULL);
}

int cmdline_completion(void)
{
	const struct fyai_cmd_complete_ops ops = { .kind = box_names };
	struct fy_generic_builder *gb;
	fy_generic reg = load(&gb);
	struct seen s = { "" };

	fyai_cmd_complete_line(reg, &ops, NULL, "/b", collect, &s);
	FYAI_TCHECK(!strcmp(s.text, "/box ;/bye ;"));
	s.text[0] = '\0';
	fyai_cmd_complete_line(reg, &ops, NULL, "/box open r", collect, &s);
	FYAI_TCHECK(!strcmp(s.text, "/box open red ;"));
	fy_generic_builder_destroy(gb);
	return 0;
}
