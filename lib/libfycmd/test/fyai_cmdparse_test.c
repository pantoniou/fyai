/*
 * fyai_cmdparse_test.c - every rule and error of the parser
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#include "fyai_cmd_fixture.h"
#include "fyai_test_registry.h"

FYAI_TEST_ENTRY(cmdparse, options, cmdparse_options)
FYAI_TEST_ENTRY(cmdparse, option_errors, cmdparse_option_errors)
FYAI_TEST_ENTRY(cmdparse, constraints, cmdparse_constraints)
FYAI_TEST_ENTRY(cmdparse, rest, cmdparse_rest)
FYAI_TEST_ENTRY(cmdparse, arrays, cmdparse_arrays)
FYAI_TEST_ENTRY(cmdparse, commands, cmdparse_commands)
FYAI_TEST_ENTRY(cmdparse, groups, cmdparse_groups)

/* Parse the line @line, split as a shell splits it, on @surface. */
struct run {
	struct fyai_cmd_parsed p;
	char **words;
	size_t *offs;
	int n;
	int rc;
	char *err;
};

static void run_line(struct fixture *f, struct run *r,
		     enum fyai_cmd_surface surface, const char *line, bool raw)
{
	fyai_diag_reset(f->diag);
	r->n = fyai_cmd_split(line, false, &r->words, &r->offs);
	FYAI_TCHECK(r->n >= 0);
	r->rc = fyai_cmd_parse(f->reg, f->diag, f->gb, surface, (size_t)r->n,
			       (const char *const *)r->words,
			       raw ? line : NULL, raw ? r->offs : NULL, &r->p);
	r->err = fyai_diag_string(f->diag);
}

static void run_done(struct run *r)
{
	fyai_cmd_split_free(r->words, r->n, r->offs);
	free(r->err);
}

/* @line parses and its arguments are those of the YAML flow @want. */
static void expect_args(struct fixture *f, enum fyai_cmd_surface surface,
			const char *line, const char *want)
{
	fy_generic_sized_string in = { .data = want, .size = strlen(want) };
	struct run r;
	fy_generic map, v;
	const char *key;

	run_line(f, &r, surface, line, false);
	if (r.rc)
		fprintf(stderr, "'%s': %s\n", line, r.err ? r.err : "");
	FYAI_TCHECK(!r.rc);
	map = fy_parse(f->gb, in, FYOPPF_DISABLE_DIRECTORY |
		       FYOPPF_MODE_YAML_1_2 | FYOPPF_INPUT_TYPE_STRING, NULL);
	FYAI_TCHECK(fy_is_mapping(map));
	if (fy_len(map) != fy_len(r.p.args))
		fprintf(stderr, "'%s': %zu arguments\n", line,
			(size_t)fy_len(r.p.args));
	FYAI_TCHECK(fy_len(map) == fy_len(r.p.args));
	fy_foreach_key_value(key, v, map) {
		if (!fy_equal(fy_get(r.p.args, key, fy_invalid), v))
			fprintf(stderr, "'%s': argument %s differs\n", line,
				key);
		FYAI_TCHECK(fy_equal(fy_get(r.p.args, key, fy_invalid), v));
	}
	run_done(&r);
}

/* @line fails and the diagnostic holds @want. */
static void expect_error(struct fixture *f, enum fyai_cmd_surface surface,
			 const char *line, const char *want)
{
	struct run r;

	run_line(f, &r, surface, line, false);
	if (r.rc != -1 || !r.err || !strstr(r.err, want))
		fprintf(stderr, "'%s': rc %d, '%s'\n", line, r.rc,
			r.err ? r.err : "");
	FYAI_TCHECK(r.rc == -1);
	FYAI_TCHECK(r.err && strstr(r.err, want));
	run_done(&r);
}

