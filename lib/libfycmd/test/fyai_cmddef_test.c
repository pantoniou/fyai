/*
 * fyai_cmddef_test.c - lookup, sorting, surfaces, walk and properties
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#include "fyai_cmd_fixture.h"
#include "fyai_test_registry.h"

FYAI_TEST_ENTRY(cmddef, surfaces, cmddef_surfaces)
FYAI_TEST_ENTRY(cmddef, sorted, cmddef_sorted)
FYAI_TEST_ENTRY(cmddef, find, cmddef_find)
FYAI_TEST_ENTRY(cmddef, walk, cmddef_walk)
FYAI_TEST_ENTRY(cmddef, walk_limits, cmddef_walk_limits)
FYAI_TEST_ENTRY(cmddef, props, cmddef_props)
FYAI_TEST_ENTRY(cmddef, usage, cmddef_usage)

static fy_generic top(fy_generic reg, const char *name,
		      enum fyai_cmd_surface surface)
{
	return fyai_cmd_def_find(fy_get(reg, "commands", fy_invalid),
				 fy_invalid, name, strlen(name), surface,
				 NULL);
}

int cmddef_surfaces(void)
{
	struct fixture f;
	fy_generic quit, box, cli_only, both, seq;

	fixture_open(&f);
	FYAI_TCHECK(!strcmp(fyai_cmd_surface_name(FYAI_CMD_CLI), "cli"));
	FYAI_TCHECK(!strcmp(fyai_cmd_surface_name(FYAI_CMD_SESSION),
			    "session"));

	quit = top(f.reg, "quit", FYAI_CMD_SESSION);
	box = top(f.reg, "box", FYAI_CMD_CLI);
	cli_only = top(f.reg, "serve", FYAI_CMD_CLI);
	FYAI_TCHECK(fy_is_valid(quit) && fy_is_valid(box) &&
		    fy_is_valid(cli_only));

	seq = fy_get(quit, "surfaces", fy_invalid);
	FYAI_TCHECK(fyai_cmd_seq_has(seq, "session"));
	FYAI_TCHECK(!fyai_cmd_seq_has(seq, "cli"));
	FYAI_TCHECK(!fyai_cmd_seq_has(fy_invalid, "cli"));

	/* No surfaces of its own and none inherited: on both. */
	FYAI_TCHECK(fyai_cmd_def_on(box, fy_invalid, FYAI_CMD_CLI));
	FYAI_TCHECK(fyai_cmd_def_on(box, fy_invalid, FYAI_CMD_SESSION));
	/* Inherited surfaces apply when the command names none. */
	both = fy_get(cli_only, "surfaces", fy_invalid);
	FYAI_TCHECK(fyai_cmd_def_on(box, both, FYAI_CMD_CLI));
	FYAI_TCHECK(!fyai_cmd_def_on(box, both, FYAI_CMD_SESSION));
	/* Its own surfaces win over the inherited ones. */
	FYAI_TCHECK(fyai_cmd_def_on(quit, both, FYAI_CMD_SESSION));
	FYAI_TCHECK(!fyai_cmd_def_on(quit, both, FYAI_CMD_CLI));

	FYAI_TCHECK(fy_equal(fyai_cmd_def_surfaces(quit, both), seq));
	FYAI_TCHECK(fy_equal(fyai_cmd_def_surfaces(box, both), both));
	FYAI_TCHECK(!fy_is_valid(fyai_cmd_def_surfaces(box, fy_invalid)));

	FYAI_TCHECK(fyai_cmd_def_names(quit, "quit"));
	FYAI_TCHECK(fyai_cmd_def_names(quit, "bye"));
	FYAI_TCHECK(!fyai_cmd_def_names(quit, "qu"));
	fixture_close(&f);
	return 0;
}

