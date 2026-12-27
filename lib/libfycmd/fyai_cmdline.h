/*
 * fyai_cmdline.h - commands that a document defines: lines, parser, completion
 *
 * A definitions document (the registry, @reg in the calls) lists the commands,
 * their subcommands and their arguments as a JSON schema. This library splits
 * a line, finds its command, parses the arguments and completes a word. It
 * does not run a command and reads no data of its caller.
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_CMDLINE_H
#define FYAI_CMDLINE_H

#include <stdbool.h>
#include <stddef.h>

#include <libfyaml/libfyaml-generic.h>
#include <libfyaml/libfyaml-util.h>

struct fyai_diag;

enum fyai_cmd_surface {
	FYAI_CMD_CLI,
	FYAI_CMD_SESSION,
};

enum fyai_cmd_format {
	FYAI_CMD_OUT_MARKDOWN,
	FYAI_CMD_OUT_JSON,
	FYAI_CMD_OUT_YAML,
};

/* ---- definitions --------------------------------------------------------- */

#define FYAI_CMD_MAX_PROPS	64

/* The command that a list of words resolves to. */
struct fyai_cmd_walk {
	fy_generic def;		/* registry storage */
	fy_generic surfaces;	/* effective surfaces of @def */
	char path[256];		/* "branch new" */
	size_t consumed;	/* words that name the command */
	fy_generic group;	/* the group whose default gave @def */
	fy_generic group_surfaces;
	/*
	 * The positional arguments of the groups on the path: a word that
	 * names no subcommand fills the next one ("auth openai login").
	 */
	struct {
		fy_generic group;
		const char *name;	/* registry storage */
		const char *word;	/* the caller's words */
	} gargs[4];
	size_t ngargs;
	fy_generic groups[4];	/* the groups on the path, outermost first */
	size_t ngroups;
	fy_generic last_group;	/* the innermost group on the path */
	long long last_group_pos;	/* its next positional */
};

/* One property of the arguments of a command. */
struct fyai_cmd_prop {
	const char *name;	/* registry storage */
	fy_generic p;
	long long pos;		/* positional index, or -1 for an option */
	bool rest;
	bool repeat;
	bool negate;
	bool hidden;
	bool boolean;
	bool array;
	char lname[64];		/* long option name */
	char sname;		/* short option letter, or 0 */
	char meta[32];
};

struct fyai_cmd_parsed {
	fy_generic def;
	const char *path;
	fy_generic args;
	enum fyai_cmd_format format;
	bool help;
};

const char *fyai_cmd_surface_name(enum fyai_cmd_surface surface)
	FY_EXPORT;
bool fyai_cmd_seq_has(fy_generic seq, const char *word)
	FY_EXPORT;
bool fyai_cmd_def_on(fy_generic def, fy_generic inherited,
		     enum fyai_cmd_surface surface)
	FY_EXPORT;
fy_generic fyai_cmd_def_surfaces(fy_generic def, fy_generic inherited)
	FY_EXPORT;
/*
 * Return the items of @list ordered by their string member @key, in a new
 * array of *@np items. The caller frees it. NULL when allocation fails.
 */
fy_generic *fyai_cmd_defs_sorted(fy_generic list, const char *key, size_t *np)
	FY_EXPORT;
bool fyai_cmd_def_names(fy_generic def, const char *word)
	FY_EXPORT;
/*
 * The command of the list @defs that @word names on @surface. The session
 * also takes a unique prefix of a name. *@hitsp receives the number of
 * prefix matches when there is no exact match.
 */
fy_generic fyai_cmd_def_find(fy_generic defs, fy_generic inherited,
			     const char *word, size_t len,
			     enum fyai_cmd_surface surface, size_t *hitsp)
	FY_EXPORT;
/*
 * Resolve the command that @words names. Only the first @limit words are
 * taken as subcommand words. Returns 0, or -1 when no command matches.
 */
int fyai_cmd_walk(fy_generic reg, enum fyai_cmd_surface surface,
		  size_t nwords, const char *const *words, size_t limit,
		  struct fyai_cmd_walk *w)
	FY_EXPORT;
/* Fill @props with the properties of @def on @surface; returns the count. */
int fyai_cmd_props(fy_generic def, enum fyai_cmd_surface surface,
		   struct fyai_cmd_prop *props, size_t max)
	FY_EXPORT;
void fyai_cmd_long_name(const char *name, char *buf, size_t size)
	FY_EXPORT;
struct fyai_cmd_prop *fyai_cmd_prop_positional(struct fyai_cmd_prop *props,
					       int n, long long pos)
	FY_EXPORT;
/* The usage line of @def at @path on @surface, allocated. */
char *fyai_cmd_usage(fy_generic def, const char *path,
		     enum fyai_cmd_surface surface)
	FY_EXPORT;

/* ---- the parser ---------------------------------------------------------- */

/*
 * Parse @words into @out, whose strings and arguments live in @gb. @line and
 * @offs, when given, are the line and the start of each word in it, for an
 * argument that takes the rest of the line. Returns 0, or -1 with the cause
 * raised in @diag.
 */
