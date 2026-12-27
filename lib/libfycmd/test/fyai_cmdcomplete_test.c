/*
 * fyai_cmdcomplete_test.c - completion, help topics and slash lines
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#include "fyai_cmd_fixture.h"
#include "fyai_test_registry.h"

FYAI_TEST_ENTRY(cmdcomplete, commands, cmdcomplete_commands)
FYAI_TEST_ENTRY(cmdcomplete, subcommands, cmdcomplete_subcommands)
FYAI_TEST_ENTRY(cmdcomplete, options, cmdcomplete_options)
FYAI_TEST_ENTRY(cmdcomplete, values, cmdcomplete_values)
FYAI_TEST_ENTRY(cmdcomplete, globals, cmdcomplete_globals)
FYAI_TEST_ENTRY(cmdcomplete, session, cmdcomplete_session)
FYAI_TEST_ENTRY(cmdcomplete, help_topics, cmdcomplete_help_topics)
FYAI_TEST_ENTRY(cmdcomplete, too_many, cmdcomplete_too_many)
FYAI_TEST_ENTRY(cmdline, words, cmdline_words)
FYAI_TEST_ENTRY(cmdline, lines, cmdline_lines)

/* The candidates, and what the callbacks were told. */
struct seen {
	char text[1024];	/* "value;" of each candidate */
	char desc[1024];	/* "description;" or "-;" */
	char calls[512];	/* "kind:prev:partial:command:given..;" */
	enum fyai_cmd_surface surface;
	int failed;
};

static __attribute__((format(printf, 3, 4)))
void append(char *buf, size_t size, const char *fmt, ...)
{
	size_t len = strlen(buf);
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(buf + len, size - len, fmt, ap);
	va_end(ap);
}

static void collect(void *arg, const char *value, const char *desc)
{
	struct seen *s = arg;

	append(s->text, sizeof(s->text), "%s;", value);
	append(s->desc, sizeof(s->desc), "%s;", desc ? desc : "-");
}

static void on_kind(void *user, struct fyai_cmd_completion *c,
		    const char *kind, const char *prev)
{
	struct seen *s = user;
	const char *const *given;
	fy_generic def;
	size_t n, i;
	fy_generic name;

	def = fyai_cmd_completion_def(c);
	s->surface = fyai_cmd_completion_surface(c);
	append(s->calls, sizeof(s->calls), "%s:%s:%s:", kind,
	       prev ? prev : "-", fyai_cmd_completion_partial(c));
	if (fy_is_valid(def)) {
		name = fy_get(def, "command", fy_invalid);

		append(s->calls, sizeof(s->calls), "%s:", fy_castp(&name, ""));
	} else {
		append(s->calls, sizeof(s->calls), "-:");
	}
	given = fyai_cmd_completion_given(c, &n);
	for (i = 0; i < n; i++)
		append(s->calls, sizeof(s->calls), "%s,", given[i]);
	append(s->calls, sizeof(s->calls), ";");

	if (!strcmp(kind, "filter")) {
		fyai_cmd_completion_add(c, "one", "first");
		fyai_cmd_completion_add(c, NULL, NULL);
		fyai_cmd_completion_add(c, "other", NULL);
	} else if (!strcmp(kind, "left")) {
		fyai_cmd_completion_add(c, "dir/", NULL);
	} else if (!strcmp(kind, "right")) {
		fyai_cmd_completion_add(c, "key=", NULL);
	} else if (!strcmp(kind, "how")) {
		fyai_cmd_completion_directive(c, FYAI_CMD_COMPLETE_FILES);
		fyai_cmd_completion_directive(c, FYAI_CMD_COMPLETE_DIRS);
	}
}

static void on_commands(void *user, struct fyai_cmd_completion *c)
{
	(void)user;
	fyai_cmd_completion_add(c, "skill", "a skill");
}

static void on_failed(void *user)
{
	((struct seen *)user)->failed++;
}

/*
 * Complete the words of @line (split as session input is) on @surface, and
 * check the candidates. Returns the directives.
 */