int cmddef_sorted(void)
{
	static const char list[] =
		"- {k: pear, n: 1}\n"
		"- {k: apple, n: 2}\n"
		"- {n: 3}\n"
		"- {k: pear, n: 4}\n"
		"- {k: a-name-longer-than-a-short-string, n: 5}\n"
		"- {k: 7, n: 6}\n";
	/* A key that is absent or no string sorts as empty, in list order. */
	const long long want[] = { 3, 6, 5, 2, 1, 4 };
	struct fy_generic_builder_cfg cfg = { .flags = FYGBCF_SCOPE_LEADER };
	fy_generic_sized_string in = { .data = list, .size = sizeof(list) - 1 };
	struct fy_generic_builder *gb;
	fy_generic seq, *arr;
	size_t n, i;

	gb = fy_generic_builder_create(&cfg);
	FYAI_TCHECK(gb);
	seq = fy_parse(gb, in, FYOPPF_DISABLE_DIRECTORY |
		       FYOPPF_MODE_YAML_1_2 | FYOPPF_INPUT_TYPE_STRING, NULL);
	arr = fyai_cmd_defs_sorted(seq, "k", &n);
	FYAI_TCHECK(arr && n == 6);
	for (i = 0; i < n; i++)
		FYAI_TCHECK(fy_get(arr[i], "n", 0LL) == want[i]);
	free(arr);

	/* An empty or absent list gives an array of no items. */
	n = 99;
	arr = fyai_cmd_defs_sorted(fy_invalid, "k", &n);
	FYAI_TCHECK(arr && !n);
	free(arr);
	fy_generic_builder_destroy(gb);
	return 0;
}

int cmddef_find(void)
{
	struct fixture f;
	fy_generic cmds, def;
	size_t hits;

	fixture_open(&f);
	cmds = fy_get(f.reg, "commands", fy_invalid);

	/* An alias is exact, and only @len bytes are the word. */
	def = fyai_cmd_def_find(cmds, fy_invalid, "byexx", 3, FYAI_CMD_SESSION,
				&hits);
	FYAI_TCHECK(member_is(def, "command", "quit") && !hits);

	/* The session takes a unique prefix, the CLI does not. */
	def = fyai_cmd_def_find(cmds, fy_invalid, "au", 2, FYAI_CMD_SESSION,
				&hits);
	FYAI_TCHECK(member_is(def, "command", "auth") && hits == 1);
	def = fyai_cmd_def_find(cmds, fy_invalid, "au", 2, FYAI_CMD_CLI, &hits);
	FYAI_TCHECK(!fy_is_valid(def) && !hits);

	/* "b" prefixes box and bench; an alias is no prefix match. */
	def = fyai_cmd_def_find(cmds, fy_invalid, "b", 1, FYAI_CMD_SESSION,
				&hits);
	FYAI_TCHECK(!fy_is_valid(def) && hits == 2);
	def = fyai_cmd_def_find(cmds, fy_invalid, "by", 2, FYAI_CMD_SESSION,
				&hits);
	FYAI_TCHECK(!fy_is_valid(def) && !hits);

	/* A hidden command takes no prefix but its full name. */
	def = fyai_cmd_def_find(cmds, fy_invalid, "deb", 3, FYAI_CMD_SESSION,
				&hits);
	FYAI_TCHECK(!fy_is_valid(def) && !hits);
	def = fyai_cmd_def_find(cmds, fy_invalid, "debug", 5,
				FYAI_CMD_SESSION, NULL);
	FYAI_TCHECK(member_is(def, "command", "debug"));

	/* The other surface hides a command from both kinds of match. */
	def = fyai_cmd_def_find(cmds, fy_invalid, "serve", 5,
				FYAI_CMD_SESSION, &hits);
	FYAI_TCHECK(!fy_is_valid(def) && !hits);
	def = fyai_cmd_def_find(cmds, fy_invalid, "quit", 4, FYAI_CMD_CLI,
				NULL);
	FYAI_TCHECK(!fy_is_valid(def));

	def = fyai_cmd_def_find(cmds, fy_invalid, "", 0, FYAI_CMD_SESSION,
				&hits);
	FYAI_TCHECK(!fy_is_valid(def) && !hits);
	fixture_close(&f);
	return 0;
}

