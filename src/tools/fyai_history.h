/* SPDX-License-Identifier: MIT */
#ifndef FYAI_HISTORY_H
#define FYAI_HISTORY_H

#include "fyai.h"

/* Which turns of a branch a search looks at. */
enum fyai_history_scope {
	FYAI_HISTORY_EARLIER,	/* before the latest compaction */
	FYAI_HISTORY_CURRENT,	/* since the latest compaction */
	FYAI_HISTORY_ALL,
};

/* Which branches a search looks at. */
enum fyai_history_branches {
	FYAI_HISTORY_SELF,		/* the branch of the session */
	FYAI_HISTORY_DESCENDANTS,	/* the branch and those below it */
};

/* Which messages of a turn a search looks at. */
enum fyai_history_role {
	FYAI_HISTORY_ANY,
	FYAI_HISTORY_USER,
	FYAI_HISTORY_ASSISTANT,
	FYAI_HISTORY_TOOL,
};

#define FYAI_HISTORY_LIMIT_MAX	50

struct fyai_history_query {
	const char *query;	/* words that a turn must all hold */
	int scope;
	int branches;
	int role;
	long long limit;	/* 0 selects the default */
};

/* Each parser gives -1 for an unknown name. NULL or "" gives the default. */
int fyai_history_scope_parse(const char *name);
int fyai_history_branches_parse(const char *name);
int fyai_history_role_parse(const char *name);

/*
 * Search the turns, through their compactions, for the words of the query.
 * Give rows of {branch, turn, where, role, text} in @gb. @turn counts from the
 * oldest turn of its branch, from 0.
 */
int fyai_history_search(struct fyai_ctx *ctx, struct fy_generic_builder *gb,
			const struct fyai_history_query *q, fy_generic *rowsp);

/*
 * Give the messages of turn number @index of @branch (NULL is the branch of
 * the session) as {branch, turn, where, text}.
 */
int fyai_history_read(struct fyai_ctx *ctx, struct fy_generic_builder *gb,
		      const char *branch, long long index,
		      fy_generic *resultp);

typedef bool (*fyai_history_match_fn)(const char *text, void *userdata);

/*
 * Whether @match accepts the text of a turn that is in the context: a turn
 * of the branch since its latest compaction.
 */
bool fyai_history_context_find(struct fyai_ctx *ctx,
			       fyai_history_match_fn match, void *userdata);

#endif
