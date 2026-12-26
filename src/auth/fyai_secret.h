/* SPDX-License-Identifier: MIT */
#ifndef FYAI_SECRET_H
#define FYAI_SECRET_H

#include <stddef.h>
#include <stdbool.h>

#include <libfyaml/libfyaml-generic.h>

#include "fyai_mem.h"
#include "fyai_secret_store.h"

struct fyai_ctx;

enum fyai_secret_command {
	FYAI_SECRET_STATUS,
	FYAI_SECRET_SET,
	FYAI_SECRET_DELETE,
};

struct fyai_secret_args {
	enum fyai_secret_command command;
	const char *name;
	bool stdin_value;
};

int fyai_secret_kernel_get(const char *name, char **value, size_t *len);
int fyai_secret_kernel_set(const char *name, const void *value, size_t len);
int fyai_secret_kernel_delete(const char *name);
/*
 * The secret backend with no @name, or whether @name is present, absent, or
 * unavailable, built in @gb. Never the value.
 */
fy_generic fyai_secret_status_data(struct fyai_ctx *ctx,
				   struct fy_generic_builder *gb,
				   const char *name);
int fyai_secret_action(struct fyai_ctx *ctx,
		       enum fyai_secret_command command, const char *name,
		       bool stdin_value);

#endif
