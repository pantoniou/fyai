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

int fyai_cmd_inbox_add(struct fyai_cmd_call *call, fy_generic *result)
{
	const char *branch = fyai_cmd_arg_str(call, "branch");
	const char *lane = fyai_cmd_arg_str(call, "lane");
	unsigned long long seq;

	if (fyai_inbox_add(fyai_cmd_call_ctx(call), branch, lane,
			   fyai_cmd_arg_str(call, "text"), &seq))
		return -1;
	*result = fy_mapping(call->gb, "branch", branch, "lane", lane,
			     "seq", (long long)seq);
	return 0;
}
