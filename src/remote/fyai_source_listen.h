/* SPDX-License-Identifier: MIT */
/*
 * Standalone attached-source listener for sessions running without a project
 * server (doc/event-attach-sdd.md, "--listen-sources"). The session opens a
 * Unix socket and acts as both server and source owner.
 */
#ifndef FYAI_SOURCE_LISTEN_H
#define FYAI_SOURCE_LISTEN_H

#include "fyai.h"

struct fyai_source_listen;

/*
 * Listen on Unix socket @path (mode 0600, unlinked on teardown) for attaching
 * event generators (fyai_hello + fyai_source_attach). Replaces stale sockets;
 * fails on live sockets or non-socket files. Returns 0 on success, or -1 with
 * a diagnostic on failure.
 */
int fyai_source_listen_start(struct fyai_ctx *ctx, const char *path);

/* Close connected generators, detach their sources, and unlink the socket. */
void fyai_source_listen_stop(struct fyai_ctx *ctx);

/*
 * Return the listener socket path from --listen-sources or `sources_listen`,
 * or NULL if unconfigured. Server-managed workers do not listen.
 */
const char *fyai_source_listen_path(struct fyai_ctx *ctx);

/*
 * Build the attach response mapping ({name, branch, optional cursor}) for
 * source @name. Shared across all attached-source owners.
 */
fy_generic fyai_source_attach_reply(struct fyai_ctx *ctx, const char *name);

#endif