static int walk(const struct fixture *f, enum fyai_cmd_surface surface,
		struct fyai_cmd_walk *w, size_t n, const char *const *words)
{
	return fyai_cmd_walk(f->reg, surface, n, words, n, w);
}

int cmddef_walk(void)
{
	const char *const open[] = { "box", "open", "x" };
	const char *const bare[] = { "box" };
	const char *const dash[] = { "box", "-a" };
	const char *const other[] = { "box", "red" };
	const char *const help[] = { "box", "--help" };
	const char *const shelp[] = { "box", "-h" };
	const char *const gargs[] = { "auth", "openai", "3", "login", "bob" };
	const char *const dashg[] = { "auth", "-x" };
	const char *const cfg[] = { "cfg" };
	const char *const web[] = { "box", "web" };
	const char *const none[] = { "nothing" };
	struct fyai_cmd_walk w;
	struct fixture f;
	int rc;

	fixture_open(&f);
	rc = walk(&f, FYAI_CMD_CLI, &w, 3, open);
	FYAI_TCHECK(!rc && !strcmp(w.path, "box open") && w.consumed == 2);
	FYAI_TCHECK(member_is(w.def, "command", "open"));
	FYAI_TCHECK(!fy_is_valid(w.group) && w.ngroups == 1 && !w.ngargs);
	FYAI_TCHECK(member_is(w.last_group, "command", "box"));

	/* No word, or an option: the default. Any other word: the fallback. */
	rc = walk(&f, FYAI_CMD_CLI, &w, 1, bare);
	FYAI_TCHECK(!rc && !strcmp(w.path, "box list") && w.consumed == 1);
	FYAI_TCHECK(member_is(w.group, "command", "box"));
	rc = walk(&f, FYAI_CMD_CLI, &w, 2, dash);
	FYAI_TCHECK(!rc && !strcmp(w.path, "box list") && w.consumed == 1);
	rc = walk(&f, FYAI_CMD_CLI, &w, 2, other);
	FYAI_TCHECK(!rc && !strcmp(w.path, "box open") && w.consumed == 1);

	/* A help word stops at the group. */
	rc = walk(&f, FYAI_CMD_CLI, &w, 2, help);
	FYAI_TCHECK(!rc && !strcmp(w.path, "box") && w.consumed == 1);
	rc = walk(&f, FYAI_CMD_CLI, &w, 2, shelp);
	FYAI_TCHECK(!rc && !strcmp(w.path, "box") && w.consumed == 1);

	/* Words past the limit are not subcommand words. */
	rc = fyai_cmd_walk(f.reg, FYAI_CMD_CLI, 3, open, 1, &w);
	FYAI_TCHECK(!rc && !strcmp(w.path, "box list") && w.consumed == 1);

	/* The positionals of a group take words that name no subcommand. */
	rc = walk(&f, FYAI_CMD_CLI, &w, 5, gargs);
	FYAI_TCHECK(!rc && !strcmp(w.path, "auth login") && w.consumed == 4);
	FYAI_TCHECK(w.ngargs == 2);
	FYAI_TCHECK(!strcmp(w.gargs[0].name, "provider") &&
		    !strcmp(w.gargs[0].word, "openai"));
	FYAI_TCHECK(!strcmp(w.gargs[1].name, "slot") &&
		    !strcmp(w.gargs[1].word, "3"));
	FYAI_TCHECK(w.last_group_pos == 2);
	/* An option is no group positional, and there is no default. */
	rc = walk(&f, FYAI_CMD_CLI, &w, 2, dashg);
	FYAI_TCHECK(!rc && !strcmp(w.path, "auth") && !w.ngargs);

	rc = walk(&f, FYAI_CMD_CLI, &w, 1, cfg);
	FYAI_TCHECK(!rc && !strcmp(w.path, "cfg show"));
	rc = walk(&f, FYAI_CMD_SESSION, &w, 1, cfg);
	FYAI_TCHECK(!rc && !strcmp(w.path, "cfg edit"));

	/* A subcommand of the other surface is a word of the fallback. */
	rc = walk(&f, FYAI_CMD_SESSION, &w, 2, web);
	FYAI_TCHECK(!rc && !strcmp(w.path, "box open") && w.consumed == 1);
	rc = walk(&f, FYAI_CMD_CLI, &w, 2, web);
	FYAI_TCHECK(!rc && !strcmp(w.path, "box web") && w.consumed == 2);
	FYAI_TCHECK(fyai_cmd_seq_has(w.surfaces, "cli"));

	FYAI_TCHECK(walk(&f, FYAI_CMD_CLI, &w, 1, none) == -1);
	FYAI_TCHECK(!fy_is_valid(w.def));
	FYAI_TCHECK(walk(&f, FYAI_CMD_CLI, &w, 0, open) == -1);
	rc = fyai_cmd_walk(fy_invalid, FYAI_CMD_CLI, 1, bare, 1, &w);
	FYAI_TCHECK(rc == -1);
	fixture_close(&f);
	return 0;
}