static unsigned int expect(const struct fixture *f, struct seen *s,
			   enum fyai_cmd_surface surface, const char *line,
			   const char *want)
{
	const struct fyai_cmd_complete_ops ops = {
		.kind = on_kind,
		.commands = on_commands,
		.failed = on_failed,
	};
	unsigned int dir;
	char **words;
	size_t *offs;
	int n;

	memset(s, 0, sizeof(*s));
	n = fyai_cmd_split(line, true, &words, &offs);
	FYAI_TCHECK(n > 0);
	dir = fyai_cmd_complete_words(f->reg, &ops, s, surface, (size_t)n,
				      (const char *const *)words, collect, s);
	if (strcmp(s->text, want))
		fprintf(stderr, "'%s': '%s'\n", line, s->text);
	FYAI_TCHECK(!strcmp(s->text, want));
	FYAI_TCHECK(!s->failed);
	fyai_cmd_split_free(words, n, offs);
	return dir;
}

#define CLI_COMMANDS \
	"auth;bench;box;cfg;exec;note;pair;pick;serve;sum;wrap;"

int cmdcomplete_commands(void)
{
	const char *const word[] = { "" };
	struct fixture f;
	struct seen s;
	unsigned int dir;

	fixture_open(&f);
	/* Sorted, with no hidden command and none of the other surface. */
	dir = expect(&f, &s, FYAI_CMD_CLI, "", CLI_COMMANDS);
	FYAI_TCHECK(!dir);
	FYAI_TCHECK(!strncmp(s.desc, "Accounts;Benchmarks;Boxes;", 26));
	/* A session has the aliases and the words of the caller. */
	expect(&f, &s, FYAI_CMD_SESSION, "",
	       "auth;bench;box;bye;cfg;exec;note;pair;pick;quit;sum;wrap;"
	       "skill;");
	expect(&f, &s, FYAI_CMD_SESSION, "b", "bench;box;bye;");
	expect(&f, &s, FYAI_CMD_SESSION, "sk", "skill;");
	expect(&f, &s, FYAI_CMD_CLI, "zz", "");

	/* No words, no definitions, or no callbacks. */
	memset(&s, 0, sizeof(s));
	dir = fyai_cmd_complete_words(f.reg, NULL, NULL, FYAI_CMD_CLI, 0, word,
				      collect, &s);
	FYAI_TCHECK(!dir && !*s.text);
	dir = fyai_cmd_complete_words(fy_invalid, NULL, NULL, FYAI_CMD_CLI, 1,
				      word, collect, &s);
	FYAI_TCHECK(!dir && !*s.text);
	(void)fyai_cmd_complete_words(f.reg, NULL, NULL, FYAI_CMD_SESSION, 1,
				      word, collect, &s);
	FYAI_TCHECK(strstr(s.text, "wrap;") && !strstr(s.text, "skill"));
	/* An unknown command completes nothing. */
	expect(&f, &s, FYAI_CMD_CLI, "zz ", "");
	fixture_close(&f);
	return 0;
}

int cmdcomplete_subcommands(void)
{
	struct fixture f;
	struct seen s;

	fixture_open(&f);
	/* A group with a default: subcommands, then the default's values. */
	expect(&f, &s, FYAI_CMD_CLI, "box ", "list;ls;open;web;one;other;");
	FYAI_TCHECK(!strcmp(s.calls, "filter:-::list:;"));
	expect(&f, &s, FYAI_CMD_SESSION, "box ", "list;ls;open;one;other;");
	expect(&f, &s, FYAI_CMD_CLI, "box o", "open;one;other;");
	FYAI_TCHECK(!strncmp(s.desc, "Open a box;first;", 17));
	/* An option is only of the default command. */
	expect(&f, &s, FYAI_CMD_CLI, "box -", "--all;--output;--help;");

	/* A group with no default: subcommands and its next positional. */
	expect(&f, &s, FYAI_CMD_CLI, "auth ", "login;logout;openai;acme;");
	expect(&f, &s, FYAI_CMD_CLI, "auth openai ", "login;logout;");
	expect(&f, &s, FYAI_CMD_CLI, "auth openai 1 ", "login;logout;");
	/* A word it cannot place ends the completion. */
	expect(&f, &s, FYAI_CMD_CLI, "auth openai 1 zz ", "");
	expect(&f, &s, FYAI_CMD_CLI, "auth openai login ", "");
	FYAI_TCHECK(!strcmp(s.calls, "account:-::login:;"));
	fixture_close(&f);
	return 0;
}