int fyai_cmd_parse(fy_generic reg, struct fyai_diag *diag,
		   struct fy_generic_builder *gb,
		   enum fyai_cmd_surface surface, size_t nwords,
		   const char *const *words, const char *line,
		   const size_t *offs, struct fyai_cmd_parsed *out)
	FY_EXPORT;

/* ---- a slash line, after the '/' ----------------------------------------- */

/*
 * Split @line into words with the quoting rules of a shell: blanks separate,
 * single quotes are literal, double quotes and a backslash escape. *@wordsp
 * and *@offsp (the start of each word in @line) are allocated; free them with
 * free(). A line that ends in a blank, or in an open quote, ends in an empty
 * word when @partial is set. Returns the word count, or -1.
 */
int fyai_cmd_split(const char *line, bool partial, char ***wordsp,
		   size_t **offsp)
	FY_EXPORT;
void fyai_cmd_split_free(char **words, int n, size_t *offs)
	FY_EXPORT;

/* The definition of the command that @line names, or fy_invalid. */
fy_generic fyai_cmd_line_lookup(fy_generic reg, const char *line)
	FY_EXPORT;
/* True if @name (@len bytes) is exactly a slash command. */
bool fyai_cmd_line_exact(fy_generic reg, const char *name, size_t len)
	FY_EXPORT;
/* The number of slash commands that @name prefixes. */
size_t fyai_cmd_line_prefix(fy_generic reg, const char *name, size_t len)
	FY_EXPORT;
/* True when the command of @line has `ends_session`. */
bool fyai_cmd_line_ends(fy_generic reg, const char *line)
	FY_EXPORT;
/* True when the command of @line has `status`. */
bool fyai_cmd_line_is_status(fy_generic reg, const char *line)
	FY_EXPORT;
/* True when the `while_busy` of the command lets @line run beside other work. */
bool fyai_cmd_line_immediate(fy_generic reg, const char *line)
	FY_EXPORT;

/* ---- completion ---------------------------------------------------------- */

enum fyai_cmd_directive {
	FYAI_CMD_COMPLETE_NOSPACE	= 1u << 0,	/* do not add a space */
	FYAI_CMD_COMPLETE_FILES		= 1u << 1,	/* the shell lists files */
	FYAI_CMD_COMPLETE_DIRS		= 1u << 2,	/* the shell lists directories */
};

typedef void (*fyai_cmd_candidate_fn)(void *arg, const char *value,
				      const char *description);

/* One completion that runs. */
struct fyai_cmd_completion;

/* The candidates that the definitions cannot give. Each call can be NULL. */
struct fyai_cmd_complete_ops {
	/*
	 * The candidates of the completion kind @kind of an argument. @prev is
	 * the value of the argument before it, or NULL.
	 */
	void (*kind)(void *user, struct fyai_cmd_completion *c,
		     const char *kind, const char *prev);
	/* More words that a session line can start with. */
	void (*commands)(void *user, struct fyai_cmd_completion *c);
	/* The completion could not collect its words. */
	void (*failed)(void *user);
};

/* Offer @value; one that does not start with the partial word is dropped. */
void fyai_cmd_completion_add(struct fyai_cmd_completion *c, const char *value,
			     const char *description)
	FY_EXPORT;
void fyai_cmd_completion_directive(struct fyai_cmd_completion *c,
				   unsigned int directives)
	FY_EXPORT;
enum fyai_cmd_surface
fyai_cmd_completion_surface(const struct fyai_cmd_completion *c)
	FY_EXPORT;
const char *fyai_cmd_completion_partial(const struct fyai_cmd_completion *c)
	FY_EXPORT;
/* The words that an array argument took before the partial one. */
const char *const *
fyai_cmd_completion_given(const struct fyai_cmd_completion *c, size_t *countp)
	FY_EXPORT;
/* The definition of the command being completed, or fy_invalid. */
fy_generic fyai_cmd_completion_def(const struct fyai_cmd_completion *c)
	FY_EXPORT;

/*
 * Complete the last word of @words (@nwords >= 1; the last word can be
 * empty). On the CLI surface words[0] is the first word after the program
 * name. Returns the directives.
 */
unsigned int fyai_cmd_complete_words(fy_generic reg,
				     const struct fyai_cmd_complete_ops *ops,
				     void *user,
				     enum fyai_cmd_surface surface,
				     size_t nwords, const char *const *words,
				     fyai_cmd_candidate_fn add, void *arg)
	FY_EXPORT;
/*
 * Complete a session input line @buf that starts with '/'. Each candidate is
 * the whole line with the last word replaced.
 */
void fyai_cmd_complete_line(fy_generic reg,
			    const struct fyai_cmd_complete_ops *ops, void *user,
			    const char *buf, fyai_cmd_candidate_fn add,
			    void *arg)
	FY_EXPORT;
/*
 * The byte offset in the session line @buf of the word that
 * fyai_cmd_complete_line() replaces, or 0 when it completes nothing.
 */
size_t fyai_cmd_session_word(const char *buf)
	FY_EXPORT;
/*
 * The words that name the commands and topics. After the @npath words of
 * @path, the subcommands of the group that they name.
 */
void fyai_cmd_complete_help_topics(fy_generic reg,
				   const char *const *path, size_t npath,
				   const char *partial,
				   fyai_cmd_candidate_fn add, void *arg)
	FY_EXPORT;

#endif