/* A default that names no subcommand, long paths and deep nesting. */
int cmddef_walk_limits(void)
{
	static const char shallow[] =
		"commands:\n"
		"- command: g\n"
		"  default: missing\n"
		"  commands: [{command: s}]\n"
		"- command: d0\n"
		"  arguments: {properties: {a: {type: string, x-fy-positional: 0}}}\n"
		"  commands:\n"
		"  - command: d1\n"
		"    arguments: {properties: {b: {type: string, x-fy-positional: 0}}}\n"
		"    commands:\n"
		"    - command: d2\n"
		"      arguments: {properties: {c: {type: string, x-fy-positional: 0}}}\n"
		"      commands:\n"
		"      - command: d3\n"
		"        arguments: {properties: {d: {type: string, x-fy-positional: 0}}}\n"
		"        commands:\n"
		"        - command: d4\n"
		"          arguments: {properties: {e: {type: string, x-fy-positional: 0}}}\n"
		"          commands: [{command: leaf}]\n";
	const char *const g[] = { "g" };
	const char *const deep[] = {
		"d0", "A", "d1", "B", "d2", "C", "d3", "D", "d4", "leaf",
	};
	const char *const deeper[] = {
		"d0", "A", "d1", "B", "d2", "C", "d3", "D", "d4", "E",
	};
	const char *lwords[2];
	struct fyai_cmd_walk w;
	struct fixture f;
	char name[201], text[600];
	int rc;

	fixture_open_text(&f, shallow);
	rc = walk(&f, FYAI_CMD_CLI, &w, 1, g);
	FYAI_TCHECK(!rc && !strcmp(w.path, "g") && !fy_is_valid(w.group));

	/* Four groups and four group positionals are kept. */
	rc = walk(&f, FYAI_CMD_CLI, &w, 10, deep);
	FYAI_TCHECK(!rc && !strcmp(w.path, "d0 d1 d2 d3 d4 leaf"));
	FYAI_TCHECK(w.ngroups == 4 && w.ngargs == 4);
	FYAI_TCHECK(member_is(w.last_group, "command", "d4"));
	/* A fifth positional does not fit: the word stays unconsumed. */
	rc = walk(&f, FYAI_CMD_CLI, &w, 10, deeper);
	FYAI_TCHECK(!rc && !strcmp(w.path, "d0 d1 d2 d3 d4"));
	FYAI_TCHECK(w.ngargs == 4 && w.consumed == 9);
	fixture_close(&f);

	memset(name, 'n', sizeof(name) - 1);
	name[sizeof(name) - 1] = '\0';
	snprintf(text, sizeof(text),
		 "commands: [{command: %s, commands: [{command: %s}]}]\n",
		 name, name);
	fixture_open_text(&f, text);
	lwords[0] = name;
	lwords[1] = name;
	rc = walk(&f, FYAI_CMD_CLI, &w, 2, lwords);
	FYAI_TCHECK(!rc && w.consumed == 2);
	FYAI_TCHECK(strlen(w.path) == sizeof(w.path) - 1);
	FYAI_TCHECK(w.path[200] == ' ' && w.path[201] == 'n');
	fixture_close(&f);
	return 0;
}