int cmdcomplete_options(void)
{
	struct fixture f;
	struct seen s;

	fixture_open(&f);
	/* Every visible option, --output on the CLI, and --help. */
	expect(&f, &s, FYAI_CMD_CLI, "box open -",
	       "--times;--ratio;--force;--color;--tag;--label;--mode;--broken;"
	       "--out-dir;--Odd-Name;--remote;--output;--help;");
	FYAI_TCHECK(strstr(s.desc, "how often;"));
	expect(&f, &s, FYAI_CMD_SESSION, "box open --o", "--out-dir;");
	expect(&f, &s, FYAI_CMD_SESSION, "box open --h", "--help;");
	/* A given option is not offered again; a repeated one is. */
	expect(&f, &s, FYAI_CMD_SESSION,
	       "box open --times 2 -f --tag a --color -",
	       "--ratio;--tag;--label;--mode;--broken;--out-dir;--Odd-Name;"
	       "--help;");
	/* Positionals and unknown options do not stop it. */
	expect(&f, &s, FYAI_CMD_SESSION, "pick apple --zz -",
	       "--deep;--help;");
	/* After "--" a word with a dash is a value. */
	expect(&f, &s, FYAI_CMD_CLI, "box open -- -", "");

	expect(&f, &s, FYAI_CMD_CLI, "box open --output ",
	       "markdown;json;yaml;");
	expect(&f, &s, FYAI_CMD_CLI, "box open --output y", "yaml;");
	expect(&f, &s, FYAI_CMD_CLI, "box open --output json --o",
	       "--out-dir;--output;");
	expect(&f, &s, FYAI_CMD_CLI, "box open --output=j", "");
	/* A session has no --output: it is an option it does not know. */
	expect(&f, &s, FYAI_CMD_SESSION, "box open --output ", "");
	FYAI_TCHECK(!strcmp(s.calls, "box:-::open:;"));
	fixture_close(&f);
	return 0;
}

int cmdcomplete_values(void)
{
	struct fixture f;
	struct seen s;
	unsigned int dir;

	fixture_open(&f);
	expect(&f, &s, FYAI_CMD_SESSION, "box open ", "");
	FYAI_TCHECK(!strcmp(s.calls, "box:-::open:;"));
	FYAI_TCHECK(s.surface == FYAI_CMD_SESSION);
	/* The value of an option: the enum, by long and by short name. */
	expect(&f, &s, FYAI_CMD_CLI, "box open --mode ", "fast;slow;");
	expect(&f, &s, FYAI_CMD_CLI, "box open --mode s", "slow;");
	expect(&f, &s, FYAI_CMD_CLI, "box open -t ", "");
	/* A taken value is not a positional. */
	expect(&f, &s, FYAI_CMD_CLI, "box open --mode fast ", "");
	FYAI_TCHECK(!strcmp(s.calls, "box:fast::open:;"));

	/* The kind of a value gets the value before it. */
	dir = expect(&f, &s, FYAI_CMD_CLI, "pair ", "dir/;");
	FYAI_TCHECK(dir == FYAI_CMD_COMPLETE_NOSPACE);
	FYAI_TCHECK(!strcmp(s.calls, "left:-::pair:;"));
	FYAI_TCHECK(s.surface == FYAI_CMD_CLI);
	dir = expect(&f, &s, FYAI_CMD_CLI, "pair a k", "key=;");
	FYAI_TCHECK(dir == FYAI_CMD_COMPLETE_NOSPACE);
	FYAI_TCHECK(!strcmp(s.calls, "right:a:k:pair:;"));
	dir = expect(&f, &s, FYAI_CMD_CLI, "pair a -H ", "");
	FYAI_TCHECK(dir == (FYAI_CMD_COMPLETE_FILES | FYAI_CMD_COMPLETE_DIRS));
	FYAI_TCHECK(!strcmp(s.calls, "how:a::pair:;"));
	expect(&f, &s, FYAI_CMD_CLI, "pair a b ", "");
	FYAI_TCHECK(!*s.calls);

	/* An array: the enum of its items and the words it has. */
	expect(&f, &s, FYAI_CMD_CLI, "pick ", "apple;banana;");
	FYAI_TCHECK(!strcmp(s.calls, "item:-::pick:;"));
	expect(&f, &s, FYAI_CMD_CLI, "pick apple banana b", "banana;");
	FYAI_TCHECK(!strcmp(s.calls, "item:banana:b:pick:apple,banana,;"));

	/* Nothing follows the start of a rest argument. */
	expect(&f, &s, FYAI_CMD_CLI, "exec ls ", "");
	expect(&f, &s, FYAI_CMD_CLI, "note hello -", "");
	fixture_close(&f);
	return 0;
}