int cmdparse_options(void)
{
	struct fixture f;
	struct run r;

	fixture_open(&f);
	expect_args(&f, FYAI_CMD_CLI, "box open red",
		    "{name: red, times: 1}");
	expect_args(&f, FYAI_CMD_CLI, "box open --times 3 red",
		    "{name: red, times: 3}");
	expect_args(&f, FYAI_CMD_CLI, "box open red --times=0x3",
		    "{name: red, times: 3}");
	expect_args(&f, FYAI_CMD_CLI, "box open -t3 red",
		    "{name: red, times: 3}");
	expect_args(&f, FYAI_CMD_CLI, "box open -t 3 red",
		    "{name: red, times: 3}");
	/* Short flags join, and the last one can take the value. */
	expect_args(&f, FYAI_CMD_CLI, "box open -ft4 red",
		    "{name: red, times: 4, force: true}");
	expect_args(&f, FYAI_CMD_CLI, "box open -ft 4 red",
		    "{name: red, times: 4, force: true}");
	expect_args(&f, FYAI_CMD_CLI, "box open --color red",
		    "{name: red, times: 1, color: true}");
	expect_args(&f, FYAI_CMD_CLI, "box open --no-color red",
		    "{name: red, times: 1, color: false}");
	expect_args(&f, FYAI_CMD_CLI, "box open --force=off red",
		    "{name: red, times: 1, force: false}");
	expect_args(&f, FYAI_CMD_CLI, "box open --force=yes red",
		    "{name: red, times: 1, force: true}");
	expect_args(&f, FYAI_CMD_CLI, "box open --force=0 --secret red",
		    "{name: red, times: 1, force: false, secret: true}");
	expect_args(&f, FYAI_CMD_CLI, "box open --ratio=0.5 red",
		    "{name: red, times: 1, ratio: 0.5}");
	expect_args(&f, FYAI_CMD_CLI,
		    "box open --out-dir /d --Odd-Name=v red",
		    "{name: red, times: 1, out_dir: /d, odd: v}");
	expect_args(&f, FYAI_CMD_CLI, "box open --out-dir= red",
		    "{name: red, times: 1, out_dir: ''}");
	expect_args(&f, FYAI_CMD_CLI, "box open --remote h red",
		    "{name: red, times: 1, remote: h}");
	/* "--" ends the options; a lone "-" is a word. */
	expect_args(&f, FYAI_CMD_CLI, "box open -- --force",
		    "{name: --force, times: 1}");
	expect_args(&f, FYAI_CMD_CLI, "box open -", "{name: '-', times: 1}");
	/* The values of a repeated option collect. */
	expect_args(&f, FYAI_CMD_CLI, "box open -g a --tag b -gc red",
		    "{name: red, times: 1, tag: [a, b, c]}");

	run_line(&f, &r, FYAI_CMD_CLI, "box open red", false);
	FYAI_TCHECK(!r.rc && r.p.format == FYAI_CMD_OUT_MARKDOWN && !r.p.help);
	FYAI_TCHECK(member_is(r.p.def, "command", "open"));
	FYAI_TCHECK(!strcmp(r.p.path, "box open") && !r.err);
	run_done(&r);
	run_line(&f, &r, FYAI_CMD_CLI, "box open --output json red", false);
	FYAI_TCHECK(!r.rc && r.p.format == FYAI_CMD_OUT_JSON);
	run_done(&r);
	run_line(&f, &r, FYAI_CMD_CLI, "box open --output=yaml red", false);
	FYAI_TCHECK(!r.rc && r.p.format == FYAI_CMD_OUT_YAML);
	run_done(&r);
	run_line(&f, &r, FYAI_CMD_CLI, "box open --output=markdown red", false);
	FYAI_TCHECK(!r.rc && r.p.format == FYAI_CMD_OUT_MARKDOWN);
	FYAI_TCHECK(!fy_is_valid(fy_get(r.p.args, "output", fy_invalid)));
	run_done(&r);

	/* Help needs no required argument and sets no default. */
	run_line(&f, &r, FYAI_CMD_CLI, "box open --help", false);
	FYAI_TCHECK(!r.rc && r.p.help && !fy_len(r.p.args));
	run_done(&r);
	run_line(&f, &r, FYAI_CMD_SESSION, "box open -h", false);
	FYAI_TCHECK(!r.rc && r.p.help);
	run_done(&r);
	fixture_close(&f);
	return 0;
}

