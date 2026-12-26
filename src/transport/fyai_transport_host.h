/*
 * fyai_transport_host.h - what fyai gives the credential transport server
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 *
 * The server knows no model program and no log of fyai. This file registers
 * both: the Claude Code and Codex CLIs as the backend of program profiles, and
 * the transport and wire logs as the tap.
 */

#ifndef FYAI_TRANSPORT_HOST_H
#define FYAI_TRANSPORT_HOST_H

#include "fyai_transport_server.h"

struct fyai_ctx;

/*
 * A server on the loop, the diagnostics and the transfers of @ctx, which must
 * outlive it. The other arguments are those of fyai_transport_server_create().
 */
struct fyai_transport_server *
fyai_transport_host_server_create(struct fyai_ctx *ctx,
				  struct fyai_transport_registry *reg,
				  fyai_transport_cred_fn cred, void *cred_userdata,
				  fyai_transport_log_fn log, void *log_userdata);

#endif