int cmdcomplete_globals(void)
{
	struct fixture f;
	struct seen s;

	fixture_open(&f);
	expect(&f, &s, FYAI_CMD_CLI, "-",
	       "--model;--verbose;--color;--output;--help;");
	FYAI_TCHECK(!strncmp(s.desc, "the model;talk more;;", 21));
	expect(&f, &s, FYAI_CMD_CLI, "-v --m", "--model;");
	expect(&f, &s, FYAI_CMD_CLI, "--color ", "auto;never;");
	expect(&f, &s, FYAI_CMD_CLI, "--color n", "never;");
	expect(&f, &s, FYAI_CMD_CLI, "--model ", "");
	FYAI_TCHECK(!strcmp(s.calls, "model:-::-:;"));
	expect(&f, &s, FYAI_CMD_CLI, "-m ", "");
	FYAI_TCHECK(!strcmp(s.calls, "model:-::-:;"));
	/* A value, a flag, an assignment and an unknown option are skipped. */
	expect(&f, &s, FYAI_CMD_CLI, "--model x -v --color=auto --zz be",
	       "bench;");
	expect(&f, &s, FYAI_CMD_CLI, "-m x box open --mode ", "fast;slow;");
	/* A session line has no global options. */
	expect(&f, &s, FYAI_CMD_SESSION, "--model ", "");
	FYAI_TCHECK(!*s.calls);
	fixture_close(&f);
	return 0;
}

static void line_is(const struct fixture *f, const char *line, const char *want)
{
	const struct fyai_cmd_complete_ops ops = { .kind = on_kind };
	struct seen s;

	memset(&s, 0, sizeof(s));
	fyai_cmd_complete_line(f->reg, &ops, &s, line, collect, &s);
	if (strcmp(s.text, want))
		fprintf(stderr, "'%s': '%s'\n", line, s.text);
	FYAI_TCHECK(!strcmp(s.text, want));
}

int cmdcomplete_session(void)
{
	struct fixture f;
	struct seen s;

	fixture_open(&f);
	line_is(&f, "/b", "/bench ;/box ;/bye ;");
	line_is(&f, "/box o", "/box open ;/box one ;/box other ;");
	line_is(&f, "/box open --mo", "/box open --mode ;");
	/* A path or an assignment gets no space. */
	line_is(&f, "/pair ", "/pair dir/;");
	line_is(&f, "/pair  'a b'   k", "/pair  'a b'   key=;");
	line_is(&f, "box", "");
	line_is(&f, "", "");
	memset(&s, 0, sizeof(s));
	fyai_cmd_complete_line(f.reg, NULL, NULL, NULL, collect, &s);
	FYAI_TCHECK(!*s.text);
	fyai_cmd_complete_line(f.reg, NULL, NULL, "/", collect, &s);
	FYAI_TCHECK(!strncmp(s.text, "/auth ;/bench ;", 15));

	FYAI_TCHECK(fyai_cmd_session_word(NULL) == 0);
	FYAI_TCHECK(fyai_cmd_session_word("box r") == 0);
	FYAI_TCHECK(fyai_cmd_session_word("/") == 1);
	FYAI_TCHECK(fyai_cmd_session_word("/bo") == 1);
	FYAI_TCHECK(fyai_cmd_session_word("/box open ") == 10);
	FYAI_TCHECK(fyai_cmd_session_word("/box open 'a b") == 10);
	fixture_close(&f);
	return 0;
}