int cmdparse_option_errors(void)
{
	struct fixture f;

	fixture_open(&f);
	/* A diagnostic names the command and ends with its usage. */
	expect_error(&f, FYAI_CMD_CLI, "box open",
		     "box open: NAME is required; usage: fyai box open [-t N]");
	expect_error(&f, FYAI_CMD_SESSION, "box open",
		     "usage: /box open");
	expect_error(&f, FYAI_CMD_CLI, "box open --zz=1 red",
		     "unknown option '--zz';");
	expect_error(&f, FYAI_CMD_CLI, "box open --no-force red",
		     "unknown option '--no-force'");
	expect_error(&f, FYAI_CMD_CLI, "box open --no-zz red",
		     "unknown option '--no-zz'");
	/* A positional has no long option. */
	expect_error(&f, FYAI_CMD_CLI, "box open --name x",
		     "unknown option '--name'");
	expect_error(&f, FYAI_CMD_SESSION, "box open --remote h red",
		     "unknown option '--remote'");
	expect_error(&f, FYAI_CMD_CLI, "box open -z red",
		     "unknown option '-z'");
	expect_error(&f, FYAI_CMD_CLI, "box open -fz red",
		     "unknown option '-z'");
	expect_error(&f, FYAI_CMD_CLI, "box open red --times",
		     "--times needs a value");
	expect_error(&f, FYAI_CMD_CLI, "box open red -t",
		     "-t needs a value");
	expect_error(&f, FYAI_CMD_CLI, "box open -tx red",
		     "-t needs a value");
	expect_error(&f, FYAI_CMD_CLI, "box open --times=x red",
		     "--times: invalid value 'x'");
	expect_error(&f, FYAI_CMD_CLI, "box open --times= red",
		     "--times: invalid value ''");
	expect_error(&f, FYAI_CMD_CLI, "box open --times=3x red",
		     "--times: invalid value '3x'");
	expect_error(&f, FYAI_CMD_CLI,
		     "box open --times=99999999999999999999 red",
		     "--times: invalid value");
	expect_error(&f, FYAI_CMD_CLI, "box open --ratio=x red",
		     "--ratio: invalid value 'x'");
	expect_error(&f, FYAI_CMD_CLI, "box open --ratio= red",
		     "--ratio: invalid value ''");
	expect_error(&f, FYAI_CMD_CLI, "box open --ratio=1e999 red",
		     "--ratio: invalid value");
	expect_error(&f, FYAI_CMD_CLI, "box open --force=maybe red",
		     "--force: invalid value 'maybe'");
	expect_error(&f, FYAI_CMD_CLI, "box open -t1 --times 2 red",
		     "--times is given more than once");
	expect_error(&f, FYAI_CMD_CLI, "box open --times 2 -t1 red",
		     "-t is given more than once");
	expect_error(&f, FYAI_CMD_CLI, "box open -ff red",
		     "-f is given more than once");
	expect_error(&f, FYAI_CMD_CLI, "box open red blue",
		     "unexpected argument 'blue'");
	expect_error(&f, FYAI_CMD_CLI, "box open --output xml red",
		     "--output takes markdown, json, or yaml");
	expect_error(&f, FYAI_CMD_CLI, "box open red --output",
		     "--output takes markdown, json, or yaml");
	expect_error(&f, FYAI_CMD_SESSION, "box open --output json red",
		     "unknown option '--output'");
	/* A required option is named as an option. */
	expect_error(&f, FYAI_CMD_CLI, "sum 1 2 --remote r",
		     "--who is required");
	expect_error(&f, FYAI_CMD_CLI, "sum 1 2 --who w",
		     "--remote is required");
	/* A requirement of another surface does not apply. */
	expect_args(&f, FYAI_CMD_SESSION, "sum 1 2 --who w",
		    "{nums: [1, 2], who: w}");
	fixture_close(&f);
	return 0;
}