static struct fyai_cmd_prop *by_name(struct fyai_cmd_prop *props, int n,
				     const char *name)
{
	int i;

	for (i = 0; i < n; i++)
		if (!strcmp(props[i].name, name))
			return &props[i];
	return NULL;
}

int cmddef_props(void)
{
	const char *const words[] = { "box", "open" };
	struct fyai_cmd_prop props[FYAI_CMD_MAX_PROPS], *p;
	struct fyai_cmd_walk w;
	struct fixture f;
	char buf[8];
	int n, rc;

	fixture_open(&f);
	rc = walk(&f, FYAI_CMD_CLI, &w, 2, words);
	FYAI_TCHECK(!rc);
	n = fyai_cmd_props(w.def, FYAI_CMD_CLI, props, FYAI_CMD_MAX_PROPS);
	FYAI_TCHECK(n == 13);
	p = by_name(props, n, "name");
	FYAI_TCHECK(p && p->pos == 0 && !p->sname && !p->boolean && !p->array);
	FYAI_TCHECK(!strcmp(p->meta, "NAME"));
	p = by_name(props, n, "times");
	FYAI_TCHECK(p && p->pos == -1 && p->sname == 't');
	p = by_name(props, n, "color");
	FYAI_TCHECK(p && p->boolean && p->negate && !p->hidden);
	FYAI_TCHECK(!strcmp(p->meta, "VALUE"));
	p = by_name(props, n, "tag");
	FYAI_TCHECK(p && p->array && p->repeat && !p->rest);
	p = by_name(props, n, "out_dir");
	FYAI_TCHECK(p && !strcmp(p->lname, "out-dir"));
	p = by_name(props, n, "odd");
	FYAI_TCHECK(p && !strcmp(p->lname, "Odd-Name"));
	p = by_name(props, n, "secret");
	FYAI_TCHECK(p && p->hidden);
	FYAI_TCHECK(by_name(props, n, "remote"));
	/* An argument of the CLI only is not there in a session. */
	n = fyai_cmd_props(w.def, FYAI_CMD_SESSION, props, FYAI_CMD_MAX_PROPS);
	FYAI_TCHECK(n == 12 && !by_name(props, n, "remote"));
	FYAI_TCHECK(fyai_cmd_props(w.def, FYAI_CMD_CLI, props, 3) == -1);
	FYAI_TCHECK(!fyai_cmd_props(fy_invalid, FYAI_CMD_CLI, props, 3));

	n = fyai_cmd_props(w.def, FYAI_CMD_CLI, props, FYAI_CMD_MAX_PROPS);
	p = fyai_cmd_prop_positional(props, n, 0);
	FYAI_TCHECK(p && !strcmp(p->name, "name"));
	FYAI_TCHECK(!fyai_cmd_prop_positional(props, n, 1));

	fyai_cmd_long_name("a_b_c", buf, sizeof(buf));
	FYAI_TCHECK(!strcmp(buf, "a-b-c"));
	fyai_cmd_long_name("abc_defghij", buf, sizeof(buf));
	FYAI_TCHECK(!strcmp(buf, "abc-def"));

	/* A variadic last positional takes every later word. */
	props[0] = (struct fyai_cmd_prop){ .name = "a", .pos = 0 };
	props[1] = (struct fyai_cmd_prop){ .name = "v", .pos = 1,
					   .array = true };
	FYAI_TCHECK(fyai_cmd_prop_positional(props, 2, 5) == &props[1]);
	props[1].array = false;
	props[1].rest = true;
	FYAI_TCHECK(fyai_cmd_prop_positional(props, 2, 2) == &props[1]);
	props[1].rest = false;
	FYAI_TCHECK(!fyai_cmd_prop_positional(props, 2, 2));
	fixture_close(&f);
	return 0;
}

