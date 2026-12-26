/*
 * fyai_auth_util.c - small OAuth encoding helpers
 *
 * SPDX-License-Identifier: MIT
 */

#define FYAI_MODULE FYAIEM_AUTH

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include "fyai_auth_util.h"
#include "fyai.h"
#include "utils.h"

const char *fyai_auth_state_path(struct fyai_ctx *ctx, const char *name,
				 bool create)
{
	struct fyai_cfg *cfg;
	struct fy_generic_builder *gb;
	const char *base;
	const char *home;
	const char *dir;

	cfg = ctx->cfg;
	dir = cfg->auth_state_dir;
	if (!dir) {
		base = getenv("XDG_STATE_HOME");
		if (base && *base)
			dir = fy_gb_intern_string(cfg->gb,
				fy_sprintfa("%s/fyai", base));
		if (!dir) {
			home = getenv("HOME");
			if (home && *home)
				dir = fy_gb_intern_string(cfg->gb,
					fy_sprintfa("%s/.local/state/fyai",
						    home));
		}
		cfg->auth_state_dir = dir ? dir : "";
	}
	dir = cfg->auth_state_dir;
	if (!dir || !*dir ||
	    (create && (fyai_mkdir_p(dir) || mkdir_private(dir))))
		return "";
	gb = fyai_ctx_transient_gb(ctx);
	if (!gb)
		return "";
	return fy_gb_intern_string(gb, fy_sprintfa("%s/%s", dir, name));
}

int fyai_auth_store_lock(struct fyai_ctx *ctx, bool nonblock)
{
	const char *path;
	int operation;
	int saved_errno;
	int fd;

	path = fyai_auth_state_path(ctx, "auth.lock", true);
	if (!path || !*path)
		return -1;
	fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
	if (fd < 0)
		return -1;
	operation = LOCK_EX | (nonblock ? LOCK_NB : 0);
	if (!flock(fd, operation))
		return fd;
	saved_errno = errno;
	close(fd);
	if (nonblock &&
	    (saved_errno == EWOULDBLOCK || saved_errno == EAGAIN))
		return -2;
	errno = saved_errno;
	return -1;
}

void fyai_auth_store_unlock(int fd)
{
	if (fd < 0)
		return;
	flock(fd, LOCK_UN);
	close(fd);
}

char *fyai_auth_store_read(struct fyai_ctx *ctx, const char *name)
{
	const char *path;
	struct stat st;
	char *text;
	size_t total;
	ssize_t count;
	int fd;

	text = NULL;
	fd = -1;
	path = fyai_auth_state_path(ctx, name, false);
	if (!path || !*path)
		goto out;
	fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	if (fd < 0)
		goto out;
	if (fstat(fd, &st) || !S_ISREG(st.st_mode) || (st.st_mode & 077) ||
	    st.st_size < 0 || st.st_size > 1024 * 1024)
		goto out;
	text = malloc((size_t)st.st_size + 1);
	if (!text)
		goto out;
	total = 0;
	while (total < (size_t)st.st_size) {
		count = read(fd, text + total, (size_t)st.st_size - total);
		if (count < 0 && errno == EINTR)
			continue;
		if (count <= 0) {
			free(text);
			text = NULL;
			goto out;
		}
		total += (size_t)count;
	}
	text[total] = '\0';

out:
	if (fd >= 0)
		close(fd);
	return text;
}

int fyai_auth_store_write(struct fyai_ctx *ctx, const char *name,
			  const char *text)
{
	const char *path;
	const char *tmp;
	const char *dir;
	size_t total;
	size_t len;
	ssize_t count;
	int fd;
	int dfd;
	int rc;

	fd = -1;
	dfd = -1;
	rc = -1;
	path = fyai_auth_state_path(ctx, name, true);
	if (!path || !*path)
		goto out;
	tmp = fy_sprintfa("%s.tmp.%ld", path, (long)getpid());
	len = strlen(text);
	fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW,
		  0600);
	if (fd < 0)
		goto out;
	total = 0;
	while (total < len) {
		count = write(fd, text + total, len - total);
		if (count < 0 && errno == EINTR)
			continue;
		if (count <= 0)
			goto unlink_out;
		total += (size_t)count;
	}
	if (fsync(fd) || close(fd))
		goto unlink_closed;
	fd = -1;
	if (rename(tmp, path))
		goto unlink_closed;
	dir = fy_sprintfa("%.*s", (int)(strrchr(path, '/') - path), path);
	dfd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (dfd >= 0)
		rc = fsync(dfd);
	else
		rc = 0;
	goto out;

unlink_out:
	close(fd);
	fd = -1;
unlink_closed:
	unlink(tmp);
out:
	if (fd >= 0)
		close(fd);
	if (dfd >= 0)
		close(dfd);
	return rc;
}

int fyai_auth_store_delete(struct fyai_ctx *ctx, const char *name)
{
	const char *path;

	path = fyai_auth_state_path(ctx, name, false);
	if (!path || !*path)
		return -1;
	if (!unlink(path) || errno == ENOENT)
		return 0;
	fyai_error(ctx, "could not remove authentication state %s: %s",
		   path, strerror(errno));
	return -1;
}

bool fyai_auth_scope_has(const char *scopes, const char *scope)
{
	const char *end;
	size_t len;

	if (!scopes || !scope || !*scope)
		return false;
	len = strlen(scope);
	while (*scopes) {
		while (*scopes == ' ')
			scopes++;
		end = strchr(scopes, ' ');
		if (!end)
			end = scopes + strlen(scopes);
		if ((size_t)(end - scopes) == len && !memcmp(scopes, scope, len))
			return true;
		scopes = end;
	}
	return false;
}

fy_generic fyai_auth_subscription_request(struct fy_generic_builder *gb,
					 fy_generic request)
{
	fy_generic key, value, item, type;
	fy_generic out = fy_map_empty;
	fy_generic input = fy_seq_empty;
	fy_generic tools = fy_seq_empty;
	fy_generic functions = fy_seq_empty;

	fy_foreach_key_value(key, value, request) {
		if (fy_any_equal(key, "background", "conversation", "max_output_tokens",
			"max_tool_calls", "metadata", "moderation", "multi_agent", "prompt",
			"prompt_cache_retention", "safety_identifier", "temperature",
			"top_logprobs", "top_p", "truncation", "user", "previous_response_id",
			"store", "stream", "input", "tools"))
			continue;
		out = fy_assoc(gb, out, key, value);
	}
	fy_foreach(item, fy_get(request, "input", fy_seq_empty)) {
		type = fy_get(item, "type", fy_invalid);
		if (fy_equal(fy_get(item, "role", ""), "system"))
			item = fy_assoc(gb, item, "role", "developer");
		if (fy_any_equal(type, "function_call", "custom_tool_call"))
			item = fy_assoc(gb, item, "namespace", "fyai");
		input = fy_append(gb, input, item);
	}
	fy_foreach(item, fy_get(request, "tools", fy_seq_empty)) {
		type = fy_get(item, "type", fy_invalid);
		if (fy_any_equal(type, "function", "custom"))
			functions = fy_append(gb, functions, item);
		else if (fy_equal(type, "web_search"))
			tools = fy_append(gb, tools, item);
		else
			return fy_invalid;
	}
	if (!fy_empty(functions))
		tools = fy_append(gb, tools, fy_mapping(gb,
			"type", "namespace", "name", "fyai",
			"description", "Local coding assistant tools", "tools", functions));
	out = fy_assoc(gb, out, "input", input, "store", false, "stream", true);
	if (!fy_empty(tools))
		out = fy_assoc(gb, out, "tools", tools);
	return out;
}
