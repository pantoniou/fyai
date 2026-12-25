/*
 * fyai_remote_key.h - the key of `fyai serve` and its commands
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_REMOTE_KEY_H
#define FYAI_REMOTE_KEY_H

struct fyai_ctx;

/*
 * The path of the generated key and certificate, ~/.fyai/tls/server.pem: one
 * PEM file, the private key and then the certificate, so one rename publishes
 * both. The caller frees it.
 */
char *fyai_tls_default_path(struct fyai_ctx *ctx);

#endif