static bool usage_is(const struct fixture *f, enum fyai_cmd_surface surface,
		     size_t n, const char *const *words, const char *want)
{
	struct fyai_cmd_walk w;
	char *usage;
	bool ok;

	if (walk(f, surface, &w, n, words))
		return false;
	usage = fyai_cmd_usage(w.def, w.path, surface);
	ok = usage && !strcmp(usage, want);
	if (!ok)
		fprintf(stderr, "usage: '%s'\n", usage ? usage : "(null)");
	free(usage);
	return ok;
}

int cmddef_usage(void)
{
	static const char positions[] =
		"commands:\n"
		"- command: cp\n"
		"  arguments:\n"
		"    required: [src, force]\n"
		"    properties:\n"
		"      dst: {type: string, x-fy-positional: 1, x-fy-meta: DST}\n"
		"      src: {type: string, x-fy-positional: 0, x-fy-meta: SRC}\n"
		"      gap: {type: string, x-fy-positional: 3, x-fy-meta: GAP}\n"
		"      force: {type: boolean, x-fy-short: f}\n"
		"      deep_copy: {type: boolean}\n"
		"      as: {type: string}\n"
		"      no: {type: string, x-fy-hidden: true}\n";
	const char *const open[] = { "box", "open" };
	const char *const exec[] = { "exec" };
	const char *const note[] = { "note" };
	const char *const auth[] = { "auth" };
	const char *const box[] = { "box", "--help" };
	const char *const cp[] = { "cp" };
	const char *const bench[] = { "bench" };
	struct fixture f;

	fixture_open(&f);
	FYAI_TCHECK(usage_is(&f, FYAI_CMD_SESSION, 2, open,
		"/box open [-t N] [-r VALUE] [-f] [--color] [-g VALUE]"
		" [--label VALUE] [--mode VALUE] [--broken VALUE]"
		" [--out-dir VALUE] [--Odd-Name VALUE] NAME"));
	FYAI_TCHECK(usage_is(&f, FYAI_CMD_CLI, 1, exec,
			     "fyai exec [-v] [VALUE...]"));
	FYAI_TCHECK(usage_is(&f, FYAI_CMD_SESSION, 1, note,
			     "/note [-l] TEXT..."));
	FYAI_TCHECK(usage_is(&f, FYAI_CMD_CLI, 1, bench, "fyai bench"));
	/* A group: its positionals, then its visible subcommands, sorted. */
	FYAI_TCHECK(usage_is(&f, FYAI_CMD_CLI, 1, auth,
		"fyai auth [PROVIDER] [VALUE] {login|logout} ..."));
	FYAI_TCHECK(usage_is(&f, FYAI_CMD_CLI, 2, box,
			     "fyai box {list|open|web} ..."));
	FYAI_TCHECK(usage_is(&f, FYAI_CMD_SESSION, 2, box,
			     "/box {list|open} ..."));
	fixture_close(&f);

	/* Positionals print by position and stop at a gap. */
	fixture_open_text(&f, positions);
	FYAI_TCHECK(usage_is(&f, FYAI_CMD_CLI, 1, cp,
		"fyai cp -f [--deep-copy] [--as VALUE] SRC [DST]"));
	fixture_close(&f);
	return 0;
}