static void topics_are(const struct fixture *f, size_t npath,
		       const char *const *path, const char *partial,
		       const char *want, const char *desc)
{
	struct seen s;

	memset(&s, 0, sizeof(s));
	fyai_cmd_complete_help_topics(f->reg, path, npath, partial, collect,
				      &s);
	if (strcmp(s.text, want))
		fprintf(stderr, "topics: '%s'\n", s.text);
	FYAI_TCHECK(!strcmp(s.text, want));
	if (desc)
		FYAI_TCHECK(!strcmp(s.desc, desc));
}

int cmdcomplete_help_topics(void)
{
	const char *const box[] = { "box" };
	const char *const leaf[] = { "box", "open" };
	const char *const unknown[] = { "zz", "open" };
	const char *const alias[] = { "bye" };
	struct fixture f;

	fixture_open(&f);
	/* The commands of both surfaces but no hidden one, then the topics. */
	topics_are(&f, 0, NULL, "",
		   "auth;bench;box;cfg;exec;note;pair;pick;quit;serve;sum;wrap;"
		   "auth-keys;zones;", NULL);
	topics_are(&f, 0, NULL, "au", "auth;auth-keys;",
		   "Accounts;About keys;");
	topics_are(&f, 1, box, "", "list;open;web;",
		   "List boxes;Open a box;Web view;");
	topics_are(&f, 1, box, "o", "open;", NULL);
	topics_are(&f, 2, leaf, "", "", NULL);
	topics_are(&f, 2, unknown, "", "", NULL);
	/* A path names commands, not aliases. */
	topics_are(&f, 1, alias, "", "", NULL);
	fixture_close(&f);
	return 0;
}

/* More properties than the completion holds gives no options. */
int cmdcomplete_too_many(void)
{
	struct fixture f;
	struct seen s;
	char *text;
	size_t len = 0;
	FILE *out;
	int i;

	out = open_memstream(&text, &len);
	FYAI_TCHECK(out);
	fputs("global:\n  arguments:\n    properties:\n", out);
	for (i = 0; i <= FYAI_CMD_MAX_PROPS; i++)
		fprintf(out, "      p%d: {type: boolean}\n", i);
	fputs("commands:\n- command: big\n  arguments:\n    properties:\n",
	      out);
	for (i = 0; i <= FYAI_CMD_MAX_PROPS; i++)
		fprintf(out, "      p%d: {type: boolean}\n", i);
	FYAI_TCHECK(!fclose(out));
	fixture_open_text(&f, text);
	expect(&f, &s, FYAI_CMD_CLI, "-", "--output;--help;");
	expect(&f, &s, FYAI_CMD_CLI, "big -", "");
	expect(&f, &s, FYAI_CMD_SESSION, "big ", "");
	fixture_close(&f);
	free(text);
	return 0;
}

static void split_is(const char *line, bool partial, const char *want)
{
	char **words;
	size_t *offs;
	char got[256] = "";
	int n, i;

	n = fyai_cmd_split(line, partial, &words, &offs);
	FYAI_TCHECK(n >= 0);
	for (i = 0; i < n; i++)
		append(got, sizeof(got), "%zu=%s|", offs[i], words[i]);
	if (strcmp(got, want))
		fprintf(stderr, "split '%s': '%s'\n", line, got);
	FYAI_TCHECK(!strcmp(got, want));
	fyai_cmd_split_free(words, n, offs);
}

