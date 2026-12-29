/* SPDX-License-Identifier: MIT */
#define FYAI_MODULE FYAIEM_UNKNOWN

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fyai_ask.h"
#include "fyai_asks.h"
#include "fyai_ui.h"
#include "fyai_wait.h"
#include "utils.h"

/* What the component reports into its sink. */
#define fyai_askq_error(_q, _fmt, ...) \
	fyai_diag_type((_q)->diag, FYAIET_ERROR, \
		       (_fmt) , ## __VA_ARGS__)

#define fyai_askq_error_check(_q, _cond, _label, _fmt, ...) \
	fyai_diag_check((_q)->diag, (_cond), _label, (_fmt) , \
			## __VA_ARGS__)

/*
 * A question that waits. It keeps the questions in a builder of its own: the
 * turn that asked them ends before the user answers.
 */
struct fyai_ask_pending {
	struct fyai_ask_pending *next;
	struct fyai_askq *q;
	const char *name;
	struct fy_generic_builder *gb;
	fy_generic questions;
};

/* The queue that this question stands on. */
static inline struct fyai_askq *fyai_ask_pending_askq(const struct fyai_ask_pending *o)
{
	return o->q;
}

static bool asks_name_valid(const char *name)
{
	size_t i;

	if (!name || !*name || strlen(name) > FYAI_ASKS_NAME_MAX)
		return false;
	for (i = 0; name[i]; i++)
		if (!isalnum((unsigned char)name[i]) && !strchr("-/_", name[i]))
			return false;
	return true;
}

static struct fyai_ask_pending *asks_find(struct fyai_askq *q, const char *name)
{
	struct fyai_ask_pending *p;

	for (p = q->asks; p; p = p->next)
		if (!strcmp(p->name, name))
			return p;
	return NULL;
}

static void asks_free(struct fyai_ask_pending *p)
{
	if (!p)
		return;
	fy_generic_builder_destroy(p->gb);
	free(p);
}

/* Take @p off the list of the queue. */
static void asks_unlink(struct fyai_askq *q, struct fyai_ask_pending *p)
{
	struct fyai_ask_pending **pp;

	for (pp = &q->asks; *pp; pp = &(*pp)->next) {
		if (*pp != p)
			continue;
		*pp = p->next;
		return;
	}
}

/* Whether @p is still a question of the queue. */
static bool asks_live(struct fyai_askq *q, const struct fyai_ask_pending *p)
{
	struct fyai_ask_pending *it;

	for (it = q->asks; it; it = it->next)
		if (it == p)
			return true;
	return false;
}

/*
 * What the model is told when the question ends: how, and the answers. This
 * function asks the model nothing; the owner of the loop starts the turn.
 */
static char *asks_report(struct fyai_ask_pending *p,
			 const struct fyai_ask_reply *replies, size_t n)
{
	fy_generic result;
	const char *json;

	if (!replies)
		return strdup(fy_sprintfa("[question '%s' declined]\n%s", p->name,
					  "the user did not provide an answer"));
	result = fyai_ask_result(p->gb, p->questions, replies, n);
	json = fyut_emit_json_string(p->gb, result);
	if (!json)
		return NULL;
	return strdup(fy_sprintfa("[question '%s' answered]\n%s", p->name, json));
}

static void asks_done(void *user, const struct fyai_ask_reply *replies,
		      size_t n)
{
	struct fyai_ask_pending *p = user;
	struct fyai_askq *q = fyai_ask_pending_askq(p);
	char *text;

	if (!asks_live(q, p))
		return;
	text = asks_report(p, replies, n);
	asks_unlink(q, p);
	if (!text) {
		fyai_askq_error(q,
				"ask_user: cannot report the answers of '%s'",
				p->name);
		text = strdup(fy_sprintfa("[question '%s' declined]", p->name));
	}
	asks_free(p);
	if (!text)
		return;
	(void)fyai_event_inject(q->waitq, text);
}

bool fyai_asks_background(fy_generic args)
{
	fy_generic gname = fy_get(args, "name", fy_invalid);

	return fy_get(args, "background", false) ||
	       *fy_castp(&gname, "");
}

/* Write a name for a question that was given none, unused by any open one. */
static void asks_default_name(struct fyai_askq *q, char *buf, size_t size)
{
	do
		snprintf(buf, size, "ask-%u", ++q->seq);
	while (asks_find(q, buf));
}

fy_generic fyai_asks_start(struct fyai_askq *q,
			   struct fy_generic_builder *gb, const char *name,
			   fy_generic questions)
{
	struct fy_generic_builder_cfg cfg = {
		.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED,
	};
	struct fyai_ask_pending *p;
	char made[FYAI_ASKS_NAME_MAX + 1];
	int rc;

	if (!name || !*name) {
		asks_default_name(q, made, sizeof(made));
		name = made;
	}
	if (!asks_name_valid(name))
		return fy_stringf(gb, "tool error: '%s' is not a usable "
				  "question name; use letters, digits, "
				  "'-' or '_'", name);
	if (asks_find(q, name))
		return fy_stringf(gb, "tool error: a question named '%s' "
				  "is already open; use another name", name);
	p = calloc(1, sizeof(*p));
	fyai_askq_error_check(q, p, err_out,
			      "ask_user: cannot keep question '%s'", name);
	p->q = q;
	p->name = fy_gb_intern_string(q->cfg->gb, name);
	fyai_askq_error_check(q, p->name, err_free,
			      "ask_user: cannot keep the name of question '%s'",
			      name);
	p->gb = fy_generic_builder_create(&cfg);
	fyai_askq_error_check(q, p->gb, err_free,
			"ask_user: cannot create the builder of question '%s'",
			name);
	p->questions = fy_gb_internalize(p->gb, questions);
	fyai_askq_error_check(q, fy_is_valid(p->questions), err_free,
			      "ask_user: cannot keep the questions of '%s'",
			      name);
	p->next = q->asks;
	q->asks = p;
	rc = q->open ? q->open(q->hook_data, p->questions, asks_done, p) : -1;
	if (rc) {
		asks_unlink(q, p);
		asks_free(p);
		return fy_value(gb, "tool error: the questions could not be asked");
	}
	return fy_stringf(gb, "[question '%s' asked]\nIt does not hold "
			  "your turn. Keep working; you are told when "
			  "the user has answered. Use wait to hold a "
			  "call for it.", name);

err_free:
	asks_free(p);
err_out:
	return fy_invalid;
}

bool fyai_asks_exists(struct fyai_askq *q, const char *name)
{
	return asks_find(q, name) != NULL;
}

bool fyai_asks_cancel(struct fyai_askq *q, const char *name)
{
	struct fyai_ask_pending *p = asks_find(q, name);

	if (!p)
		return false;
	if (q->close)
		q->close(q->hook_data, p);
	asks_unlink(q, p);
	asks_free(p);
	fyai_waitq_kick(q->waitq);
	return true;
}

fy_generic fyai_asks_rows(struct fyai_askq *q, struct fy_generic_builder *gb)
{
	struct fyai_ask_pending *p;
	fy_generic rows, headers, item;

	rows = fy_sequence(gb);
	for (p = q->asks; p; p = p->next) {
		headers = fy_sequence(gb);
		fy_foreach(item, p->questions)
			headers = fy_append(gb, headers,
					    fy_get(item, "header", fy_invalid));
		rows = fy_append(gb, rows, fy_mapping(gb, "name", p->name,
						      "headers", headers));
	}
	return rows;
}

void fyai_asks_release(struct fyai_askq *q)
{
	struct fyai_ask_pending *p, *next;

	if (!q)
		return;
	for (p = q->asks; p; p = next) {
		next = p->next;
		if (q->close)
			q->close(q->hook_data, p);
		asks_free(p);
	}
	q->asks = NULL;
}

/* The questions of the parent stay with the parent's user interface. */
void fyai_asks_abandon(struct fyai_askq *q)
{
	struct fyai_ask_pending *p, *next;

	if (!q)
		return;
	for (p = q->asks; p; p = next) {
		next = p->next;
		asks_free(p);
	}
	q->asks = NULL;
}

void fyai_askq_init(struct fyai_askq *q, struct fyai_diag *diag,
		    struct fyai_waitq *waitq, struct fyai_cfg *cfg)
{
	memset(q, 0, sizeof(*q));
	q->diag = diag;
	q->waitq = waitq;
	q->cfg = cfg;
}
