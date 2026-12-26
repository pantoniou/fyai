/*
 * fyai_ask_types.h - the limits and the answers of a set of questions
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_ASK_TYPES_H
#define FYAI_ASK_TYPES_H

#include <stddef.h>

/*
 * The questions of the ask_user tool. One call carries one to four
 * questions. Each has an id, a header, the text, a multi-select flag, and
 * two to four options. A normalized question has these keys:
 *
 *   id, header, question, multi_select,
 *   options: [{id, label, description, preview}]
 *
 * fyai marks a question of its own that approves something with
 * `person: true`. Such a question is answered at a client of the session and
 * never through `fyai_session_answer`, which the model of another session
 * can send.
 *
 * The user can always type an answer of their own instead of an option.
 */
#define FYAI_ASK_QUESTIONS_MAX	4
/*
 * The most questions of one set. A call of the model is limited to
 * FYAI_ASK_QUESTIONS_MAX; a form of an MCP server can have more fields.
 */
#define FYAI_ASK_FORM_MAX	16
#define FYAI_ASK_OPTIONS_MAX	4
#define FYAI_ASK_HEADER_MAX	12

/* What the user chose for one question. */
struct fyai_ask_reply {
	unsigned int selected;	/* bit N is option N */
	char *other;		/* text typed in place of the options, or NULL */
};

/*
 * The settlement of a set of questions: the @n replies, or NULL when nobody
 * answered. The replies are borrowed for the call.
 */
typedef void (*fyai_ask_done_fn)(void *user,
				 const struct fyai_ask_reply *replies, size_t n);

#endif
