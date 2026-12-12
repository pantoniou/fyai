/*
 * fyai_cmdjob.h - a shell command as a child on the event loop
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */
#ifndef FYAI_CMDJOB_H
#define FYAI_CMDJOB_H

#include <stddef.h>

struct fyai_ctx;
struct fyai_cmdjob;

/*
 * The end of a job: @status is the exit status of the command, or -1 when a
 * limit killed it: its time limit or the size of its output. @out holds the
 * @len bytes that it wrote to standard output, valid for the call.
 */
typedef void (*fyai_cmdjob_done_fn)(void *userdata, int status,
				    const void *out, size_t len);

/*
 * Run @command with `sh -c`, beside the caller, on the event loop of @ctx.
 * The @in_len bytes at @in are its standard input. They must stay valid until
 * @done runs or you cancel the job. Collect what it writes to standard output
 * and drop standard error. Kill the command and what it starts at @timeout_ms
 * (0 for no limit), and when it writes more than @out_max bytes.
 *
 * Call @done one time, from the loop and never from inside this call. The job
 * frees itself after it. Return the job, or NULL when nothing starts; @done
 * does not run then.
 */
struct fyai_cmdjob *fyai_cmdjob_start(struct fyai_ctx *ctx,
				      const char *command, const void *in,
				      size_t in_len, size_t out_max,
				      long long timeout_ms,
				      fyai_cmdjob_done_fn done, void *userdata);

/* Kill the command and free @job. Do not call @done. @job can be NULL. */
void fyai_cmdjob_cancel(struct fyai_cmdjob *job);

#endif /* FYAI_CMDJOB_H */