int cmdparse_constraints(void)
{
	struct fixture f;
	struct run r;
	char line[600];
	size_t len, i;

	fixture_open(&f);
	expect_error(&f, FYAI_CMD_CLI, "box open --times 0 red",
		     "times: 0 < minimum 1");
	expect_error(&f, FYAI_CMD_CLI, "box open --times 10 red",
		     "times: 10 > maximum 9");
	expect_args(&f, FYAI_CMD_CLI, "box open --times 9 red",
		    "{name: red, times: 9}");
	expect_error(&f, FYAI_CMD_CLI, "box open --ratio=-0.5 red",
		     "ratio: -0.5 < minimum 0");
	expect_error(&f, FYAI_CMD_CLI, "box open --ratio=1.5 red",
		     "ratio: 1.5 > maximum 1");
	expect_error(&f, FYAI_CMD_CLI, "box open --mode=medium red",
		     "mode: not in enum");
	expect_args(&f, FYAI_CMD_CLI, "box open --mode=slow red",
		    "{name: red, times: 1, mode: slow}");
	/* The length counts characters, not bytes. */
	expect_error(&f, FYAI_CMD_CLI, "box open --label \xc3\xa9 red",
		     "label: string length 1 < minLength 2");
	expect_args(&f, FYAI_CMD_CLI, "box open --label \xc3\xa9x red",
		    "{name: red, times: 1, label: \xc3\xa9x}");
	expect_error(&f, FYAI_CMD_CLI, "box open -g ab -g C1 red",
		     "tag: does not match pattern '^[a-z]+$'");
	expect_error(&f, FYAI_CMD_CLI, "box open --broken x red",
		     "broken: invalid pattern '('");
	/* The problems of one line are joined. */
	expect_error(&f, FYAI_CMD_CLI,
		     "box open --times 0 --mode no red",
		     "times: 0 < minimum 1; mode: not in enum");

	expect_error(&f, FYAI_CMD_SESSION, "sum 1 --who w",
		     "nums: array length 1 < minItems 2");
	expect_error(&f, FYAI_CMD_SESSION, "sum 1 101 --who w",
		     "nums: 101 > maximum 100");
	expect_error(&f, FYAI_CMD_SESSION, "sum 1 x --who w",
		     "VALUE: invalid value 'x'");

	/* A long list of problems is cut, not lost. */
	len = (size_t)snprintf(line, sizeof(line), "sum --who w");
	for (i = 0; i < 60; i++)
		len += (size_t)snprintf(line + len, sizeof(line) - len,
					" 101");
	run_line(&f, &r, FYAI_CMD_SESSION, line, false);
	FYAI_TCHECK(r.rc == -1 && r.err);
	FYAI_TCHECK(strstr(r.err, "nums: 101 > maximum 100; nums: 101"));
	FYAI_TCHECK(strstr(r.err, "; usage: /sum"));
	FYAI_TCHECK(strlen(r.err) < 800);
	run_done(&r);
	fixture_close(&f);
	return 0;
}

static bool rest_is(const struct run *r, const char *want)
{
	return !r->rc && member_is(r->p.args, "text", want);
}

int cmdparse_rest(void)
{
	struct fixture f;
	struct run r;

	fixture_open(&f);
	/* With the line and its offsets the text is kept as typed. */
	run_line(&f, &r, FYAI_CMD_SESSION, "note -l say  'a b'  -x  ", true);
	FYAI_TCHECK(rest_is(&r, "say  'a b'  -x"));
	FYAI_TCHECK(fy_get(r.p.args, "loud", false));
	run_done(&r);
	/* Without them the words are joined. */
	run_line(&f, &r, FYAI_CMD_CLI, "note say  'a b' --help -l", false);
	FYAI_TCHECK(rest_is(&r, "say a b --help -l"));
	FYAI_TCHECK(!r.p.help && !fy_is_valid(fy_get(r.p.args, "loud",
						     fy_invalid)));
	run_done(&r);
	run_line(&f, &r, FYAI_CMD_CLI, "note -- -l", false);
	FYAI_TCHECK(rest_is(&r, "-l"));
	run_done(&r);
	run_line(&f, &r, FYAI_CMD_CLI, "note ''", false);
	FYAI_TCHECK(rest_is(&r, ""));
	run_done(&r);
	/* A line with no offsets is not used. */
	run_line(&f, &r, FYAI_CMD_CLI, "note a  b", false);
	fyai_diag_reset(f.diag);
	r.rc = fyai_cmd_parse(f.reg, f.diag, f.gb, FYAI_CMD_CLI, (size_t)r.n,
			      (const char *const *)r.words, "note a  b", NULL,
			      &r.p);
	FYAI_TCHECK(rest_is(&r, "a b"));
	run_done(&r);
	expect_error(&f, FYAI_CMD_CLI, "note", "TEXT is required");
	fixture_close(&f);
	return 0;
}