int cmdline_words(void)
{
	split_is("", false, "");
	split_is("  \t ", false, "");
	split_is("", true, "0=|");
	split_is(" a\tb\n c ", false, "1=a|3=b|6=c|");
	split_is("a'b c'\"d e\"f", false, "0=ab cd ef|");
	split_is("'' \"\"", false, "0=|3=|");
	/* Single quotes keep a backslash. */
	split_is("'a\\b\"'", false, "0=a\\b\"|");
	/* Double quotes escape only a quote and a backslash. */
	split_is("\"a\\b\\\\c\\\"\"", false, "0=a\\b\\c\"|");
	split_is("\\' \\\\ a\\", false, "0='|3=\\|6=a\\|");
	/* An open quote keeps its text, blanks and all. */
	split_is("x 'a ", false, "0=x|2=a |");
	split_is("x 'a ", true, "0=x|2=a |");
	split_is("x \"", true, "0=x|2=|");
	split_is("x ", true, "0=x|2=|");
	split_is("x 'a' ", true, "0=x|2=a|6=|");
	fyai_cmd_split_free(NULL, 0, NULL);
	return 0;
}

int cmdline_lines(void)
{
	struct fixture f;
	fy_generic def;

	fixture_open(&f);
	def = fyai_cmd_line_lookup(f.reg, "bye now");
	FYAI_TCHECK(member_is(def, "command", "quit"));
	def = fyai_cmd_line_lookup(f.reg, "au\topenai");
	FYAI_TCHECK(member_is(def, "command", "auth"));
	FYAI_TCHECK(!fy_is_valid(fyai_cmd_line_lookup(f.reg, "serve")));
	FYAI_TCHECK(!fy_is_valid(fyai_cmd_line_lookup(f.reg, "")));
	FYAI_TCHECK(!fy_is_valid(fyai_cmd_line_lookup(f.reg, NULL)));
	FYAI_TCHECK(!fy_is_valid(fyai_cmd_line_lookup(fy_invalid, "box")));

	FYAI_TCHECK(fyai_cmd_line_exact(f.reg, "box open", 3));
	FYAI_TCHECK(fyai_cmd_line_exact(f.reg, "debug", 5));
	FYAI_TCHECK(!fyai_cmd_line_exact(f.reg, "serve", 5));
	FYAI_TCHECK(!fyai_cmd_line_exact(f.reg, "box", 2));
	FYAI_TCHECK(fyai_cmd_line_prefix(f.reg, "b", 1) == 2);
	FYAI_TCHECK(fyai_cmd_line_prefix(f.reg, "au", 2) == 1);
	FYAI_TCHECK(fyai_cmd_line_prefix(f.reg, "zz", 2) == 0);
	/* An exact name is not counted as a prefix. */
	FYAI_TCHECK(fyai_cmd_line_prefix(f.reg, "box", 3) == 0);

	FYAI_TCHECK(fyai_cmd_line_ends(f.reg, "bye"));
	FYAI_TCHECK(!fyai_cmd_line_ends(f.reg, "bench"));
	FYAI_TCHECK(!fyai_cmd_line_ends(f.reg, "zz"));
	FYAI_TCHECK(!fyai_cmd_line_ends(f.reg, ""));
	FYAI_TCHECK(fyai_cmd_line_is_status(f.reg, "box red"));
	FYAI_TCHECK(!fyai_cmd_line_is_status(f.reg, "box"));
	FYAI_TCHECK(!fyai_cmd_line_is_status(f.reg, "zz"));
	FYAI_TCHECK(!fyai_cmd_line_is_status(f.reg, " "));

	/* run; bare only with no argument; wait and nothing never. */
	FYAI_TCHECK(fyai_cmd_line_immediate(f.reg, "box open x"));
	FYAI_TCHECK(fyai_cmd_line_immediate(f.reg, "box list"));
	FYAI_TCHECK(fyai_cmd_line_immediate(f.reg, "box"));
	FYAI_TCHECK(!fyai_cmd_line_immediate(f.reg, "box list x"));
	FYAI_TCHECK(!fyai_cmd_line_immediate(f.reg, "box -a"));
	FYAI_TCHECK(!fyai_cmd_line_immediate(f.reg, "auth logout"));
	FYAI_TCHECK(!fyai_cmd_line_immediate(f.reg, "bench"));
	FYAI_TCHECK(!fyai_cmd_line_immediate(f.reg, "zz"));
	FYAI_TCHECK(!fyai_cmd_line_immediate(f.reg, ""));
	fixture_close(&f);
	return 0;
}
