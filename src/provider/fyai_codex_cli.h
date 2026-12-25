/*
 * fyai_codex_cli.h - read the ChatGPT plan limits through the Codex CLI
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 *
 * `codex app-server` reports the limits of the login of Codex with its
 * account/rateLimits/read request. One process serves one query and sends no
 * model request. The login stays with Codex.
 */

#ifndef FYAI_CODEX_CLI_H
#define FYAI_CODEX_CLI_H

struct fyai_ctx;
struct fyai_codex_query;

/* The query ended. It runs once, from the event loop. */
typedef void (*fyai_codex_done_fn)(void *userdata);

/*
 * Start `codex` from PATH and ask it. NULL when it cannot start. A query
 * raises no diagnostic: a machine with no Codex is ordinary.
 */
struct fyai_codex_query *fyai_codex_query_start(struct fyai_ctx *ctx,
						fyai_codex_done_fn done,
						void *userdata);
/*
 * The answers of a query that ended: the account/rateLimits/read result as
 * JSON, and the email of the login. NULL when Codex gave none.
 */
const char *fyai_codex_query_limits(const struct fyai_codex_query *q);
const char *fyai_codex_query_email(const struct fyai_codex_query *q);
/* Stop the program and free @q; an unfinished query ends without @done. */
/*
 * End a query early without blocking: the program stops on the loop, and the
 * completion callback still runs, one time.
 */
void fyai_codex_query_cancel(struct fyai_codex_query *q);
void fyai_codex_query_destroy(struct fyai_codex_query *q);

#endif
