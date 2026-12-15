/* SPDX-License-Identifier: MIT */
/*
 * fleet watch: the state of the fleet as a stream of events.
 *
 * The first event is a snapshot of every session; each later one names what
 * changed. Events carry a sequence number that has no gap, so a consumer that
 * misses one knows it, and can start again for a new snapshot.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fyai.h"
#include "fyai_cmd.h"
#include "fyai_cmd_int.h"
#include "fyai_event.h"
#include "fyai_fleet_stream.h"

#define FYAI_MODULE FYAIEM_SESSION

struct fleet_watch {
	struct fyai_cmd_call *call;
	long long count;	/* events left to give, or -1 for no end */
	int rc;
};

/* One event in text: a line a person reads. */
static char *watch_text(fy_generic event)
{
	const char *what = fy_get(event, "event", "");
	const char *name = fy_get(event, "name", "");
	fy_generic q = fy_get(event, "question", fy_invalid);
	char *text = NULL;
	int n;

	if (!strcmp(what, "snapshot"))
		n = asprintf(&text, "%lld snapshot: %zu sessions\n",
			     fy_get(event, "seq", 0LL),
			     fy_len(fy_get(event, "sessions", fy_seq_empty)));
	else if (!strcmp(what, "state"))
		n = asprintf(&text, "%lld %s: %s -> %s\n",
			     fy_get(event, "seq", 0LL), name,
			     fy_get(event, "from", ""), fy_get(event, "state", ""));
	else if (!strcmp(what, "question.opened"))
		n = asprintf(&text, "%lld %s asks: %s\n",
			     fy_get(event, "seq", 0LL), name,
			     fy_get(q, "text", ""));
	else if (!strcmp(what, "member.restarted"))
		n = asprintf(&text, "%lld %s: restarted (generation %lld)\n",
			     fy_get(event, "seq", 0LL), name,
			     fy_get(event, "generation", 0LL));
	else
		n = asprintf(&text, "%lld %s: %s\n",
			     fy_get(event, "seq", 0LL), name, what);
	return n < 0 ? NULL : text;
}

static void watch_event(void *data, fy_generic event)
{
	struct fleet_watch *w = data;
	struct fyai_cmd_call *call = w->call;
	fy_generic emitted;
	const char *text;
	char *line;

	if (w->rc || !w->count)
		return;
	if (w->count > 0)
		w->count--;
	if (call->format == FYAI_CMD_OUT_JSON) {
		emitted = fy_emit(call->gb, event, FYOPEF_DISABLE_DIRECTORY |
				  FYOPEF_WIDTH_INF | FYOPEF_MODE_JSON |
				  FYOPEF_STYLE_COMPACT, NULL);
		text = fy_castp(&emitted, "");
		if (!*text) {
			w->rc = -1;
			return;
		}
		if (fyai_cmd_machine_write(call, text, strlen(text)) ||
		    (text[strlen(text) - 1] != '\n' &&
		     fyai_cmd_machine_write(call, "\n", 1)))
			w->rc = -1;
		return;
	}
	line = watch_text(event);
	if (!line || fyai_cmd_machine_write(call, line, strlen(line)))
		w->rc = -1;
	free(line);
}

int fyai_cmd_fleet_watch(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	struct fleet_watch w = { .call = call, .count = -1 };
	struct fyai_fleet_stream *st;
	long long wait;

	if (fy_is_int(fy_get(call->args, "count", fy_invalid)))
		w.count = fy_get(call->args, "count", 0LL);
	st = fyai_fleet_stream_open(ctx, watch_event, &w);
	if (!st)
		return -1;
	while (!w.rc && w.count && !fyai_interrupt_check(ctx)) {
		wait = fyai_fleet_stream_service(st);
		if (w.rc || !w.count)
			break;
		if (wait > 250)
			wait = 250;
		if (fyai_event_loop_step(fyai_ctx_loop(ctx), (int)wait) < 0)
			break;
	}
	fyai_fleet_stream_close(st);
	if (w.rc)
		return -1;
	/* The events were the output. */
	*result = fy_null;
	return 0;
}
