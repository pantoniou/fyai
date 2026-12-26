/*
 * fyai_transport_env.h - what a library test gives the transport server
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_TRANSPORT_ENV_H
#define FYAI_TRANSPORT_ENV_H

#include <string.h>

#include "fyai_curl.h"
#include "fyai_loop.h"
#include "fyai_test.h"
#include "fyai_transport_server.h"
#include "libfydiag.h"

/* The run function of a test holds this on its stack. */
struct transport_env {
	struct fyai_diag *diag;
	struct fyai_loop *loop;
	struct fyai_curl_pump *pump;
};

static inline void transport_env_setup(struct transport_env *env)
{
	memset(env, 0, sizeof(*env));
	env->diag = fyai_diag_create();
	FYAI_TCHECK(env->diag);
	env->loop = fyai_loop_create(env->diag);
	FYAI_TCHECK(env->loop);
	env->pump = fyai_curl_pump_create(env->loop, env->diag);
	FYAI_TCHECK(env->pump);
}

static inline void transport_env_teardown(struct transport_env *env)
{
	fyai_curl_pump_destroy(env->pump);
	fyai_loop_destroy(env->loop);
	fyai_diag_destroy(env->diag);
}

/* A server with no tap and no program. */
static inline struct fyai_transport_server *
transport_env_server(struct transport_env *env,
		     struct fyai_transport_registry *reg,
		     fyai_transport_cred_fn cred, void *cred_userdata,
		     fyai_transport_log_fn log, void *log_userdata)
{
	struct fyai_transport_server_cfg cfg = {
		.el = fyai_loop_get(env->loop),
		.diag = env->diag,
		.pump = env->pump,
	};

	FYAI_TCHECK(cfg.el);
	return fyai_transport_server_create(&cfg, reg, cred, cred_userdata,
					    log, log_userdata);
}

#endif
