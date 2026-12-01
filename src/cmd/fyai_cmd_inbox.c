/*
 * fyai_cmd_inbox.c - inspect and enqueue branch inbox deliveries
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#define FYAI_MODULE FYAIEM_UNKNOWN

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "fyai.h"
#include "fyai_cmd.h"
#include "fyai_cmd_int.h"
#include "fyai_storage.h"

int fyai_cmd_inbox_list(struct fyai_cmd_call *call, fy_generic *result)
{
	return fyai_inbox_list(fyai_cmd_call_ctx(call), call->gb,
			       fyai_cmd_arg_str(call, "branch"),
			       fyai_cmd_arg_bool(call, "fences"),
			       fyai_cmd_arg_bool(call, "cursors"), result);
}

/*
 * Parse `--received` into epoch seconds in *@receivedp: an absolute integer,
 * a negative offset ("-90s", "-30min", "-3h", "-2d"), or empty/0 for current
 * time. Returns 0 on success or -1 on error.
 */
static int inbox_received(struct fyai_cmd_call *call, const char *when,
			  long long *receivedp)
{
	long long n;
	char *end;

	*receivedp = 0;
	if (!when || !*when)
		return 0;
	n = strtoll(when, &end, 10);
	if (end == when)
		goto bad;
	if (!*end) {
		*receivedp = n;
		return 0;
	}
	if (n >= 0)
		goto bad;
	if (!strcmp(end, "s"))
		n *= 1;
	else if (!strcmp(end, "min") || !strcmp(end, "m"))
		n *= 60;
	else if (!strcmp(end, "h"))
		n *= 3600;
	else if (!strcmp(end, "d"))
		n *= 86400;
	else
		goto bad;
	*receivedp = (long long)time(NULL) + n;
	return 0;
bad:
	fyai_error(fyai_cmd_call_ctx(call), "--received takes epoch seconds or "
		   "a time before now such as -90s, -30min, -3h or -2d, not '%s'",
		   when);
	return -1;
}

int fyai_cmd_inbox_add(struct fyai_cmd_call *call, fy_generic *result)
{
	const char *branch = fyai_cmd_arg_str(call, "branch");
	const char *lane = fyai_cmd_arg_str(call, "lane");
	long long received;
	unsigned long long seq;

	if (inbox_received(call, fyai_cmd_arg_str(call, "received"), &received))
		return -1;
	if (fyai_inbox_add(fyai_cmd_call_ctx(call), branch, lane,
			   fyai_cmd_arg_str(call, "text"), received, &seq))
		return -1;
	*result = fy_mapping(call->gb, "branch", branch, "lane", lane,
			     "seq", (long long)seq);
	return 0;
}