int cmdparse_arrays(void)
{
	struct fixture f;
	struct run r;

	fixture_open(&f);
	/* A rest array that stands first leaves leading options. */
	expect_args(&f, FYAI_CMD_CLI, "exec -v ls -v --help",
		    "{verbose: true, argv: [ls, -v, --help]}");
	expect_args(&f, FYAI_CMD_CLI, "exec -- -v x", "{argv: [-v, x]}");
	expect_args(&f, FYAI_CMD_CLI, "exec ls --", "{argv: [ls, --]}");
	expect_args(&f, FYAI_CMD_CLI, "exec", "{}");
	expect_error(&f, FYAI_CMD_CLI, "exec -q ls", "unknown option '-q'");
	run_line(&f, &r, FYAI_CMD_CLI, "exec --help", false);
	FYAI_TCHECK(!r.rc && r.p.help);
	run_done(&r);

	/* One after another positional forwards every word. */
	expect_args(&f, FYAI_CMD_CLI, "wrap /d 1 -2", "{dir: /d, argv: [1, -2]}");
	expect_args(&f, FYAI_CMD_CLI, "wrap /d -- 3", "{dir: /d, argv: [3]}");
	expect_args(&f, FYAI_CMD_CLI, "wrap /d", "{dir: /d}");
	/* A forwarded word of the wrong type fails. */
	run_line(&f, &r, FYAI_CMD_CLI, "wrap /d x", false);
	FYAI_TCHECK(r.rc == -1);
	run_done(&r);

	/* A positional array takes words with options between them. */
	expect_args(&f, FYAI_CMD_CLI, "pick apple -d banana",
		    "{items: [apple, banana], deep: true}");
	expect_error(&f, FYAI_CMD_CLI, "pick apple kiwi",
		     "items: not in enum");
	/* The items of a boolean array are the boolean words. */
	expect_args(&f, FYAI_CMD_SESSION,
		    "sum 5 6 --who w --flags on --flags no --flags 1",
		    "{nums: [5, 6], who: w, flags: [true, false, true]}");
	expect_error(&f, FYAI_CMD_SESSION, "sum 5 6 --who w --flags=2",
		     "--flags: invalid value '2'");
	fixture_close(&f);
	return 0;
}

int cmdparse_commands(void)
{
	struct fixture f;
	struct run r;

	fixture_open(&f);
	expect_error(&f, FYAI_CMD_CLI, "nothing here",
		     "unknown command 'nothing'");
	expect_error(&f, FYAI_CMD_CLI, "", "unknown command ''");
	expect_error(&f, FYAI_CMD_CLI, "quit", "unknown command 'quit'");
	expect_error(&f, FYAI_CMD_CLI, "auth",
		     "auth: a subcommand is required; usage: fyai auth");
	expect_error(&f, FYAI_CMD_CLI, "auth openai 1 zz",
		     "auth: unknown subcommand 'zz'");
	run_line(&f, &r, FYAI_CMD_CLI, "auth --help", false);
	FYAI_TCHECK(!r.rc && r.p.help && !strcmp(r.p.path, "auth"));
	run_done(&r);
	run_line(&f, &r, FYAI_CMD_CLI, "auth openai 1 zz -h", false);
	FYAI_TCHECK(!r.rc && r.p.help && !r.err);
	run_done(&r);

	expect_args(&f, FYAI_CMD_SESSION, "bo red", "{name: red, times: 1}");
	expect_args(&f, FYAI_CMD_CLI, "box red -f",
		    "{name: red, times: 1, force: true}");
	expect_args(&f, FYAI_CMD_CLI, "box -a", "{all: true}");
	expect_args(&f, FYAI_CMD_CLI, "box ls x", "{filter: x}");
	fixture_close(&f);
	return 0;
}

int cmdparse_groups(void)
{
	/* A group inside a group, each with arguments of its own. */
	static const char nested[] =
		"commands:\n"
		"- command: a\n"
		"  arguments:\n"
		"    properties:\n"
		"      one: {type: string, x-fy-positional: 0}\n"
		"  commands:\n"
		"  - command: b\n"
		"    arguments:\n"
		"      properties:\n"
		"        two: {type: integer, x-fy-positional: 0, maximum: 5}\n"
		"    commands:\n"
		"    - command: c\n";
	struct fixture f;
	struct run r;

	fixture_open_text(&f, nested);
	expect_args(&f, FYAI_CMD_CLI, "a x b 2 c", "{one: x, two: 2}");
	expect_error(&f, FYAI_CMD_CLI, "a x b 7 c", "two: 7 > maximum 5");
	fixture_close(&f);

	fixture_open(&f);
	/* The arguments of the group join those of the command. */
	expect_args(&f, FYAI_CMD_CLI, "auth openai 4 login bob",
		    "{provider: openai, slot: 4, region: eu, account: bob}");
	expect_args(&f, FYAI_CMD_CLI, "auth logout", "{region: eu}");
	/* The group is checked against its own schema. */
	expect_error(&f, FYAI_CMD_CLI, "auth bogus login",
		     "auth login: provider: not in enum");
	expect_error(&f, FYAI_CMD_CLI, "auth openai x login",
		     "auth login: invalid value 'x'");
	run_line(&f, &r, FYAI_CMD_CLI, "auth bogus login --help", false);
	FYAI_TCHECK(!r.rc && r.p.help);
	run_done(&r);
	fixture_close(&f);
	return 0;
}
