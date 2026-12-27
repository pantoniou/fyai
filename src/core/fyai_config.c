/*
 * fyai_config.c - layered configuration loading for fyai
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#define FYAI_MODULE FYAIEM_CONFIG

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <ctype.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <getopt.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include "fyai_memfd.h"
#include "fyai_host.h"

#include <libfyaml/libfyaml-blake3.h>

#include "fyai_transport_boot.h"
#include "fyai_sink.h"
#include "fyai_catalog.h"
#include "fyai_branch.h"
#include "fyai_config.h"
#include "fyai_uimodel.h"
#include "fyai_cover.h"
#include "fyai_sandbox.h"
#include "fyai_sandbox_profile.h"
#include "fyai_grammar.h"
#include "fyai_provider.h"
#include "fyai_event.h"
#include "fyai_schema.h"
#include "fyai_secret.h"
#include "fyai_terminal.h"
#include "fyai_ui.h"
#include "fyai_markdown.h"
#include "fyai_storage.h"
#include "commands.h"
#include "fyai_claude_sdk.h"
#include "fyai_cmd.h"
#include "fyai_fsview.h"
#include "utils.h"
#include "fyai_editor.h"
#include "fyai_resume_report.h"

#define FYAI_RELOAD_FD_ENV "FYAI_RELOAD_FD"

/* The descriptor carries invocation state without putting credentials in argv. */
static fy_generic config_reload_read(struct fyai_cfg *cfg)
{
	struct fyai_buf buf = {0};
	fy_generic state = fy_invalid;
	const char *fd_text;
	char chunk[4096];
	char *end;
	size_t size;
	ssize_t n = -1;
	long fd;
	bool failed = false;
	int rc;

	fd_text = getenv(FYAI_RELOAD_FD_ENV);
	if (!fd_text)
		return fy_invalid;
	fd = strtol(fd_text, &end, 10);
	if (!*fd_text || *end || fd < 3 || fd > INT_MAX) {
		fyai_cfg_error(cfg, "reload: invalid state descriptor");
		unsetenv(FYAI_RELOAD_FD_ENV);
		return fy_invalid;
	}
	unsetenv(FYAI_RELOAD_FD_ENV);
	for (;;) {
		n = read((int)fd, chunk, sizeof(chunk));
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			break;
		size = buf.len + (size_t)n;
		if (size > (16U << 20)) {
			fyai_cfg_error(cfg, "reload: saved state exceeds 16 MiB");
			failed = true;
			break;
		}
		rc = fyai_buf_append_data(&buf, chunk, (size_t)n);
		if (rc) {
			fyai_cfg_error(cfg, "reload: cannot read saved state");
			failed = true;
			break;
		}
	}
	close((int)fd);
	if (n < 0)
		fyai_cfg_error(cfg, "reload: cannot read saved state: %s",
			       strerror(errno));
	if (!failed && n == 0 && buf.data)
		state = fyut_parse_json_string(cfg->gb, buf.data);
	free(buf.data);
	if (!fy_is_mapping(state))
		fyai_cfg_error(cfg, "reload: invalid saved state");
	return state;
}

/* The handoff must not put an explicit API key in a filesystem object. */
static FILE *config_reload_file(struct fyai_cfg *cfg)
{
	FILE *fp;
	int fd;

	if (!fyai_memfd_available()) {
		if (cfg->reload_key) {
			errno = ENOTSUP;
			return NULL;
		}
		return tmpfile();
	}
	fd = fyai_memfd("fyai-reload", true);
	if (fd < 0)
		return NULL;
	fp = fdopen(fd, "w+");
	if (!fp)
		close(fd);
	return fp;
}

int fyai_config_reload_exec(struct fyai_cfg *cfg)
{
	const char *argv[18];
	const char *text;
	fy_generic config, session, state;
	FILE *fp;
	char fd_text[32], arena_text[32];
	int fd, flags, rc, argc;
	size_t len;

	if (!cfg->reload_branch || !cfg->reload_config ||
	    !cfg->reload_session || !cfg->reload_arena) {
		fyai_cfg_error(cfg, "reload: incomplete saved state");
		return -1;
	}
	config = fyut_parse_json_string(cfg->gb, cfg->reload_config);
	session = fyut_parse_json_string(cfg->gb, cfg->reload_session);
	if (!fy_is_mapping(config) || !fy_is_valid(session)) {
		fyai_cfg_error(cfg, "reload: cannot restore the saved configuration");
		return -1;
	}
	state = fy_mapping(cfg->gb,
		"config", config, "session", session,
		"arena", cfg->reload_arena,
		"key", cfg->reload_key ? fy_value(cfg->gb, cfg->reload_key) :
			fy_null);
	text = fyut_emit_json_string(cfg->gb, state);
	if (!text) {
		fyai_cfg_error(cfg, "reload: cannot build the saved state");
		return -1;
	}
	len = strlen(text);
	if (len > (16U << 20)) {
		fyai_cfg_error(cfg, "reload: saved state exceeds 16 MiB");
		return -1;
	}
	fp = config_reload_file(cfg);
	if (!fp) {
		fyai_cfg_error(cfg, "reload: cannot create a state file: %s",
			       strerror(errno));
		return -1;
	}
	fd = fileno(fp);
	flags = fcntl(fd, F_GETFD);
	if (flags < 0)
		goto file_error;
	rc = fcntl(fd, F_SETFD, flags & ~FD_CLOEXEC);
	if (rc < 0)
		goto file_error;
	if (fwrite(text, 1, len, fp) != len)
		goto file_error;
	rc = fflush(fp);
	if (rc)
		goto file_error;
	rc = fseek(fp, 0, SEEK_SET);
	if (rc)
		goto file_error;
	snprintf(fd_text, sizeof(fd_text), "%d", fd);
	rc = setenv(FYAI_RELOAD_FD_ENV, fd_text, 1);
	if (rc) {
		fyai_cfg_error(cfg, "reload: cannot pass the state file: %s",
			       strerror(errno));
		fclose(fp);
		return -1;
	}
	argc = 0;
	argv[argc++] = "fyai";
	if (cfg->view.project) {
		argv[argc++] = "--view-project";
		argv[argc++] = cfg->view.project;
		argv[argc++] = "--view-scratch";
		argv[argc++] = cfg->view.scratch;
	}
	if (cfg->view.arena_fd >= 0) {
		snprintf(arena_text, sizeof(arena_text), "%d", cfg->view.arena_fd);
		argv[argc++] = "--view-arena-fd";
		argv[argc++] = arena_text;
		if (fyai_fsview_arena_pass(&cfg->view)) {
			fyai_cfg_error(cfg, "reload: cannot pass the arena of the view: %s",
				       strerror(errno));
			unsetenv(FYAI_RELOAD_FD_ENV);
			fclose(fp);
			return -1;
		}
	}
	argv[argc++] = "-b";
	argv[argc++] = cfg->reload_branch;
	if (cfg->reload_worker) {
		/* The client keeps the channel: the worker starts again on it. */
		argv[argc++] = "claude-sdk";
		argv[argc++] = "--remote-worker";
		argv[argc++] = "--session-type";
		argv[argc++] = "fyai";
		argv[argc++] = "--local-session";
		if (setenv("FYAI_SESSION_RESTART", "1", 1)) {
			fyai_cfg_error(cfg, "reload: cannot mark the restart: %s",
				       strerror(errno));
			unsetenv(FYAI_RELOAD_FD_ENV);
			fclose(fp);
			return -1;
		}
	} else {
		argv[argc++] = "-i";
	}
	argv[argc] = NULL;
	fyai_resume_handoff();
	fyai_exec_self(argv);
	fyai_resume_handoff_end();
	fyai_cfg_error(cfg, "reload: cannot execute this binary: %s",
		       strerror(errno));
	unsetenv(FYAI_RELOAD_FD_ENV);
	fclose(fp);
	return -1;

file_error:
	fyai_cfg_error(cfg, "reload: cannot prepare the state file: %s",
		       strerror(errno));
	fclose(fp);
	return -1;
}

/* FYAI_EMBEDDED_CONFIG_SCHEMA[] / FYAI_EMBEDDED_CONFIG_SCHEMA_LEN - the
 * vendored data/config.schema.yaml, generated at configure time. */
#include "embedded_config_schema.inc"

/* Environment variables fyai reads directly, always allowed from --env. */
static const char *const fyai_env_direct[] = {
	"OPENAI_API_KEY", "OPENAI_MODEL", "OPENAI_URL",
	"ANTHROPIC_API_KEY",
	"MCP_API_KEY",
};

static int config_bad_value(struct fyai_cfg *cfg, const char *key,
			    fy_generic value, fy_generic choices)
{
	fyai_cfg_error(cfg, "invalid %s '%s' (%s)", key, fy_str(value),
		       fy_castp(&choices, ""));
	return -1;
}

static bool config_contains(fy_generic values, fy_generic value)
{
	return fy_cast(fy_contains(values, value), (_Bool)false);
}

static int config_validate_enum(struct fyai_cfg *cfg, fy_generic root,
				const char *key, fy_generic values,
				fy_generic choices)
{
	fy_generic v;

	v = fy_get(root, key);
	if (fy_is_invalid(v))
		return 0;
	return config_contains(values, v) ? 0 :
	       config_bad_value(cfg, key, v, choices);
}

#define CONFIG_VALIDATE_ENUM(_cfg, _root, _key, ...) \
	config_validate_enum((_cfg), (_root), (_key), \
			     fy_sequence(__VA_ARGS__), \
			     fy_join("|", __VA_ARGS__))

static int config_validate_api(struct fyai_cfg *cfg, fy_generic root)
{
	fy_generic v;

	v = fy_get(root, "api");
	if (fy_is_invalid(v))
		return 0;
	if (fyai_grammar_find(fy_castp(&v, "")))
		return 0;
	fyai_cfg_error(cfg, "invalid api '%s' (" FYAI_GRAMMAR_NAMES ")",
		       fy_str(v));
	return -1;
}

static bool config_has_command_ops(struct fyai_cfg *cfg);
static int config_report_commit(struct fyai_cfg *cfg, fy_generic report,
				fy_generic *docp);
static fy_generic config_doc_mirror_key(struct fy_generic_builder *gb,
					fy_generic config_doc, fy_generic root,
					const char *key);

/*
 * Build the user config path: $XDG_CONFIG_HOME/fyai/config.yaml, falling
 * back to $HOME/.config/fyai/config.yaml. Returns a malloc'd path or NULL.
 */
static char *user_config_path(void)
{
	const char *xdg;
	const char *home;
	char *path;

	xdg = getenv("XDG_CONFIG_HOME");
	if (xdg && *xdg) {
		if (asprintf(&path, "%s/fyai/config.yaml", xdg) == -1)
			return NULL;
		return path;
	}

	home = getenv("HOME");
	if (!home || !*home)
		return NULL;

	if (asprintf(&path, "%s/.config/fyai/config.yaml", home) == -1)
		return NULL;
	return path;
}

static bool apply_bool(fy_generic root, const char *key, bool cur)
{
	fy_generic v;

	v = fy_get(root, key);

	if (fy_is_invalid(v))
		return cur;
	return fy_cast(v, cur);
}

static int resolve_secret(struct fyai_cfg *cfg, const char **out, fy_generic v)
{
	const char *name;
	const char *value;
	const char *key_name;
	char *secret = NULL;
	size_t len = 0;
	int rc;

	if (fy_is_invalid(v))
		return -1;

	name = fy_get(v, "value", "");
	if (!*name)
		return -1;
	if (fy_equal(fy_get(v, "type"), "secret")) {
		/* Under isolation only the transport reads the secret store. */
		if (fyai_transport_supervised())
			return -1;
		key_name = fy_sprintfa("fyai:%s", name);
		rc = fyai_secret_kernel_get(key_name, &secret, &len);
		if (rc != FYAI_SECRET_OK)
			return -1;
		*out = fy_gb_intern_string(cfg->gb, secret);
		fyai_secret_clear_and_free(&secret, &len);
		return *out && **out ? 0 : -1;
	}
	if (fy_not_equal(fy_get(v, "type"), "env"))
		return -1;

	value = getenv(name);
	if (!value || !*value)
		return -1;

	*out = value;
	return 0;
}

int fyai_config_sandbox_select(struct fyai_cfg *cfg, const char *name)
{
	fy_generic policy;

	policy = fyai_sandbox_profile_policy(cfg, cfg->config_doc, name);
	if (fy_is_invalid(policy))
		return -1;
	cfg->sandbox_profile = fy_gb_intern_string(cfg->gb, name);
	cfg->sandbox = policy;
	cfg->enable_sandbox = true;
	return 0;
}

const char *fyai_config_transport_isolation(const struct fyai_cfg *cfg)
{
	const char *key = cfg->agent_transport_isolation;

	if (cfg->layer_transport && (!key || !strcmp(key, "none")))
		return cfg->layer_transport;
	return key ? key : "none";
}

/* Overlay the stored reference of the API key. */
static void config_apply_api_key(struct fyai_cfg *cfg, fy_generic root)
{
	fy_generic secret_ref, rtype, rname;

	/* CLI-provided API key overrides any configured key. */
	if (cfg->api_key_ref && !strcmp(cfg->api_key_ref, "mem:cli"))
		return;
	secret_ref = fy_get(root, "api_key");
	if (fy_is_mapping(secret_ref)) {
		if (fy_equal(fy_get(secret_ref, "type"), "auto")) {
			cfg->api_key = NULL;
			cfg->api_key_ref = NULL;
			cfg->api_key_auto = true;
			cfg->api_key_explicit = false;
		} else {
			rtype = fy_get(secret_ref, "type", fy_invalid);
			rname = fy_get(secret_ref, "value", fy_invalid);

			cfg->api_key = NULL;
			cfg->api_key_ref = NULL;
			if (fy_is_string(rtype) && fy_is_string(rname))
				cfg->api_key_ref = fy_gb_intern_string(cfg->gb,
					fy_sprintfa("%s:%s", fy_castp(&rtype, ""),
						    fy_castp(&rname, "")));
			cfg->api_key_auto = false;
			cfg->api_key_explicit = true;
			(void)resolve_secret(cfg, &cfg->api_key, secret_ref);
		}
	}
}


/* Overlay the model and the way to authenticate. */
static int config_apply_model_auth(struct fyai_cfg *cfg, fy_generic root)
{
	fy_generic v;

	v = fy_get(root, "model");
	if (!fy_is_invalid(v)) {
		/* A short string may live inline in the local generic word. Keep
		 * cfg from pointing into @v after this function returns. */
		cfg->model = fy_gb_intern_string(cfg->gb,
					fy_castp(&v, cfg->model));
		cfg->model_explicit = true;
	}
	v = fy_get(root, "auth");
	if (fy_is_invalid(v)) {
		/* Absent keys preserve the lower-precedence layer/default. */
	} else if (fy_equal(v, "api-key"))
		cfg->auth_mode = FYAI_AUTH_API_KEY;
	else if (fy_equal(v, "chatgpt"))
		cfg->auth_mode = FYAI_AUTH_CHATGPT;
	else if (fy_equal(v, "auto"))
		cfg->auth_mode = FYAI_AUTH_AUTO;
	else {
		fyai_cfg_error(cfg, "auth must be auto, api-key, or chatgpt");
		return -1;
	}
	return 0;
}


/* Overlay the request defaults. */
static void config_apply_request(struct fyai_cfg *cfg, fy_generic root)
{
	cfg->system_prompt = fy_get(root, "system_prompt", cfg->system_prompt);
	cfg->parallel_tool_calls_prompt =
		fy_get(root, "parallel_tool_calls_prompt",
		       cfg->parallel_tool_calls_prompt);
	cfg->api_url = fy_get(root, "api_url", cfg->api_url);
	cfg->arena_dir = cfg->view.arena ?
		cfg->view.arena :
		fy_get(root, "arena_dir", cfg->arena_dir);

	cfg->temperature = fy_get(root, "temperature",
				cfg->temperature);
	cfg->max_tool_iterations = fy_get(root, "max_tool_iterations",
				cfg->max_tool_iterations);
	cfg->max_tokens = fy_get(root, "max_tokens",
				cfg->max_tokens);
	cfg->durable = fy_get(root, "durable", cfg->durable);
}


/* Overlay the retry, shell and read limits. */
static void config_apply_shell(struct fyai_cfg *cfg, fy_generic root)
{
	fy_generic shell, retry;

	retry = fy_get(root, "retry");
	cfg->retry_max_attempts = fy_get(retry, "max_attempts",
				cfg->retry_max_attempts);
	cfg->retry_initial_delay_ms = fy_get(retry,
				"initial_delay_ms", cfg->retry_initial_delay_ms);
	cfg->retry_max_delay_ms = fy_get(retry, "max_delay_ms",
				cfg->retry_max_delay_ms);
	shell = fy_get(root, "shell");
	cfg->shell_timeout_ms = fy_get(shell, "timeout_ms",
				cfg->shell_timeout_ms);
	cfg->shell_max_timeout_ms = fy_get(shell, "max_timeout_ms",
				cfg->shell_max_timeout_ms);
	cfg->read_max_bytes = fy_get(fy_get(root, "read"), "max_bytes",
				cfg->read_max_bytes);
	cfg->read_hard_max_bytes = fy_get(fy_get(root, "read"),
				"hard_max_bytes", cfg->read_hard_max_bytes);
	cfg->shell_max_output_tokens = fy_get(shell, "max_output_tokens",
				cfg->shell_max_output_tokens);
	cfg->shell_hard_max_output_tokens = fy_get(shell,
				"hard_max_output_tokens",
				cfg->shell_hard_max_output_tokens);
	cfg->shell_session_timeout_ms = fy_get(shell, "session_timeout_ms",
				cfg->shell_session_timeout_ms);
	cfg->shell_tty_term = fy_get(shell, "tty_term",
				cfg->shell_tty_term ? cfg->shell_tty_term :
							 "xterm-256color");
	cfg->shell_input_poll_ms = fy_get(shell, "input_poll_ms",
				cfg->shell_input_poll_ms);
	cfg->shell_tty = apply_bool(shell, "tty", cfg->shell_tty);
	cfg->shell_shell = fy_get(shell, "shell",
				cfg->shell_shell ? cfg->shell_shell : "");
	cfg->shell_login = apply_bool(shell, "login", cfg->shell_login);
	cfg->shell_tty_rows = fy_get(shell, "tty_rows", cfg->shell_tty_rows);
	cfg->shell_tty_cols = fy_get(shell, "tty_cols", cfg->shell_tty_cols);
}


/* Overlay the media and catalogue update settings. */
static void config_apply_media(struct fyai_cfg *cfg, fy_generic root)
{
	fy_generic media;

	media = fy_get(root, "media");
	cfg->media_max_bytes = fy_get(media, "max_bytes", cfg->media_max_bytes);
	cfg->media_max_per_message = fy_get(media, "max_per_message",
					    cfg->media_max_per_message);
	cfg->media_clipboard_command = fy_get(media, "clipboard_command",
					      cfg->media_clipboard_command ?
					      cfg->media_clipboard_command : "");
	cfg->media_clipboard_timeout_ms = fy_get(media, "clipboard_timeout_ms",
						 cfg->media_clipboard_timeout_ms);
	cfg->media_terminal_clipboard = fy_get(media, "terminal_clipboard",
					      cfg->media_terminal_clipboard ?
					      cfg->media_terminal_clipboard : "auto");
	cfg->media_paste_fit = fy_get(media, "paste_fit",
				      cfg->media_paste_fit ?
				      cfg->media_paste_fit : "auto");
	cfg->media_image_cache_bytes = fy_get(media, "image_cache_bytes",
					      cfg->media_image_cache_bytes);
	cfg->media_convert = fy_get(media, "convert",
				    cfg->media_convert ? cfg->media_convert : "auto");
	cfg->media_convert_size = fy_get(media, "convert_size",
					 cfg->media_convert_size);
	cfg->media_converters = fy_get(media, "converters",
				       cfg->media_converters);
	cfg->media_convert_timeout_ms = fy_get(media, "convert_timeout_ms",
					       cfg->media_convert_timeout_ms);
	cfg->media_render_network = fy_get(media, "render_network",
					   cfg->media_render_network);
	cfg->media_render_file_access = fy_get(media, "render_file_access",
					       cfg->media_render_file_access);
	cfg->media_render_wait_ms = fy_get(media, "render_wait_ms",
					   cfg->media_render_wait_ms);
	cfg->catalog_update_command = fy_get(fy_get(root, "catalog_update"),
				"command", cfg->catalog_update_command ?
					   cfg->catalog_update_command : "");
	cfg->catalog_update_timeout_ms = fy_get(fy_get(root, "catalog_update"),
				"timeout_ms", cfg->catalog_update_timeout_ms);
	cfg->catalog_update_credentials = fy_get(fy_get(root, "catalog_update"),
				"credentials", cfg->catalog_update_credentials);
	cfg->claude_code_command = fy_get(fy_get(root, "claude_code"),
				"command", cfg->claude_code_command ?
					   cfg->claude_code_command : "");
	cfg->claude_code_api_billing = fy_get(fy_get(root, "claude_code"),
				"api_billing", cfg->claude_code_api_billing);
	cfg->claude_code_provider = fy_get(fy_get(root, "claude_code"),
				"catalog_provider", cfg->claude_code_provider ?
					   cfg->claude_code_provider : "");
}


/* Overlay the agent limits. */
static void config_apply_agent(struct fyai_cfg *cfg, fy_generic root)
{
	cfg->agent_timeout_ms = fy_get(fy_get(root, "agent"), "timeout_ms",
				cfg->agent_timeout_ms);
	cfg->agent_max_timeout_ms = fy_get(fy_get(root, "agent"),
				"max_timeout_ms", cfg->agent_max_timeout_ms);
	cfg->agent_hang_timeout_ms = fy_get(fy_get(root, "agent"),
				"hang_timeout_ms", cfg->agent_hang_timeout_ms);
	cfg->agent_timeout_kill = apply_bool(fy_get(root, "agent"),
				"timeout_kill", cfg->agent_timeout_kill);
	cfg->agent_transport_isolation = fy_gb_intern_string(cfg->gb,
		fy_get(fy_get(root, "agent"), "transport_isolation",
		       cfg->agent_transport_isolation));
	cfg->agent_max_live_agents = fy_get(fy_get(root, "agent"),
				"max_live_agents", cfg->agent_max_live_agents);
	cfg->agent_max_branch_depth = fy_get(fy_get(root, "agent"),
				"max_branch_depth",
				cfg->agent_max_branch_depth);
	cfg->agent_spawn = fy_gb_intern_string(cfg->gb,
		fy_get(fy_get(root, "agent"), "spawn", cfg->agent_spawn));
	cfg->top_logprobs = fy_get(root, "top_logprobs",
				cfg->top_logprobs);
}


/* Overlay the switches of the tools and the model access. */
static void config_apply_flags(struct fyai_cfg *cfg, fy_generic root)
{
	fy_generic v;

	cfg->enable_tools = apply_bool(root, "tools",
				cfg->enable_tools);
	cfg->web_search = apply_bool(root, "web_search",
				cfg->web_search);
	cfg->parallel_tool_calls = apply_bool(root, "parallel_tool_calls",
					     cfg->parallel_tool_calls);
	v = fy_get(root, "tool_choice", fy_invalid);
	if (fy_is_string(v))
		cfg->tool_choice = fy_gb_intern_string(cfg->gb,
						       fy_castp(&v, "auto"));
	cfg->enable_builtin_shell = apply_bool(root, "builtin_shell",
					       cfg->enable_builtin_shell);
	v = fy_get(root, "model_access", fy_invalid);
	if (fy_equal(v, "none"))
		cfg->model_access = -1;
	else if (fyai_model_access_parse(v) >= 0)
		cfg->model_access = fyai_model_access_parse(v);
}


/* Overlay the sandbox profile and its policy. */
static int config_apply_sandbox(struct fyai_cfg *cfg, fy_generic root)
{
	fy_generic v;

	/* The profile that sandbox_profile names confines the tools; `none` confines nothing. */
	/* A stored configuration can still hold the removed key: ignore it, so that
	 * `config delete sandbox` can run. */
	if (fy_is_valid(fy_get(root, "sandbox", fy_invalid)))
		fyai_cfg_warning(cfg, "the `sandbox` key no longer exists and is ignored: "
				 "define the policy in `sandbox_profiles`, select it with "
				 "`sandbox_profile`, and remove the key with `fyai config delete "
				 "sandbox`");
	v = fy_get(root, "sandbox_profile", fy_invalid);
	cfg->sandbox_profile = fy_gb_intern_string(cfg->gb,
			fy_is_string(v) ? fy_castp(&v, "") : FYAI_SANDBOX_PROFILE_DEFAULT);
	/* The retired name stood for the removed `sandbox` key: confine, do not release. */
	if (!strcmp(cfg->sandbox_profile, "normal")) {
		fyai_cfg_warning(cfg, "the sandbox profile `normal` no longer exists: using "
				 "`%s`; set `sandbox_profile` to `%s`, or to `none` for no sandbox",
				 FYAI_SANDBOX_PROFILE_DEFAULT, FYAI_SANDBOX_PROFILE_DEFAULT);
		cfg->sandbox_profile = FYAI_SANDBOX_PROFILE_DEFAULT;
	}
	if (!strcmp(cfg->sandbox_profile, FYAI_SANDBOX_PROFILE_NONE))
		cfg->sandbox_profile = NULL;
	v = fy_get(root, "sandbox_cover", fy_invalid);
	cfg->sandbox_cover = fy_gb_intern_string(cfg->gb,
			fy_is_string(v) ? fy_castp(&v, "") : "auto");
	v = fy_get(root, "sandbox_on_failure", fy_invalid);
	cfg->sandbox_on_failure = fy_gb_intern_string(cfg->gb,
			fy_is_string(v) ? fy_castp(&v, "") : "warn");
	v = fy_get(root, "sandbox_scope", fy_invalid);
	cfg->sandbox_scope = fy_gb_intern_string(cfg->gb,
			fy_is_string(v) ? fy_castp(&v, "") : "exchange");
	if (!strcmp(cfg->sandbox_scope, "session"))
		cfg->sandbox_scope_kind = FYAI_SCOPE_SESSION;
	else if (!strcmp(cfg->sandbox_scope, "call"))
		cfg->sandbox_scope_kind = FYAI_SCOPE_CALL;
	else
		cfg->sandbox_scope_kind = FYAI_SCOPE_EXCHANGE;
	cfg->sandbox_grace_ms = fy_get(root, "sandbox_grace_ms", 5000LL);
	if (cfg->sandbox_profile) {
		cfg->sandbox = fyai_sandbox_profile_policy(cfg, root,
							   cfg->sandbox_profile);
		if (fy_is_invalid(cfg->sandbox))
			return -1;
		cfg->enable_sandbox = true;
	} else {
		cfg->sandbox = fy_invalid;
		cfg->enable_sandbox = false;
	}
	/* $FYAI_TRANSPORT_ISOLATION, when the user set it, is the whole answer. */
	cfg->layer_transport = getenv(FYAI_TRANSPORT_FORCED_ENV) ? NULL :
		fyai_sandbox_profile_transport(cfg, root, cfg->sandbox_profile);
	return 0;
}


/* Overlay the MCP group. */
static void config_apply_mcp(struct fyai_cfg *cfg, fy_generic root)
{
	fy_generic v;

	/* MCP server group: nested mapping; read enabled, endpoint, timeout,
	 * auth_token indirection, protocol_version, servers mapping. */
	v = fy_get(root, "mcp");
	if (fy_is_mapping(v)) {
		cfg->mcp_enabled = apply_bool(v, "enabled",
			cfg->mcp_enabled);
		cfg->mcp_startup_wait = apply_bool(v, "startup_wait",
			cfg->mcp_startup_wait);
		cfg->mcp_endpoint = fy_get(v, "endpoint",
			cfg->mcp_endpoint ? cfg->mcp_endpoint : NULL);
		cfg->mcp_protocol_version = fy_get(v, "protocol_version",
			cfg->mcp_protocol_version ? cfg->mcp_protocol_version : "2025-11-25");
		cfg->mcp_protocol = fy_get(v, "protocol",
			cfg->mcp_protocol ? cfg->mcp_protocol : "auto");
		cfg->mcp_probe_timeout = (int)fy_get(v, "probe_timeout",
			cfg->mcp_probe_timeout > 0 ? cfg->mcp_probe_timeout : 5);
		cfg->mcp_timeout = (int)fy_get(v, "timeout",
			cfg->mcp_timeout > 0 ? cfg->mcp_timeout : 30);
		cfg->mcp_mrtr_rounds = (int)fy_get(v, "mrtr_rounds",
			cfg->mcp_mrtr_rounds > 0 ? cfg->mcp_mrtr_rounds : 8);
		/*
		 * auth_token is durable configuration, so an unavailable
		 * credential does not make the document invalid. MCP startup
		 * diagnoses an unresolved token for the server that needs it.
		 */
		{
			fy_generic at = fy_get(v, "auth_token", fy_invalid);
			if (fy_is_mapping(at)) {
				if (fy_equal(fy_get(at, "type"), "auto")) {
					cfg->mcp_auth_token = NULL;
					cfg->mcp_auth_token_auto = true;
				} else {
					cfg->mcp_auth_token_auto = false;
					cfg->mcp_auth_token = NULL;
					(void)resolve_secret(cfg,
						&cfg->mcp_auth_token, at);
				}
			}
		}
		cfg->mcp_servers = fy_get(v, "servers", fy_invalid);
	} else {
		/* Flat key fallback for --set mcp/enabled=true etc. */
		cfg->mcp_enabled = apply_bool(root, "mcp/enabled",
			cfg->mcp_enabled);
		cfg->mcp_startup_wait = apply_bool(root, "mcp/startup_wait",
			cfg->mcp_startup_wait);
	}
}


/* Overlay the wire switches and the logging. */
static void config_apply_switches(struct fyai_cfg *cfg, fy_generic root)
{
	fy_generic v;

	cfg->logprobs = apply_bool(root, "logprobs", cfg->logprobs);
	cfg->token_extents = apply_bool(root, "token_extents",
					cfg->token_extents);
	cfg->no_obfuscation = apply_bool(root, "no_obfuscation",
					 cfg->no_obfuscation);
	cfg->whitewash_api_keys = apply_bool(root, "whitewash_api_keys",
					     cfg->whitewash_api_keys);
	cfg->response_chain = apply_bool(root, "response_chain",
					 cfg->response_chain);
	cfg->request_cache = apply_bool(root, "request_cache",
					cfg->request_cache);
	cfg->no_auth = apply_bool(root, "no_auth", cfg->no_auth);

	v = fy_get(root, "logging");
	if (fy_is_mapping(v)) {
		cfg->wire_logging = apply_bool(v, "wire", cfg->wire_logging);
		cfg->stream_logging = apply_bool(v, "stream",
						  cfg->stream_logging);
		cfg->conversation_logging = apply_bool(v, "conversation",
						       cfg->conversation_logging);
		cfg->mcp_logging = apply_bool(v, "mcp", cfg->mcp_logging);
		cfg->transport_logging = apply_bool(v, "transport",
						    cfg->transport_logging);
	}
}


/* Overlay the branch policy, the reasoning and the API grammar. */
static int config_apply_branch(struct fyai_cfg *cfg, fy_generic root)
{
	const struct fyai_grammar *grammar;
	fy_generic v;
	long long t;

	v = fy_get(root, "branch");
	if (!fy_is_invalid(v)) {
		if (!fy_is_mapping(v)) {
			fyai_cfg_error(cfg, "branch must be a mapping");
			return -1;
		}
		if (CONFIG_VALIDATE_ENUM(cfg, v, "on_conflict",
					 "abort", "rebase", "merge", "fork"))
			return -1;
		cfg->branch_on_conflict = fy_get(v, "on_conflict",
						 cfg->branch_on_conflict);
	}

	v = fy_get(root, "compact");
	if (!fy_is_invalid(v)) {
		if (!fy_is_mapping(v)) {
			fyai_cfg_error(cfg, "compact must be a mapping");
			return -1;
		}
		t = fy_get(v, "threshold", (long long)cfg->compact_threshold);
		if (t < 0 || t > 100) {
			fyai_cfg_error(cfg,
				       "compact/threshold must be 0 to 100");
			return -1;
		}
		cfg->compact_threshold = (int)t;
	}

	v = fy_get(root, "reasoning");
	if (!fy_is_invalid(v)) {
		if (!fy_is_mapping(v)) {
			fyai_cfg_error(cfg, "reasoning must be a mapping");
			return -1;
		}
		if (CONFIG_VALIDATE_ENUM(cfg, v, "effort", "none",
					 "minimal", "low", "medium", "high", "xhigh", "max") ||
		    CONFIG_VALIDATE_ENUM(cfg, v, "summary", "none",
					 "auto", "concise", "detailed"))
			return -1;
		/* "none" requests no reasoning field: it equals an empty value. */
		cfg->reasoning_effort = fy_get(v, "effort",
					       cfg->reasoning_effort);
		if (cfg->reasoning_effort && !strcmp(cfg->reasoning_effort, "none"))
			cfg->reasoning_effort = NULL;
		cfg->reasoning_summary = fy_get(v, "summary",
						cfg->reasoning_summary);
		if (cfg->reasoning_summary && !strcmp(cfg->reasoning_summary, "none"))
			cfg->reasoning_summary = NULL;
	}

	v = fy_get(root, "api");
	grammar = fyai_grammar_find(fy_castp(&v, ""));
	if (grammar)
		cfg->api_mode = grammar->mode;
	return 0;
}


/* Overlay the text, theme and branch view of the display group @v. */
static void config_apply_display_text(struct fyai_cfg *cfg, fy_generic v)
{
	fy_generic tbv, preview_width;

	cfg->markdown_mode = fy_get(v, "markdown_mode",
				    cfg->markdown_mode);
	cfg->markdown_update_interval_ms =
		fy_get(v, "markdown_update_interval_ms",
		       cfg->markdown_update_interval_ms);
	cfg->color = fy_get(v, "color", cfg->color);
	cfg->theme = fy_get(v, "theme", cfg->theme);
	cfg->theme_ground = fy_gb_intern_string(cfg->gb,
		fy_get(v, "theme_ground", cfg->theme_ground));
	cfg->theme_ansi = fy_gb_intern_string(cfg->gb,
		fy_get(v, "theme_ansi", cfg->theme_ansi));
	cfg->legibility = fy_get(v, "legibility", cfg->legibility);
	/*
	 * Intern the separators: they are read back only at render time
	 * (well after this doc may be freed), so a raw fy_get pointer to a
	 * short inline string would dangle (see CLAUDE.md fy_castp note).
	 */
	cfg->turn_separator = fy_gb_intern_string(cfg->gb,
		fy_get(v, "turn_separator", cfg->turn_separator));
	cfg->tool_separator = fy_gb_intern_string(cfg->gb,
		fy_get(v, "tool_separator", cfg->tool_separator));
	cfg->section_separator = fy_gb_intern_string(cfg->gb,
		fy_get(v, "section_separator", cfg->section_separator));
	cfg->tool_group_fence = fy_get(v, "tool_group_fence",
				       cfg->tool_group_fence);
	cfg->user_card_fence = fy_get(v, "user_card_fence",
				      cfg->user_card_fence);
	cfg->prompt_marker = fy_gb_intern_string(cfg->gb,
		fy_get(v, "prompt", cfg->prompt_marker));
	cfg->prompt_busy = fy_gb_intern_string(cfg->gb,
		fy_get(v, "prompt_busy", cfg->prompt_busy));
	cfg->prompt_top = fy_gb_intern_string(cfg->gb,
		fy_get(v, "prompt_top", cfg->prompt_top));
	cfg->prompt_bottom = fy_gb_intern_string(cfg->gb,
		fy_get(v, "prompt_bottom", cfg->prompt_bottom));
	cfg->branch_view = fy_gb_intern_string(cfg->gb,
		fy_get(v, "branch_view", cfg->branch_view));
	cfg->branch_preview = fy_gb_intern_string(cfg->gb,
		fy_get(v, "branch_preview", cfg->branch_preview));
	cfg->branch_preview_size = (int)fy_get(v, "branch_preview_size",
					       (long long)cfg->branch_preview_size);
	preview_width = fy_get(v, "branch_preview_width", fy_invalid);
	if (fy_generic_is_int(preview_width))
		cfg->branch_preview_width = (int)fy_number(preview_width, 0);
	else if (fy_equal(preview_width, "half"))
		cfg->branch_preview_width = -50;
	else if (fy_equal(preview_width, "quarter"))
		cfg->branch_preview_width = -25;
	else if (fy_is_string(preview_width))
		cfg->branch_preview_width =
			-(int)strtol(fy_castp(&preview_width, ""), NULL, 10);
	cfg->diagram_theme = fy_gb_intern_string(cfg->gb,
		fy_get(v, "diagram_theme", cfg->diagram_theme));
	cfg->diagram_charset = fy_gb_intern_string(cfg->gb,
		fy_get(v, "diagram_charset", cfg->diagram_charset));
	cfg->diagram_fit = fy_gb_intern_string(cfg->gb,
		fy_get(v, "diagram_fit", cfg->diagram_fit));
	/* Table-border override (int, so no string-lifetime concern). */
	tbv = fy_get(v, "table_border");
	if (fy_equal(tbv, "grid"))
		cfg->table_border = 1;
	else if (fy_equal(tbv, "none"))
		cfg->table_border = 2;
	else if (fy_equal(tbv, "theme"))
		cfg->table_border = 0;
	cfg->tool_preview_lines = fy_get(v, "tool_preview_lines",
					cfg->tool_preview_lines);
	cfg->tool_history_lines = fy_get(v, "tool_history_lines",
					 cfg->tool_history_lines);
	cfg->tile_live_rows = fy_get(v, "tile_live_rows", cfg->tile_live_rows);
	cfg->live_sources = fy_get(v, "live_sources", cfg->live_sources);
	cfg->tool_command_lines = fy_get(v, "tool_command_lines",
					 cfg->tool_command_lines);
}

/* Overlay the work pane of the display group @v. */
static void config_apply_display_work(struct fyai_cfg *cfg, fy_generic v)
{
	fy_generic zoom_rows;

	cfg->session_margin = fy_gb_intern_string(cfg->gb,
		fy_get(v, "session_margin", cfg->session_margin));
	/* Intern work-pane strings beyond the document lifetime. */
	cfg->work_layout = fy_gb_intern_string(cfg->gb,
		fy_get(v, "work_layout", cfg->work_layout));
	cfg->work_position = fy_gb_intern_string(cfg->gb,
		fy_get(v, "work_position", cfg->work_position));
	cfg->editor_mode = fy_gb_intern_string(cfg->gb,
		fy_get(v, "editor", cfg->editor_mode));
	cfg->completion_mode = fy_gb_intern_string(cfg->gb,
		fy_get(v, "completion", cfg->completion_mode));
	cfg->chord_timeout_ms = (int)fy_get(v, "chord_timeout_ms",
					    (long long)cfg->chord_timeout_ms);
	cfg->command_output = fy_gb_intern_string(cfg->gb,
		fy_get(v, "command_output", cfg->command_output));
	cfg->notice_output = fy_gb_intern_string(cfg->gb,
		fy_get(v, "notice_output", cfg->notice_output));
	cfg->command_bg = fy_gb_intern_string(cfg->gb,
		fy_get(v, "command_bg", cfg->command_bg));
	cfg->command_bg_mix = (int)fy_get(v, "command_bg_mix",
					  (long long)cfg->command_bg_mix);
	cfg->tool_display = fy_gb_intern_string(cfg->gb,
		fy_get(v, "tool_display", cfg->tool_display));
	cfg->tool_diff_view = fy_gb_intern_string(cfg->gb,
		fy_get(v, "tool_diff_view", cfg->tool_diff_view));
	cfg->inline_terminal_rows = fy_get(v, "inline_terminal_rows",
					   cfg->inline_terminal_rows);
	cfg->focus_bg = fy_gb_intern_string(cfg->gb,
		fy_get(v, "focus_bg", cfg->focus_bg));
	cfg->focus_mark = fy_gb_intern_string(cfg->gb,
		fy_get(v, "focus_mark", cfg->focus_mark));
	cfg->focus_bg_mix = (int)fy_get(v, "focus_bg_mix",
					(long long)cfg->focus_bg_mix);
	cfg->work_columns = fy_get(v, "work_columns",
				   cfg->work_columns);
	cfg->work_panels = fy_gb_intern_string(cfg->gb,
		fy_get(v, "work_panels", cfg->work_panels));
	cfg->page_layout = fy_gb_intern_string(cfg->gb,
		fy_get(v, "page_layout", cfg->page_layout));
	cfg->work_panel_cols = fy_get(v, "work_panel_cols",
				      cfg->work_panel_cols);
	cfg->work_panel_rows = fy_get(v, "work_panel_rows",
				      cfg->work_panel_rows);
	cfg->work_min_tile_cols = fy_get(v, "work_min_tile_cols",
					 cfg->work_min_tile_cols);
	cfg->work_history_rows = fy_get(v, "work_history_rows",
					cfg->work_history_rows);
	cfg->work_open_delay_ms = fy_get(v, "work_open_delay_ms",
					cfg->work_open_delay_ms);
	cfg->work_max_rows = fy_get(v, "work_max_rows",
				    cfg->work_max_rows);
	zoom_rows = fy_get(v, "work_zoom_rows", fy_invalid);
	if (fy_generic_is_int(zoom_rows)) {
		cfg->work_zoom_fixed_rows = fy_number(zoom_rows, 0);
		cfg->work_zoom_rows = DEFAULT_WORK_ZOOM_ROWS;
	} else if (fy_is_string(zoom_rows)) {
		cfg->work_zoom_rows = fy_gb_intern_string(cfg->gb,
					 fy_castp(&zoom_rows, "full"));
		cfg->work_zoom_fixed_rows = 0;
	}
	cfg->work_frame = fy_gb_intern_string(cfg->gb,
		fy_get(v, "work_frame", cfg->work_frame));
	cfg->work_cap = apply_bool(v, "work_cap", cfg->work_cap);
	cfg->tile_frame = fy_gb_intern_string(cfg->gb,
		fy_get(v, "tile_frame", cfg->tile_frame));
	cfg->terminal_host = fy_gb_intern_string(cfg->gb,
		fy_get(v, "terminal_host", cfg->terminal_host));
	cfg->tile_sep = fy_gb_intern_string(cfg->gb,
		fy_get(v, "tile_sep", cfg->tile_sep));
	cfg->work_controls = fy_gb_intern_string(cfg->gb,
		fy_get(v, "work_controls", cfg->work_controls));
}

/* Overlay the page, the update intervals and the switches of the display group @v. */
static void config_apply_display_misc(struct fyai_cfg *cfg, fy_generic v)
{
	cfg->page_path = fy_gb_intern_string(cfg->gb,
		fy_get(v, "page", cfg->page_path));
	cfg->screen = fy_gb_intern_string(cfg->gb,
		fy_get(v, "screen", cfg->screen));
	cfg->resume_report = fy_gb_intern_string(cfg->gb,
		fy_get(v, "resume_report", cfg->resume_report));
	cfg->program_status = fy_gb_intern_string(cfg->gb,
		fy_get(v, "program_status", cfg->program_status));
	cfg->record_file = fy_gb_intern_string(cfg->gb,
		fy_get(v, "record_file", cfg->record_file));
	cfg->recap_exchanges = fy_get(v, "recap_exchanges",
				      cfg->recap_exchanges);
	cfg->tool_update_interval_ms =
		fy_get(v, "tool_update_interval_ms",
		       cfg->tool_update_interval_ms);
	cfg->idle_poll_ms = fy_get(v, "idle_poll_ms",
				   cfg->idle_poll_ms);
	cfg->tool_detail = fy_get(v, "tool_detail", cfg->tool_detail);
	cfg->markdown = apply_bool(v, "markdown", cfg->markdown);
	cfg->stream = apply_bool(v, "stream", cfg->stream);
	cfg->thinking = apply_bool(v, "thinking", cfg->thinking);
	cfg->transcript_system = apply_bool(v, "transcript_system",
					    cfg->transcript_system);
	cfg->pretty = apply_bool(v, "pretty", cfg->pretty);
	cfg->cache_info = apply_bool(v, "cache_info", cfg->cache_info);
	cfg->stats = apply_bool(v, "stats", cfg->stats);
}

/* Overlay the display group. */
static int config_apply_display(struct fyai_cfg *cfg, fy_generic root)
{
	fy_generic v;

	/* Stylistic options live in the display: group (the only form). */
	v = fy_get(root, "display");
	if (!fy_is_invalid(v)) {
		if (!fy_is_mapping(v)) {
			fyai_cfg_error(cfg, "display must be a mapping");
			return -1;
		}
		if (CONFIG_VALIDATE_ENUM(cfg, v, "markdown_mode",
					 "oneshot", "line", "stream") ||
		    CONFIG_VALIDATE_ENUM(cfg, v, "color",
					 "auto", "off", "on") ||
		    CONFIG_VALIDATE_ENUM(cfg, v, "tool_detail",
					 "none", "brief", "default", "full"))
			return -1;
		config_apply_display_text(cfg, v);
		config_apply_display_work(cfg, v);
		config_apply_display_misc(cfg, v);
	}

	return 0;
}


/*
 * Overlay the keys present in @root onto @cfg. Absent keys leave the
 * existing value untouched, so each layer only overrides what it sets.
 *
 * Returns 0 on success, -1 on a malformed value (e.g. a raw secret).
 */
int fyai_config_apply(struct fyai_cfg *cfg, fy_generic root)
{
	if (fy_is_invalid(root))
		return 0;

	cfg->config_generation++;

	config_apply_api_key(cfg, root);

	if (config_validate_api(cfg, root))
		return -1;
	if (config_apply_model_auth(cfg, root))
		return -1;
	config_apply_request(cfg, root);
	config_apply_shell(cfg, root);
	config_apply_media(cfg, root);
	config_apply_agent(cfg, root);
	config_apply_flags(cfg, root);
	if (config_apply_sandbox(cfg, root))
		return -1;
	config_apply_mcp(cfg, root);
	config_apply_switches(cfg, root);
	if (config_apply_branch(cfg, root))
		return -1;
	if (config_apply_display(cfg, root))
		return -1;

	return 0;
}

/*
 * Parse a YAML config file into a generic. A missing file yields fy_invalid
 * (not an error); a malformed file is an error.
 */
static int parse_config_file(struct fyai_cfg *cfg,
			     struct fy_generic_builder *gb, const char *path,
			     fy_generic *out)
{
	fy_generic root;

	*out = fy_invalid;

	if (!path || access(path, R_OK))
		return 0;

	root = fy_parse_file(gb,
				FYAI_YAML_PARSE_FLAGS, path);
	if (fy_is_invalid(root)) {
		fyai_cfg_error(cfg, "failed to parse config file: %s", path);
		return -1;
	}

	*out = root;
	return 0;
}

/*
 * Walk a config generic and collect, into @acc, the environment-variable
 * names referenced by every `{ type: env, value: NAME }` mapping (the api_key
 * indirections). Returns the (possibly extended) sequence.
 */
static fy_generic collect_env_refs(struct fy_generic_builder *gb,
				   fy_generic v, fy_generic acc)
{
	enum fy_generic_type t;
	const char *name;
	fy_generic item, key, val;

	t = fy_generic_get_type(v);

	if (t == FYGT_MAPPING) {
		if (fy_equal(fy_get(v, "type"), "env")) {
			name = fy_get(v, "value", "");
			if (*name)
				acc = fy_append(gb, acc, name);
		}
		fy_foreach_key_value(key, val, v)
			acc = collect_env_refs(gb, val, acc);
	} else if (t == FYGT_SEQUENCE) {
		fy_foreach(item, v)
			acc = collect_env_refs(gb, item, acc);
	}
	return acc;
}

static bool env_name_allowed(fy_generic names, const char *key)
{
	fy_generic name;
	size_t klen;

	/*
	 * Any provider api-key variable is allowed: the provider is only known
	 * after config load (the model drives it), so we cannot enumerate them
	 * up front. The "_API_KEY" suffix is specific enough for a .env file.
	 */
	klen = strlen(key);
	if (klen > 8 && !strcmp(key + klen - 8, "_API_KEY"))
		return true;

	fy_foreach(name, names)
		if (!strcmp(fy_castp(&name, ""), key))
			return true;
	return false;
}

static bool valid_env_key(const char *k)
{
	if (!isalpha((unsigned char)*k) && *k != '_')
		return false;
	for (k++; *k; k++)
		if (!isalnum((unsigned char)*k) && *k != '_')
			return false;
	return true;
}

/* Reject `${VAR}` and `$VAR` -- we do not perform variable substitution. */
static bool has_substitution(const char *s)
{
	for (; *s; s++)
		if (*s == '$' &&
		    (s[1] == '{' || s[1] == '_' || isalpha((unsigned char)s[1])))
			return true;
	return false;
}

static char *strip(char *s)
{
	char *end;

	while (isspace((unsigned char)*s))
		s++;
	end = s + strlen(s);
	while (end > s && isspace((unsigned char)end[-1]))
		*--end = '\0';
	return s;
}

/*
 * Apply one line of a --env file. Accepts blank/comment lines, `KEY=VALUE`
 * and `export KEY=VALUE`, with the value optionally wrapped in single or
 * double quotes. Variable substitution is rejected. Only names present in
 * @names (the in-use config-export set) are exported; others are silently
 * ignored.
 */
static int env_apply_line(struct fyai_cfg *cfg, char *line, fy_generic names,
			  const char *path, int lineno)
{
	char *p;
	char *eq;
	char *key;
	char *val;
	size_t vl;

	p = strip(line);

	if (!*p || *p == '#')
		return 0;

	if (!strncmp(p, "export", 6) && isspace((unsigned char)p[6]))
		p = strip(p + 6);

	eq = strchr(p, '=');
	if (!eq) {
		fyai_cfg_error(cfg, "%s:%d: expected KEY=VALUE", path, lineno);
		return -1;
	}
	*eq = '\0';
	key = strip(p);
	val = strip(eq + 1);

	if (!valid_env_key(key)) {
		fyai_cfg_error(cfg, "%s:%d: invalid variable name '%s'",
			       path, lineno, key);
		return -1;
	}

	vl = strlen(val);
	if (vl >= 2 &&
	    ((val[0] == '"' && val[vl - 1] == '"') ||
	     (val[0] == '\'' && val[vl - 1] == '\''))) {
		val[vl - 1] = '\0';
		val++;
	} else if (val[0] == '"' || val[0] == '\'') {
		fyai_cfg_error(cfg, "%s:%d: unterminated quote", path, lineno);
		return -1;
	}

	if (has_substitution(val)) {
		fyai_cfg_error(cfg, "%s:%d: variable substitution is not supported",
			       path, lineno);
		return -1;
	}

	/* A supervisor holds no credential: the transport has the keys. */
	if (env_name_allowed(names, key) &&
	    !(fyai_transport_supervised() && fyai_env_is_credential(key)))
		setenv(key, val, 1);
	return 0;
}

static int load_env_file(struct fyai_cfg *cfg, const char *path,
			 fy_generic names)
{
	char *content;
	char *p;
	char *nl;
	size_t len;
	int lineno;
	int rc;

	rc = 0;
	lineno = 0;
	content = fyut_read_text_file(path);
	if (!content) {
		fyai_cfg_error(cfg, "--env: cannot read %s", path);
		return -1;
	}

	for (p = content; *p; ) {
		nl = strchr(p, '\n');
		if (nl)
			*nl = '\0';
		len = strlen(p);
		if (len && p[len - 1] == '\r')
			p[len - 1] = '\0';

		if (env_apply_line(cfg, p, names, path, ++lineno)) {
			rc = -1;
			break;
		}
		if (!nl)
			break;
		p = nl + 1;
	}

	free(content);
	return rc;
}

/*
 * Project instruction files (AGENTS.md, then CLAUDE.md), the cross-tool
 * convention for repo-scoped agent guidance. Discovered from the project root
 * down to the cwd so the most specific directory's guidance appears last
 * (closest to the model's recent context), preceded by a global layer under
 * $XDG_CONFIG_HOME/fyai. Each file is fenced with a header naming its path.
 * The combined text is appended to the base system prompt at runtime; the
 * canonical system turn then freezes it for the conversation.
 */
static const char *const fyai_instr_names[] = { "AGENTS.md", "CLAUDE.md" };

/* Bounded content-hash set for instruction-file deduplication. */
#define FYAI_INSTR_MAX_SEEN	64

struct instr_seen {
	struct fy_blake3_hasher *hasher;
	size_t n;
	uint8_t hash[FYAI_INSTR_MAX_SEEN][FY_BLAKE3_OUT_LEN];
};

/* Record @content and return true if its hash was recorded already. */
static bool instr_seen_add(struct instr_seen *seen, const char *content,
			   size_t clen)
{
	const uint8_t *out;
	size_t i;

	if (!seen || !seen->hasher || seen->n >= ARRAY_SIZE(seen->hash))
		return false;
	out = fy_blake3_hash(seen->hasher, content, clen);
	if (!out)
		return false;
	for (i = 0; i < seen->n; i++) {
		if (!memcmp(seen->hash[i], out, FY_BLAKE3_OUT_LEN))
			return true;
	}
	memcpy(seen->hash[seen->n++], out, FY_BLAKE3_OUT_LEN);
	return false;
}

/* Release the hasher; a NULL one means the creation failed. */
static void instr_seen_cleanup(struct instr_seen *seen)
{
	if (seen->hasher) {
		fy_blake3_hasher_destroy(seen->hasher);
		seen->hasher = NULL;
	}
}

/* Append "\n\n# <label>\n\n<file contents>" to *buf (realloc'd) when @path is
 * readable. Silently skips a missing or unreadable file, and one whose contents
 * were gathered already. */
static void instr_append_file(char **buf, size_t *len, const char *path,
			      struct instr_seen *seen)
{
	char *content, *nb;
	size_t clen, hlen, need;
	int n;

	content = fyut_read_text_file(path);
	if (!content)
		return;
	clen = strlen(content);
	if (instr_seen_add(seen, content, clen)) {
		free(content);
		return;
	}
	/* header + path + two blank lines + content + NUL */
	hlen = strlen("\n\n# ") + strlen(path) + strlen("\n\n");
	need = *len + hlen + clen + 1;
	nb = realloc(*buf, need);
	if (!nb) {
		free(content);
		return;
	}
	*buf = nb;
	n = snprintf(*buf + *len, hlen + clen + 1, "\n\n# %s\n\n%s",
		     path, content);
	if (n > 0)
		*len += (size_t)n;
	free(content);
}

/* Read AGENTS.md then CLAUDE.md in @dir into the accumulator. */
static void instr_append_dir(char **buf, size_t *len, const char *dir,
			     struct instr_seen *seen)
{
	char path[PATH_MAX];
	size_t i;

	for (i = 0; i < ARRAY_SIZE(fyai_instr_names); i++) {
		if (snprintf(path, sizeof(path), "%s/%s", dir,
			     fyai_instr_names[i]) >= (int)sizeof(path))
			continue;
		instr_append_file(buf, len, path, seen);
	}
}

/* True when @dir carries a project marker (.git or .fyai). */
static bool dir_is_project_root(const char *dir)
{
	char probe[PATH_MAX];

	if (snprintf(probe, sizeof(probe), "%s/.git", dir) < (int)sizeof(probe) &&
	    !access(probe, F_OK))
		return true;
	if (snprintf(probe, sizeof(probe), "%s/.fyai", dir) < (int)sizeof(probe) &&
	    !access(probe, F_OK))
		return true;
	return false;
}

/*
 * Nearest project root at or above the cwd (first ancestor carrying a
 * .git/.fyai marker), as a malloc'd absolute path the caller frees, or NULL
 * when none is found before the filesystem root. Used to scope the tool
 * sandbox to the project.
 */
char *fyai_discover_project_root(void)
{
	char cwd[PATH_MAX];

	if (!getcwd(cwd, sizeof(cwd)))
		return NULL;
	return fyai_discover_project_root_from(cwd);
}

char *fyai_discover_project_root_from(const char *dir)
{
	char *cur, *slash, *out = NULL;

	cur = strdup(dir);
	if (!cur)
		return NULL;
	for (;;) {
		if (dir_is_project_root(cur)) {
			out = cur;
			return out;
		}
		slash = strrchr(cur, '/');
		if (!slash || slash == cur)
			break;
		*slash = '\0';
	}
	free(cur);
	return NULL;
}

/*
 * Discover the project instruction text, or NULL when there is none. Ordered
 * outermost-first: the global config dir, then the project root down to the
 * cwd. When no project marker (.git/.fyai) is found between the cwd and the
 * filesystem root, only the cwd is consulted (we never walk the whole tree to
 * / reading stray AGENTS.md files). Returns a malloc'd string; caller frees.
 */
char *fyai_project_instructions(void)
{
	char cwd[PATH_MAX];
	char *ancestors[64];
	char *cur, *slash, *dir, *buf = NULL;
	struct fy_blake3_hasher_cfg hcfg;
	struct instr_seen seen;
	const char *xdg, *home;
	size_t len = 0, n = 0, i;
	bool found_root = false;

	memset(&seen, 0, sizeof(seen));
	memset(&hcfg, 0, sizeof(hcfg));
	seen.hasher = fy_blake3_hasher_create(&hcfg);

	/* Global layer: $XDG_CONFIG_HOME/fyai (or ~/.config/fyai). */
	xdg = getenv("XDG_CONFIG_HOME");
	home = getenv("HOME");
	if (xdg && *xdg) {
		if (asprintf(&dir, "%s/fyai", xdg) != -1) {
			instr_append_dir(&buf, &len, dir, &seen);
			free(dir);
		}
	} else if (home && *home) {
		if (asprintf(&dir, "%s/.config/fyai", home) != -1) {
			instr_append_dir(&buf, &len, dir, &seen);
			free(dir);
		}
	}

	if (!getcwd(cwd, sizeof(cwd))) {
		instr_seen_cleanup(&seen);
		return buf;
	}

	/* Collect cwd and its ancestors up to (and including) the project
	 * root; abandon the ancestor set if no root marker is found. */
	cur = strdup(cwd);
	if (!cur) {
		instr_seen_cleanup(&seen);
		return buf;
	}
	for (;;) {
		if (n >= ARRAY_SIZE(ancestors)) {
			found_root = false;
			break;
		}
		ancestors[n] = strdup(cur);
		if (!ancestors[n])
			break;
		n++;
		if (dir_is_project_root(cur)) {
			found_root = true;
			break;
		}
		slash = strrchr(cur, '/');
		if (!slash || slash == cur)	/* reached the fs root */
			break;
		*slash = '\0';
	}
	free(cur);

	/* Outermost-first: the root is the last collected ancestor. */
	if (found_root) {
		for (i = n; i-- > 0; )
			instr_append_dir(&buf, &len, ancestors[i], &seen);
	} else {
		instr_append_dir(&buf, &len, cwd, &seen);
	}
	for (i = 0; i < n; i++)
		free(ancestors[i]);
	instr_seen_cleanup(&seen);

	return buf;
}

/*
 * Deep-merge @over onto @base: mappings merge key-wise recursively, any
 * other type (scalars, sequences) is replaced wholesale by @over. Either
 * side may be fy_invalid, meaning "absent".
 */
static fy_generic config_merge(struct fy_generic_builder *gb,
			       fy_generic base, fy_generic over)
{
	fy_generic key, val, bval, out;

	if (fy_is_invalid(over))
		return base;
	if (fy_is_invalid(base) ||
	    !fy_is_mapping(base) || !fy_is_mapping(over))
		return over;

	out = base;
	fy_foreach_key_value(key, val, over) {
		bval = fy_get(out, key, fy_invalid);
		if (fy_is_mapping(bval) && fy_is_mapping(val))
			val = config_merge(gb, bval, val);
		/* A layer repeats most of what is below it: keep the object
		 * that is there, and spare an assoc that copies the mapping. */
		if (fy_is_valid(bval) && fy_equal(bval, val))
			continue;
		out = fy_assoc(gb, out, key, val);
	}
	return out;
}

int fyai_config_load(struct fyai_cfg *cfg,
		     const char *cli_config, const char *cli_env)
{
	struct fy_generic_builder *gb;
	fy_generic root_explicit;
	fy_generic root_repo;
	fy_generic root_user;
	fy_generic names;
	char *user_path;
	const char *branch;
	size_t i;
	int rc;

	if (!cfg || !cfg->gb)
		return -1;

	gb = cfg->gb;

	root_explicit = fy_invalid;
	root_user = fy_invalid;
	if (!fy_is_mapping(cfg->reload_state)) {
		user_path = user_config_path();
		rc = parse_config_file(cfg, gb, user_path, &root_user);
		free(user_path);
		if (rc)
			return -1;
	}

	/* Load the catalogue and selected branch configuration. */
	branch = NULL;
	if (fyai_peek_arena_config(cfg->view.arena ? cfg->view.arena :
				   fy_is_mapping(cfg->reload_state) ?
				   cfg->arena_dir : NULL,
				   cfg->branch_explicit ? cfg->branch : NULL,
				   cfg->root_spec, gb, &root_repo, &cfg->catalog,
				   &branch, &cfg->root_ref))
		return -1;
	if (branch && !cfg->branch_explicit)
		cfg->branch = branch;

	/* An explicitly named config file must exist and parse. */
	if (cli_config) {
		if (access(cli_config, R_OK)) {
			fyai_cfg_error(cfg, "cannot read %s", cli_config);
			return -1;
		}
		if (parse_config_file(cfg, gb, cli_config, &root_explicit))
			return -1;
		/* Validate an explicit file before merging it into the configuration. */
		if (fy_is_valid(root_explicit) &&
		    fyai_config_validate_schema(cfg, root_explicit, cli_config))
			return -1;
	}

	/*
	 * Apply a --env file before any secret is resolved, restricted to the
	 * variables fyai uses: the direct OPENAI_* names plus every variable
	 * named by a `type: env` mapping anywhere in the configs.
	 */
	if (cli_env) {
		names = fy_seq_empty;
		for (i = 0; i < sizeof(fyai_env_direct) /
				sizeof(fyai_env_direct[0]); i++)
			names = fy_append(gb, names, fyai_env_direct[i]);
		names = collect_env_refs(gb, root_user, names);
		names = collect_env_refs(gb, root_repo, names);
		names = collect_env_refs(gb, root_explicit, names);

		if (load_env_file(cfg, cli_env, names))
			return -1;
	}

	/*
	 * The single configuration source: the arena config is the base (the
	 * user file only bootstraps a project with no arena config yet), with
	 * an explicit --config merged on top. One document, one apply pass;
	 * `config effective` emits it verbatim.
	 */
	cfg->config_doc = fy_is_mapping(cfg->reload_state) ?
		fy_get(cfg->reload_state, "config", fy_invalid) :
		config_merge(gb, fy_is_valid(root_repo) ? root_repo : root_user,
			     root_explicit);
	if (fy_is_mapping(cfg->reload_state) && !fy_is_mapping(cfg->config_doc)) {
		fyai_cfg_error(cfg, "reload: invalid saved configuration");
		return -1;
	}
	if (fy_is_mapping(cfg->reload_state) &&
	    fyai_config_validate_document(cfg, cfg->config_doc,
					  "reload config"))
		return -1;
	/*
	 * Treat explicit --config as a process-lifetime CLI override layer
	 * overlaid above branch configuration on config derive. Reloads
	 * restore their saved document instead.
	 */
	cfg->config_cli = !fy_is_mapping(cfg->reload_state) &&
			  fy_is_mapping(root_explicit) ?
			  root_explicit : fy_invalid;
	if (fyai_config_apply(cfg, cfg->config_doc))
		return -1;

	return 0;
}

/* Parse a --set value as a YAML flow document into a typed generic. */
static fy_generic config_parse_value(struct fy_generic_builder *gb,
				     const char *value)
{
	return fy_parse(gb, value,
			FYAI_YAML_PARSE_FLAGS | FYOPPF_INPUT_TYPE_STRING, NULL);
}

/*
 * A branch configuration edit takes precedence over CLI overrides.
 * Pass NULL to clear all overrides.
 */
static void config_cli_forget(struct fyai_cfg *cfg, const char *key)
{
	fy_generic cli;

	if (!fy_is_valid(cfg->config_cli))
		return;
	if (!key) {
		cfg->config_cli = fy_invalid;
		return;
	}
	cli = fy_delete_at_pathstr(cfg->gb, cfg->config_cli, key);
	if (fy_is_valid(cli))
		cfg->config_cli = cli;
	/* A model edit replaces the derived grammar and endpoint too. */
	if (!strcmp(key, "model")) {
		cli = fy_delete_at_pathstr(cfg->gb, cfg->config_cli, "api");
		if (fy_is_valid(cli))
			cfg->config_cli = cli;
		cli = fy_delete_at_pathstr(cfg->gb, cfg->config_cli, "api_url");
		if (fy_is_valid(cli))
			cfg->config_cli = cli;
	}
}

int fyai_cfg_ignore_path(struct fyai_cfg *cfg, const char *path)
{
	char dir[PATH_MAX], real[PATH_MAX], full[PATH_MAX];
	const char *slash, *name;
	fy_generic paths;
	int n;

	slash = strrchr(path, '/');
	name = slash ? slash + 1 : path;
	n = snprintf(dir, sizeof(dir), "%.*s", slash ? (int)(slash - path) + 1 : 1,
		     slash ? path : ".");
	fyai_cfg_error_check(cfg, n > 0 && (size_t)n < sizeof(dir), err,
			     "ignore: path too long: %s", path);
	/* The file may not exist yet: resolve its directory. */
	fyai_cfg_error_check(cfg, realpath(dir, real), err,
			     "ignore: cannot resolve %s: %s", dir, strerror(errno));
	n = snprintf(full, sizeof(full), "%s%s%s", real,
		     strcmp(real, "/") ? "/" : "", name);
	fyai_cfg_error_check(cfg, n > 0 && (size_t)n < sizeof(full), err,
			     "ignore: path too long: %s", path);
	paths = fy_is_sequence(cfg->ignore_paths) ? cfg->ignore_paths : fy_seq_empty;
	paths = fy_append(cfg->gb, paths, fy_value(cfg->gb, full));
	fyai_cfg_error_check(cfg, fy_is_valid(paths), err,
			     "ignore: cannot keep %s", full);
	cfg->ignore_paths = paths;
	return 0;
err:
	return -1;
}

int fyai_config_set(struct fyai_ctx *ctx, const char *key, const char *value)
{
	struct fy_generic_builder *gb = ctx->arena->gb;
	fy_generic report;
	fy_generic root, v;

	if (!gb) {
		fyai_error(ctx, "no arena; run fyai init");
		return -1;
	}
	v = config_parse_value(gb, value);
	if (fy_is_invalid(v)) {
		fyai_error(ctx, "cannot parse value '%s'", value);
		return -1;
	}
	root = fy_is_valid(ctx->bstate->config) ?
	       ctx->bstate->config : fy_map_empty;
	root = fy_set_at_pathstr(gb, root, key, v);
	if (fy_is_invalid(root)) {
		fyai_error(ctx, "set failed");
		return -1;
	}
	report = fyai_config_validate_report(ctx->cfg, root, "config");
	if (config_report_commit(ctx->cfg, report, &root)) {
		return -1;
	}
	/* The merged doc tracks the edit (validated form, including any
	 * re-derived model_info: block) so the effective view and this run
	 * stay on the single source. */
	ctx->cfg->config_doc = config_doc_mirror_key(gb, ctx->cfg->config_doc,
						     root, key);
	ctx->cfg->config_doc = config_doc_mirror_key(gb, ctx->cfg->config_doc,
						     root, "model_info");
	/* A model edit also replaces the derived grammar and endpoint. */
	if (!strcmp(key, "model")) {
		ctx->cfg->config_doc = config_doc_mirror_key(gb,
				ctx->cfg->config_doc, root, "api");
		ctx->cfg->config_doc = config_doc_mirror_key(gb,
				ctx->cfg->config_doc, root, "api_url");
	}
	config_cli_forget(ctx->cfg, key);
	return fyai_publish_root(ctx, root, fy_invalid, fy_invalid);
}

int fyai_config_set_generic(struct fyai_ctx *ctx, const char *key,
			    fy_generic value)
{
	fy_generic emitted;
	const char *text;
	int rc;

	emitted = fy_emit(ctx->arena->gb, value,
			 FYAI_YAML_EMIT_FLAGS | FYOPEF_STYLE_ONELINE, NULL);
	fyai_error_check(ctx, fy_is_valid(emitted), err_out,
			 "could not emit configuration value");
	text = fy_castp(&emitted, "");
	rc = fyai_config_set(ctx, key, text);
	fyai_error_check(ctx, !rc, err_out,
			 "could not set configuration value");
	return 0;

err_out:
	return -1;
}

/*
 * Replay the pending --set/--delete/--get ops against the open arena, in order:
 * sets and deletes mutate (and, unless transient, persist) the arena config;
 * gets print the effective value. Runs once storage is open.
 */
int fyai_apply_config_ops(struct fyai_ctx *ctx)
{
	struct fyai_cfg *cfg = ctx->cfg;
	struct fyai_config_op *co;
	fy_generic report;
	fy_generic root, v;
	bool dirty;
	size_t i;

	if (!config_has_command_ops(cfg))
		return 0;
	/* Only the remote worker has an arena and can apply these options. */
	if (cfg->remote)
		return 0;
	/*
	 * No working builder means no arena is open. Tell the two causes
	 * apart: a NO_STORAGE verb (auth) never opens one however well
	 * initialized the project is, so "run fyai init" would be a lie.
	 */
	if (!ctx->arena->gb) {
		if (fyai_cfg_no_storage(cfg))
			fyai_error(ctx, "--set/--get/--delete are not available for '%s'; it runs without arena storage",
				fyai_cfg_verb(cfg) ?
					fyai_cfg_verb(cfg)->name : "this command");
		else
			fyai_error(ctx, "--set/--get/--delete need an arena; run fyai init");
		return -1;
	}
	root = fy_is_valid(ctx->bstate->config) ?
	       ctx->bstate->config : fy_map_empty;
	dirty = false;
	for (i = 0; i < cfg->config_op_count; i++) {
		co = &cfg->config_ops[i];
		if (!co->command)
			continue;
		switch (co->op) {
		case 's':
			v = config_parse_value(ctx->arena->gb, co->value);
			if (fy_is_invalid(v)) {
				fyai_error(ctx, "cannot parse value '%s'",
					co->value);
				return -1;
			}
			root = fy_set_at_pathstr(ctx->arena->gb, root, co->key, v);
			if (fy_is_invalid(root)) {
				fyai_error(ctx, "set failed");
				return -1;
			}
			dirty = co->persistent || dirty;
			break;
		case 'd':
			root = fy_delete_at_pathstr(ctx->arena->gb, root, co->key);
			if (fy_is_invalid(root)) {
				fyai_error(ctx, "delete failed");
				return -1;
			}
			dirty = co->persistent || dirty;
			break;
		case 'g':
			v = fy_get_at_pathstr(ctx->arena->gb, root, co->key);
			if (fy_is_invalid(v)) {
				fyai_error(ctx, "key '%s' not set",
					co->key);
				return -1;
			}
			(void)fy_emit(v, FYOPEF_DISABLE_DIRECTORY |
					 FYOPEF_OUTPUT_TYPE_STDOUT |
					 FYOPEF_MODE_YAML_1_2 |
					 FYOPEF_STYLE_ONELINE |
					 FYOPEF_WIDTH_INF, NULL);
			break;
		default:
			break;
		}
	}
	if (dirty) {
		report = fyai_config_validate_report(cfg, root, "config");
		if (config_report_commit(ctx->cfg, report, &root))
			return -1;
		if (fyai_publish_root(ctx, root, fy_invalid, fy_invalid))
			return -1;
	}
	return 0;
}

static int config_doc_finalize(struct fyai_cfg *cfg)
{
	struct fyai_cfg tmp;

	tmp = *cfg;
	/* The copy only checks the document: what it raises is raised again
	 * when the real configuration resolves. */
	tmp.diag = NULL;
	if (fyai_config_resolve_model(&tmp))
		return -1;
	if (fyai_config_grammar_gate(&tmp))
		return -1;
	return 0;
}

static fy_generic config_problem_add(struct fy_generic_builder *gb,
				       fy_generic problems,
				       const char *fmt, ...)
{
	va_list ap;
	char *msg = NULL;
	fy_generic out;
	int rc;

	va_start(ap, fmt);
	rc = vasprintf(&msg, fmt, ap);
	va_end(ap);
	if (rc < 0 || !msg)
		return problems;
	out = fy_append(gb, problems, msg);
	free(msg);
	return out;
}

static bool config_problem_any(fy_generic problems)
{
	fy_generic problem;

	fy_foreach(problem, problems)
		return true;
	return false;
}

static fy_generic config_change_add(struct fy_generic_builder *gb,
				    fy_generic changes, const char *path,
				    const char *action, fy_generic before,
				    fy_generic after)
{
	return fy_append(gb, changes,
			 fy_mapping("path", path,
				    "action", action,
				    "before", fy_is_valid(before) ?
					      before : fy_null,
				    "after", fy_is_valid(after) ?
					     after : fy_null));
}

/*
 * On a model change that lands on a catalogue entry, clear `api`/`api_url`
 * and re-derive them from the catalogue - the same explicit values `fyai init`
 * would produce importing a fresh sample. A no-op when the model resolved to
 * the same catalogue entry as before, so an explicit grammar switch on the
 * current model stands.
 *
 * The grammar comes from the new provider in enum order (the richest it
 * offers), and never from the value @doc carries, which is as likely to be a
 * forced fallback as a choice: a provider offering only chat-completions
 * leaves `api: chat-completions` behind, and carrying that over as a
 * preference pinned every later model to the poorer grammar (responses ->
 * chat -> chat across openai -> deepseek -> openai).
 */
static fy_generic config_doc_sync_derived_api(struct fy_generic_builder *gb,
					      fy_generic cat_prov,
					      fy_generic doc,
					      fy_generic *changesp)
{
	const struct fyai_grammar *grammar;
	fy_generic cat_ep, before, after, new_api, new_api_url;

	doc = fy_delete_at_pathstr(gb, doc, "api");
	doc = fy_delete_at_pathstr(gb, doc, "api_url");

	cat_ep = fy_invalid;
	fyai_grammar_foreach(grammar) {
		cat_ep = fyai_catalog_endpoint(cat_prov, grammar->mode);
		if (fy_is_valid(cat_ep))
			break;
	}
	if (!grammar)
		return doc;

	new_api = fy_value(grammar->name);
	new_api_url = fy_stringf("%s%s", fy_get(cat_prov, "root_url", ""),
				 fy_get(cat_ep, "endpoint", ""));

	before = fy_invalid;
	doc = fy_set_at_pathstr(gb, doc, "api", new_api);
	if (changesp) {
		after = fy_get(doc, "api");
		*changesp = config_change_add(gb, *changesp, "api",
					      "changed", before, after);
	}

	before = fy_invalid;
	doc = fy_set_at_pathstr(gb, doc, "api_url", new_api_url);
	if (changesp) {
		after = fy_get(doc, "api_url");
		*changesp = config_change_add(gb, *changesp, "api_url",
					      "changed", before, after);
	}
	return doc;
}

/*
 * Re-derive the read-only `model_info:` block on @doc from @catalog: the full
 * models[] entry for the configured model, plus `canonical_provider` (the
 * default, unprefixed provider offering it). Keyed off `model`, honouring a
 * `provider/` prefix only when it names a catalogue provider (same rule as
 * fyai_config_resolve_model). Removed entirely when the model is unknown to
 * @catalog, so switching to an uncatalogued model drops stale properties.
 * A model change onto a known catalogue entry also re-derives `api`/
 * `api_url` (config_doc_sync_derived_api) from the pinned provider, or else
 * from the canonical one.
 */
static bool config_api_url_is_derived(fy_generic catalog, const char *url);

/* True when @url is the URL of one of the endpoints of @prov. */
static bool config_provider_has_url(fy_generic prov, const char *url)
{
	const char *root = fy_get(prov, "root_url", "");
	size_t n = strlen(root);
	fy_generic ep;

	/* A plain compare: no per-endpoint copy of the URL on the stack. */
	fy_foreach(ep, fy_get(prov, "endpoints", fy_seq_empty)) {
		const char *endpoint = fy_get(ep, "endpoint", "");

		if (!strncmp(url, root, n) && !strcmp(url + n, endpoint))
			return true;
	}
	return false;
}

static fy_generic catalog_sync_config_doc(struct fy_generic_builder *gb,
					  fy_generic catalog, fy_generic doc,
					  fy_generic *changesp)
{
	fy_generic model_v, cat_model, cat_prov, pinned, block, before, after;
	fy_generic api_prov;
	const char *model, *bare, *slash, *url;
	char *pfx;

	model_v = fy_get(doc, "model");
	model = fy_castp(&model_v, "");
	bare = model;
	pinned = fy_invalid;
	slash = (model && *model) ? strchr(model, '/') : NULL;
	if (slash) {
		pfx = strndup(model, slash - model);
		if (pfx) {
			pinned = fyai_catalog_provider(catalog, pfx);
			if (fy_is_valid(pinned))
				bare = slash + 1;
			free(pfx);
		}
	}

	cat_model = fyai_catalog_resolved_model(catalog, bare);
	before = fy_get(doc, "model_info");
	if (fy_is_invalid(cat_model)) {
		if (fy_is_invalid(before))
			return doc;
		doc = fy_delete_at_pathstr(gb, doc, "model_info");
		if (changesp)
			*changesp = config_change_add(gb, *changesp, "model_info",
						      "removed", before, fy_invalid);
		return doc;
	}

	cat_prov = fyai_catalog_provider_for_model(catalog, bare, NULL);
	block = fy_assoc(gb, cat_model, "canonical_provider",
			 fy_is_valid(cat_prov) ?
				 fy_get(cat_prov, "name", "") : "");
	api_prov = fy_is_valid(pinned) ? pinned : cat_prov;
	if (fy_equal(before, block)) {
		/*
		 * The same model at another provider (`baz` to `prov/baz`)
		 * leaves model_info as it is; a URL derived for another
		 * provider must still follow, or the key goes there.
		 */
		url = fy_get(doc, "api_url", "");
		if (fy_is_invalid(api_prov) || !*url ||
		    !config_api_url_is_derived(catalog, url) ||
		    config_provider_has_url(api_prov, url))
			return doc;
	} else {
		doc = fy_set_at_pathstr(gb, doc, "model_info", block);
		if (changesp) {
			after = fy_get(doc, "model_info");
			*changesp = config_change_add(gb, *changesp,
					"model_info",
					fy_is_invalid(before) ?
					"added" : "changed", before, after);
		}
	}
	if (fy_is_valid(api_prov))
		doc = config_doc_sync_derived_api(gb, api_prov, doc, changesp);
	return doc;
}

fy_generic fyai_config_sync_catalog(struct fy_generic_builder *gb,
				    fy_generic catalog, fy_generic config_doc)
{
	return catalog_sync_config_doc(gb, catalog, config_doc, NULL);
}

static fy_generic config_doc_sanitize(struct fyai_cfg *cfg, fy_generic doc,
				      fy_generic *changesp)
{
	const struct fyai_grammar *grammar;
	fy_generic changes, before, after;
	fy_generic api;
	bool builtin_shell, tools, logprobs;
	long long top_logprobs;

	changes = fy_seq_empty;

	api = fy_get(doc, "api");
	grammar = fyai_grammar_find(fy_castp(&api, ""));

	top_logprobs = fy_get(doc, "top_logprobs", -1LL);
	logprobs = fy_get(doc, "logprobs", false);
	if (top_logprobs >= 0 && !logprobs) {
		before = fy_get(doc, "logprobs");
		doc = fy_set_at_pathstr(cfg->gb, doc, "logprobs", true);
		after = fy_get(doc, "logprobs");
		changes = config_change_add(cfg->gb, changes, "logprobs",
					    fy_is_invalid(before) ?
					    "added" : "changed",
					    before, after);
	}

	builtin_shell = fy_get(doc, "builtin_shell", false);
	tools = fy_get(doc, "tools", false);
	if (grammar && !grammar->builtin_shell && builtin_shell) {
		before = fy_get(doc, "builtin_shell");
		doc = fy_set_at_pathstr(cfg->gb, doc, "builtin_shell", false);
		after = fy_get(doc, "builtin_shell");
		changes = config_change_add(cfg->gb, changes, "builtin_shell",
					    "changed", before, after);
		if (!tools) {
			before = fy_get(doc, "tools");
			doc = fy_set_at_pathstr(cfg->gb, doc, "tools", true);
			after = fy_get(doc, "tools");
			changes = config_change_add(cfg->gb, changes, "tools",
						    fy_is_invalid(before) ?
						    "added" : "changed",
						    before, after);
		}
	}

	doc = catalog_sync_config_doc(cfg->gb,
				      fyai_catalog_effective(cfg->catalog, cfg->gb),
				      doc, &changes);

	*changesp = changes;
	return doc;
}

/*
 * Mirror @key from @root into @config_doc: set when present in @root, delete
 * when absent (and only if @config_doc actually carries it, since deleting a
 * missing key is an error).
 */
static fy_generic config_doc_mirror_key(struct fy_generic_builder *gb,
					fy_generic config_doc, fy_generic root,
					const char *key)
{
	fy_generic v;

	v = fy_get_at_pathstr(gb, root, key);
	if (fy_is_valid(v))
		return fy_set_at_pathstr(gb,
				fy_is_valid(config_doc) ?
					config_doc : fy_map_empty,
				key, v);
	if (fy_is_invalid(config_doc) ||
	    fy_is_invalid(fy_get_at_pathstr(gb, config_doc, key)))
		return config_doc;
	return fy_delete_at_pathstr(gb, config_doc, key);
}

static fy_generic config_validate_report_shallow(struct fyai_cfg *cfg,
						 fy_generic doc,
						 const char *origin)
{
	fy_generic problems, v, schema, schema_report, schema_problems, p;

	problems = fy_seq_empty;
	if (!fy_is_mapping(doc))
		problems = config_problem_add(cfg->gb, problems,
				"%s is not a YAML mapping", origin);
	if (fyai_config_has_raw_secret(doc))
		problems = config_problem_add(cfg->gb, problems,
				"%s carries a raw api_key; use { type: env|secret, value: NAME }",
				origin);
	if (!fy_is_mapping(doc))
		goto out;
	v = fy_get(doc, "api_key");
	if (fy_is_mapping(v) &&
	    fy_any_equal(fy_get(v, "type"), "env", "secret") &&
	    !*fy_get(v, "value", ""))
		problems = config_problem_add(cfg->gb, problems,
				"%s: api_key.value is required for type %s", origin,
				fy_get(v, "type", ""));

	/*
	 * Structural/type/enum check against the vendored JSON Schema
	 * (data/config.schema.yaml), ahead of the semantic checks below -
	 * catches shape errors (wrong type, bad enum value, missing required
	 * api_key.value, ...) with one rule set shared with `config
	 * validate`/`config schema` instead of duplicating them by hand.
	 */
	schema = fyai_config_schema(cfg->gb);
	schema_report = fyai_schema_validate(cfg->gb, schema, doc);
	if (!fyai_schema_valid(schema_report)) {
		schema_problems = fy_get(schema_report, "problems", fy_seq_empty);
		fy_foreach(p, schema_problems)
			problems = config_problem_add(cfg->gb, problems,
					"%s: schema: %s", origin,
					fy_castp(&p, ""));
	}

	v = fy_get(doc, "api");
	if (!fy_is_invalid(v) &&
	    !fyai_grammar_find(fy_castp(&v, "")))
		problems = config_problem_add(cfg->gb, problems,
				"invalid api '%s' (" FYAI_GRAMMAR_NAMES ")",
				fy_str(v));

	v = fy_get(doc, "reasoning");
	if (!fy_is_invalid(v) && !fy_is_mapping(v))
		problems = config_problem_add(cfg->gb, problems,
				"reasoning must be a mapping");
	if (fy_is_mapping(v)) {
		fy_generic e, s;

		e = fy_get(v, "effort");
		if (!fy_is_invalid(e) &&
		    !config_contains(fy_sequence("none", "minimal", "low",
						 "medium", "high", "xhigh",
						 "max"), e))
			problems = config_problem_add(cfg->gb, problems,
				"invalid reasoning.effort '%s' (none|minimal|low|medium|high|xhigh|max)",
				fy_str(e));
		s = fy_get(v, "summary");
		if (!fy_is_invalid(s) &&
		    !config_contains(fy_sequence("none", "auto", "concise",
						 "detailed"), s))
			problems = config_problem_add(cfg->gb, problems,
				"invalid reasoning.summary '%s' (none|auto|concise|detailed)",
				fy_str(s));
	}

	v = fy_get(doc, "display");
	if (!fy_is_invalid(v) && !fy_is_mapping(v))
		problems = config_problem_add(cfg->gb, problems,
				"display must be a mapping");
	if (fy_is_mapping(v)) {
		fy_generic mode, color, theme, tborder;
		char theme_names[256];

		mode = fy_get(v, "markdown_mode");
		if (!fy_is_invalid(mode) &&
		    !config_contains(fy_sequence("oneshot", "line",
						 "stream"), mode))
			problems = config_problem_add(cfg->gb, problems,
				"invalid display.markdown_mode '%s' (oneshot|line|stream)",
				fy_str(mode));
		color = fy_get(v, "color");
		if (!fy_is_invalid(color) &&
		    !config_contains(fy_sequence("auto", "off",
						 "on"), color))
			problems = config_problem_add(cfg->gb, problems,
				"invalid display.color '%s' (auto|off|on)",
				fy_str(color));
		theme = fy_get(v, "theme");
		if (!fy_is_invalid(theme) &&
		    !markdown_theme_selector_valid(
			    fy_str(theme)))
			problems = config_problem_add(cfg->gb, problems,
				"invalid display.theme '%s' "
				"(%s[:auto|dark|light])",
				fy_str(theme),
				markdown_theme_names(theme_names,
						     sizeof(theme_names)));
		tborder = fy_get(v, "table_border");
		if (!fy_is_invalid(tborder) &&
		    !config_contains(fy_sequence("theme", "grid", "none"),
				     tborder))
			problems = config_problem_add(cfg->gb, problems,
				"invalid display.table_border '%s' (theme|grid|none)",
				fy_str(tborder));
	}

out:
	return problems;
}

fy_generic fyai_config_validate_report(struct fyai_cfg *cfg, fy_generic doc,
				       const char *origin)
{
	struct fyai_cfg tmp;
	fy_generic problems, changes, sanitized;

	problems = config_validate_report_shallow(cfg, doc, origin);
	if (config_problem_any(problems))
		return fy_gb_mapping(cfg->gb, "result", "failed",
				     "problems", problems);

	memset(&tmp, 0, sizeof(tmp));
	tmp.gb = cfg->gb;
	tmp.catalog = cfg->catalog;
	fyai_config_set_defaults(&tmp);
	tmp.gb = cfg->gb;
	tmp.catalog = cfg->catalog;
	if (fyai_config_apply(&tmp, doc))
		problems = config_problem_add(cfg->gb, problems,
				"%s has invalid values", origin);
	else if (config_doc_finalize(&tmp))
		problems = config_problem_add(cfg->gb, problems,
				"%s fails semantic validation after resolution", origin);

	if (config_problem_any(problems))
		return fy_gb_mapping(cfg->gb, "result", "failed",
				     "problems", problems);

	sanitized = config_doc_sanitize(cfg, doc, &changes);
	return fy_gb_mapping(cfg->gb, "result", "ok",
			     "config", sanitized,
			     "changes", changes);
}

void fyai_config_report_problems(struct fyai_cfg *cfg, fy_generic report)
{
	struct fyai_buf msg = {0};
	fy_generic problems, problem;

	problems = fy_get(report, "problems", fy_seq_empty);
	fy_foreach(problem, problems) {
		if (msg.len && fyai_buf_append(&msg, "\nconfig: "))
			break;
		if (fyai_buf_append(&msg, fy_castp(&problem, "")))
			break;
	}
	fyai_cfg_error(cfg, "%s", msg.len ? msg.data : "invalid");
	free(msg.data);
}

int fyai_config_validate_document(struct fyai_cfg *cfg, fy_generic doc,
				       const char *origin)
{
	fy_generic report;

	report = fyai_config_validate_report(cfg, doc, origin);
	if (fy_equal(fy_get(report, "result"), "ok"))
		return 0;
	fyai_config_report_problems(cfg, report);
	return -1;
}

static fy_generic embedded_config_schema = fy_invalid;

fy_generic fyai_config_schema(struct fy_generic_builder *gb)
{
	struct fy_generic_builder_cfg cfg = {
		.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED,
	};
	static struct fy_generic_builder *schema_gb;
	fy_generic_sized_string embedded;

	/*
	 * The parse is cached for the process, so it lives in a builder of its
	 * own: the builder of the first caller can be released before the
	 * next call.
	 */
	(void)gb;
	if (fy_is_valid(embedded_config_schema))
		return embedded_config_schema;
	if (!schema_gb)
		schema_gb = fy_generic_builder_create(&cfg);
	if (!schema_gb)
		return fy_invalid;
	embedded.data = (const char *)FYAI_EMBEDDED_CONFIG_SCHEMA;
	embedded.size = FYAI_EMBEDDED_CONFIG_SCHEMA_LEN;
	embedded_config_schema = fy_parse(schema_gb, embedded,
					  FYAI_YAML_PARSE_FLAGS |
					  FYOPPF_INPUT_TYPE_STRING, NULL);
	return embedded_config_schema;
}

int fyai_config_validate_schema(struct fyai_cfg *cfg, fy_generic doc,
				const char *origin)
{
	fy_generic schema, report;
	char *problems;

	schema = fyai_config_schema(cfg->gb);
	report = fyai_schema_validate(cfg->gb, schema, doc);
	if (fyai_schema_valid(report))
		return 0;
	problems = fyai_schema_report_string(report);
	fyai_cfg_error(cfg, "%s: schema validation failed: %s", origin,
		       problems ? problems : "no detail was recorded");
	free(problems);
	return -1;
}

static int config_report_commit(struct fyai_cfg *cfg, fy_generic report,
				fy_generic *docp)
{
	fy_generic problems, problem;

	if (fy_equal(fy_get(report, "result"), "ok")) {
		if (docp)
			*docp = fy_get(report, "config", *docp);
		return 0;
	}
	problems = fy_get(report, "problems", fy_seq_empty);
	fy_foreach(problem, problems)
		fyai_cfg_error(cfg, "%s", fy_castp(&problem, ""));
	return -1;
}

int fyai_config_delete(struct fyai_ctx *ctx, const char *key)
{
	struct fy_generic_builder *gb = ctx->arena->gb;
	fy_generic report;
	fy_generic root;

	if (!gb) {
		fyai_error(ctx, "no arena; run fyai init");
		return -1;
	}
	if (fy_is_invalid(ctx->bstate->config)) {
		fyai_error(ctx, "no config in arena");
		return -1;
	}
	root = fy_delete_at_pathstr(gb, ctx->bstate->config, key);
	if (fy_is_invalid(root)) {
		fyai_error(ctx, "delete failed");
		return -1;
	}
	report = fyai_config_validate_report(ctx->cfg, root, "config");
	if (config_report_commit(ctx->cfg, report, &root))
		return -1;
	ctx->cfg->config_doc = config_doc_mirror_key(gb, ctx->cfg->config_doc,
						     root, key);
	ctx->cfg->config_doc = config_doc_mirror_key(gb, ctx->cfg->config_doc,
						     root, "model_info");
	config_cli_forget(ctx->cfg, key);
	return fyai_publish_root(ctx, root, fy_invalid, fy_invalid);
}

int fyai_config_import(struct fyai_ctx *ctx, const char *path)
{
	fy_generic report;
	fy_generic doc;

	if (!ctx->arena->gb) {
		fyai_error(ctx, "no arena; run fyai init");
		return -1;
	}
	doc = fy_parse_file(ctx->arena->gb,
			    FYAI_YAML_PARSE_FLAGS, path);
	report = fyai_config_validate_report(ctx->cfg, doc, path);
	if (config_report_commit(ctx->cfg, report, &doc))
		return -1;
	config_cli_forget(ctx->cfg, NULL);
	if (fyai_publish_root(ctx, doc, fy_invalid, fy_invalid))
		return -1;
	fyai_result(ctx, "config: imported %s\n", path);
	return 0;
}

int fyai_config_reset(struct fyai_ctx *ctx)
{
	fy_generic report, doc = fy_map_empty;

	if (!ctx->arena->gb) {
		fyai_error(ctx, "no arena; run fyai init");
		return -1;
	}
	/* An empty document takes every default of the schema. */
	report = fyai_config_validate_report(ctx->cfg, doc, "config");
	if (config_report_commit(ctx->cfg, report, &doc))
		return -1;
	config_cli_forget(ctx->cfg, NULL);
	if (fyai_publish_root(ctx, doc, fy_invalid, fy_invalid))
		return -1;
	/* The settings of this session go too: the defaults are the whole
	 * configuration. */
	ctx->cfg->config_session = fy_invalid;
	return 0;
}

/* The bound on the ref-log entries an undo walks. */
#define FYAI_CONFIG_UNDO_WALK_MAX 100000

int fyai_config_undo(struct fyai_ctx *ctx, long long n, long long *foundp)
{
	struct fyai_branch b;
	fy_generic last, config, report;
	const char *name = fyai_ctx_branch(ctx);
	long long changes = 0, walked = 0;

	*foundp = 0;
	if (!ctx->arena->gb) {
		fyai_error(ctx, "no arena; run fyai init");
		return -1;
	}
	if (n < 1) {
		fyai_error(ctx, "config undo: the count must be 1 or more");
		return -1;
	}
	if (!fyai_branch_lookup(ctx->bstate->branches, name, &b)) {
		fyai_error(ctx, "config undo: no branch '%s'", name);
		return -1;
	}
	/*
	 * Walk the ref log back and count each change of the configuration;
	 * an entry that moved only the head does not count.
	 */
	last = fy_get(b.store, "config", fy_invalid);
	config = fy_invalid;
	while (changes < n && walked++ < FYAI_CONFIG_UNDO_WALK_MAX &&
	       fyai_branch_decode(b.prev, &b)) {
		config = fy_get(b.store, "config", fy_invalid);
		if (!fy_is_mapping(config) || !fy_is_mapping(last) ||
		    fy_compare(config, last) != 0) {
			changes++;
			last = config;
		}
	}
	*foundp = changes;
	if (changes < n || !fy_is_mapping(config)) {
		fyai_error(ctx, "config undo: branch %s has %lld earlier "
			   "configuration%s, not %lld", name, changes,
			   changes == 1 ? "" : "s", n);
		return -1;
	}
	report = fyai_config_validate_report(ctx->cfg, config, "config");
	if (config_report_commit(ctx->cfg, report, &config))
		return -1;
	config_cli_forget(ctx->cfg, NULL);
	return fyai_publish_root(ctx, config, fy_invalid, fy_invalid);
}

static fy_generic config_emit_yaml(struct fy_generic_builder *gb, fy_generic v)
{
	return fy_gb_emit(gb, v, FYAI_YAML_EMIT_FLAGS, NULL);
}

int fyai_config_export(struct fyai_ctx *ctx, const char *path)
{
	fy_generic emitted;
	const char *text;

	if (fy_is_invalid(ctx->bstate->config)) {
		fyai_error(ctx, "no config in arena");
		return -1;
	}
	if (!path) {
		emitted = fy_emit(ctx->bstate->config,
			  FYAI_YAML_EMIT_FLAGS | FYOPEF_OUTPUT_TYPE_STDOUT,
			  NULL);
		return fy_is_invalid(emitted) ? -1 : 0;
	}
	emitted = config_emit_yaml(ctx->arena->gb, ctx->bstate->config);
	if (fy_is_invalid(emitted))
		return -1;
	text = fy_castp(&emitted, "");
	if (write_text_file(path, text)) {
		fyai_error(ctx, "cannot write %s", path);
		return -1;
	}
	return 0;
}

/*
 * The config editor is an operation because /config edit runs beneath the
 * interactive application pump:
 *
 *   NEW -> EDITOR -> APPLYING -> DONE
 *             |          |
 *             +----------+-> FAILED
 *
 * The editor child callback only defers APPLYING. The deferred service owns
 * editor collection, UI resume, parsing, validation, and publication, so no
 * child callback frees the operation currently on the dispatch stack.
 */
struct fyai_config_edit_request {
	struct fyai_ctx *ctx;
	struct fyai_editor_request *editor;
	char *path;
	bool catalog;		/* the document is the catalogue of the branch */
	bool ui_external;
	bool done;
	bool cancelled;
	int result;
};

/* The context that this object stands on. */
static inline struct fyai_ctx *fyai_config_edit_request_ctx(const struct fyai_config_edit_request *o)
{
	return o->ctx;
}

static void fyai_config_edit_service(void *userdata)
{
	struct fyai_config_edit_request *request;
	struct fyai_ctx *ctx;
	fy_generic report;
	fy_generic doc;
	int rc;

	request = userdata;
	ctx = fyai_config_edit_request_ctx(request);
	rc = fyai_editor_collect(request->editor);
	fyai_editor_destroy(request->editor);
	request->editor = NULL;
	if (request->ui_external) {
		if (fyai_ui_external_end(ctx))
			rc = -1;
		request->ui_external = false;
	}
	if (rc) {
		fyai_error(ctx, "editor exited unsuccessfully");
		fyai_error(ctx, "editor failed; edits kept at %s",
			   request->path);
		goto out;
	}
	doc = fy_parse_file(ctx->arena->gb, FYAI_YAML_PARSE_FLAGS, request->path);
	if (request->catalog) {
		rc = fyai_catalog_commit(ctx, doc, "the edited catalogue",
				 fy_invalid);
		if (rc) {
			fyai_error(ctx, "edits kept at %s", request->path);
			goto out;
		}
		(void)unlink(request->path);
		goto out;
	}
	report = fyai_config_validate_report(ctx->cfg, doc, "edited config");
	if (config_report_commit(ctx->cfg, report, &doc)) {
		fyai_error(ctx, "edits kept at %s", request->path);
		rc = -1;
		goto out;
	}
	config_cli_forget(ctx->cfg, NULL);
	rc = fyai_publish_root(ctx, doc, fy_invalid, fy_invalid);
	if (rc) {
		fyai_error(ctx, "edits kept at %s", request->path);
		goto out;
	}
	(void)unlink(request->path);
out:
	request->result = rc;
	request->done = true;
}

static void
fyai_config_edit_editor_complete(struct fyai_editor_request *editor,
				 void *userdata)
{
	struct fyai_config_edit_request *request;
	int rc;

	(void)editor;
	request = userdata;
	rc = fyai_event_defer(fyai_ctx_loop(fyai_config_edit_request_ctx(request)),
			      fyai_config_edit_service, request);
	if (rc) {
		fyai_error(fyai_config_edit_request_ctx(request),
			   "could not resume configuration edit");
		request->result = -1;
		request->done = true;
	}
}

static struct fyai_config_edit_request *
config_edit_open(struct fyai_ctx *ctx, bool catalog)
{
	struct fyai_config_edit_request *request;
	const char *tmpdir, *text;
	char tmpl[PATH_MAX];
	fy_generic emitted, doc;
	char *path;
	int fd;
	ssize_t wr;
	int rc;

	if (!ctx->arena->gb) {
		fyai_error(ctx, "no arena; run fyai init");
		return NULL;
	}
	request = calloc(1, sizeof(*request));
	if (!request)
		return NULL;
	request->ctx = ctx;
	request->catalog = catalog;
	request->result = -1;
	tmpdir = getenv("TMPDIR");
	if (!tmpdir || !*tmpdir)
		tmpdir = "/tmp";
	rc = snprintf(tmpl, sizeof(tmpl), "%s/fyai-%s-XXXXXX.yaml",
		      tmpdir, catalog ? "catalog" : "config");
	fyai_error_check(ctx, rc >= 0 && rc < (int)sizeof(tmpl), err,
			 "cannot format configuration editor path");
	fd = mkstemps(tmpl, 5);	/* ".yaml" suffix */
	fyai_error_check(ctx, fd >= 0, err,
			 "cannot create configuration editor file");

	text = catalog ? "# fyai catalogue\n" : "# fyai configuration\n";
	emitted = fy_invalid;
	doc = catalog ? fyai_catalog_effective(ctx->bstate->catalog, ctx->cfg->gb) :
			ctx->bstate->config;
	if (fy_is_valid(doc)) {
		emitted = config_emit_yaml(ctx->arena->gb, doc);
		fyai_error_check(ctx, fy_is_valid(emitted), err_fd,
				 "cannot render configuration for editing");
		text = fy_castp(&emitted, "");
	}
	wr = write(fd, text, strlen(text));
	fyai_error_check(ctx, wr == (ssize_t)strlen(text), err_fd,
			 "cannot write configuration editor file");
	close(fd);
	fd = -1;
	path = strdup(tmpl);
	fyai_error_check(ctx, path, err_file,
			 "cannot retain configuration editor path");
	request->path = path;
	/* An editor in the work pane keeps the UI; one on the terminal takes it. */
	if (!fyai_editor_in_pane(ctx)) {
		rc = fyai_ui_external_begin(ctx);
		fyai_error_check(ctx, !rc, err_file,
				 "cannot suspend UI; edits kept at %s", tmpl);
		request->ui_external = true;
	}
	request->editor = fyai_editor_submit(ctx, tmpl, false,
				fyai_config_edit_editor_complete, request);
	fyai_error_check(ctx, request->editor, err_external,
			 "editor failed; edits kept at %s", tmpl);
	return request;

err_external:
	if (request->ui_external)
		(void)fyai_ui_external_end(ctx);
err_file:
	if (!request->path)
		(void)unlink(tmpl);
err_fd:
	if (fd >= 0)
		close(fd);
err:
	free(request->path);
	free(request);
	return NULL;
}

struct fyai_config_edit_request *
fyai_config_edit_submit(struct fyai_ctx *ctx)
{
	return config_edit_open(ctx, false);
}

struct fyai_config_edit_request *
fyai_catalog_edit_submit(struct fyai_ctx *ctx)
{
	return config_edit_open(ctx, true);
}

void fyai_config_edit_cancel(struct fyai_config_edit_request *request)
{
	if (!request || request->done || request->cancelled)
		return;
	request->cancelled = true;
	fyai_editor_cancel(request->editor);
}

bool fyai_config_edit_done(
		const struct fyai_config_edit_request *request)
{
	return request && request->done;
}

int fyai_config_edit_collect(
		const struct fyai_config_edit_request *request)
{
	return request && request->done ? request->result : -1;
}

void fyai_config_edit_destroy(struct fyai_config_edit_request *request)
{
	if (!request)
		return;
	fyai_config_edit_cancel(request);
	fyai_editor_destroy(request->editor);
	if (request->ui_external)
		(void)fyai_ui_external_end(fyai_config_edit_request_ctx(request));
	free(request->path);
	free(request);
}

static int config_edit_wait(struct fyai_ctx *ctx, bool catalog)
{
	struct fyai_config_edit_request *request;
	struct fyai_event_loop *el;
	int rc;

	request = config_edit_open(ctx, catalog);
	if (!request)
		return -1;
	el = fyai_ctx_loop(ctx);
	while (!fyai_config_edit_done(request)) {
		rc = fyai_event_loop_step(el, -1);
		if (rc < 0) {
			fyai_config_edit_cancel(request);
			break;
		}
	}
	rc = fyai_config_edit_collect(request);
	fyai_config_edit_destroy(request);
	return rc;
}

int fyai_config_edit(struct fyai_ctx *ctx)
{
	return config_edit_wait(ctx, false);
}

int fyai_catalog_edit(struct fyai_ctx *ctx)
{
	return config_edit_wait(ctx, true);
}

/*
 * Report a literal display/focus_bg that the text of the theme cannot be read
 * on. A colour of the user's own asks for no detection, so it is the one
 * display setting that can leave the input area unreadable; the variant says
 * which side the text is on. Warned once for each value.
 */
void fyai_config_focus_bg_check(struct fyai_cfg *cfg)
{
	uint32_t rgb;
	bool ground_light;
	bool text_light;

	/* The variant says which side the text is on, and only a loaded style
	 * resolves it: without markdown there is no text to read. */
	if (!cfg || !cfg->theme_variant || !cfg->focus_bg || !*cfg->focus_bg)
		return;
	if (!strcmp(cfg->focus_bg, "theme") || !strcmp(cfg->focus_bg, "reverse"))
		return;
	if (cfg->focus_bg_checked &&
	    !strcmp(cfg->focus_bg_checked, cfg->focus_bg))
		return;
	cfg->focus_bg_checked = fy_gb_intern_string(cfg->gb, cfg->focus_bg);
	if (!fyai_ui_color_parse(cfg->focus_bg, &rgb))
		return;
	/* Rec. 601 luma, as libfypalette divides the variants */
	ground_light = (((rgb >> 16) & 0xff) * 299 + ((rgb >> 8) & 0xff) * 587 +
			(rgb & 0xff) * 114) / 1000 >= 128;
	text_light = !strcmp(cfg->theme_variant, "dark");
	if (ground_light != text_light)
		return;
	fyai_cfg_warning(cfg, "display/focus_bg: %s is %s, and the %s theme "
			 "draws %s text on it: the prompt cannot be read. "
			 "theme follows the palette.", cfg->focus_bg,
			 ground_light ? "light" : "dark",
			 text_light ? "dark" : "light",
			 text_light ? "light" : "dark");
}

/*
 * Say once when the sandbox cannot restrict a network operation that its policy
 * names, because the kernel lacks the Landlock ABI. The kernel does not change,
 * so the report is for the start of the process and for a change of the profile,
 * not for each tool call. A tool child and a sub-agent leave it to the parent.
 * The start is reported by the caller once the verb has set those flags.
 */
/*
 * A tool hides the project arena in a mount namespace (fyai_cover.h). Where it
 * cannot, Landlock denies the arena, and a tool cannot create files in the
 * project root. Say so once, with the two ways to fix it.
 */
static void config_cover_report(struct fyai_ctx *ctx, const char *key)
{
	struct fyai_cfg *cfg = ctx->cfg;
	bool userns, bwrap;
	char *root;
	char path[PATH_MAX];
	int n;

	if (cfg->view.project || !fyai_cover_supported())
		return;
	if (fyai_sandbox_has_tmpfs(cfg->sandbox)) {
		/* The generic probe skips bubblewrap when user namespaces work. */
		if (!strcmp(cfg->sandbox_cover, "bwrap"))
			return;
		userns = bwrap = false;
		if (strcmp(cfg->sandbox_cover, "none"))
			fyai_cover_probe(ctx->scope->cover, &userns, &bwrap);
		if ((!strcmp(cfg->sandbox_cover, "auto") && (userns || bwrap)) ||
		    (!strcmp(cfg->sandbox_cover, "userns") && userns))
			return;
		fyai_cfg_warning(cfg, "sandbox '%s': tools cannot start without the required tmpfs mounts. "
				 "Enable a cover and allow user namespaces (doc/apparmor-userns.md)", key);
		return;
	}
	if (!strcmp(cfg->sandbox_cover, "none"))
		return;
	root = fyai_discover_project_root();
	if (!root)
		return;
	n = snprintf(path, sizeof(path), "%s/.fyai", root);
	free(root);
	if (n < 0 || (size_t)n >= sizeof(path) || access(path, F_OK))
		return;
	fyai_cover_probe(ctx->scope->cover, &userns, &bwrap);
	if (userns || bwrap)
		return;
	fyai_cfg_warning(cfg, "sandbox '%s': this host does not let fyai hide the project "
			 "arena in a namespace, so a tool cannot create files in the project root. "
			 "User namespaces are restricted (Ubuntu 24.04 and later) and bubblewrap "
			 "is not usable", key);
	fyai_cfg_warning(cfg, "to fix it, install the AppArmor profile: `fyai sandbox apparmor "
			 "| sudo tee /etc/apparmor.d/fyai >/dev/null && sudo apparmor_parser -r "
			 "/etc/apparmor.d/fyai`; or install bubblewrap with its AppArmor profile "
			 "(doc/apparmor-userns.md); or set `sandbox_cover: none` to keep this and "
			 "say no more");
}

void fyai_config_sandbox_report(struct fyai_ctx *ctx)
{
	struct fyai_cfg *cfg = ctx->cfg;
	fy_generic tcp;
	const char *key;

	if (cfg->tool_child || cfg->agent_child)
		return;
	/* Test hook: suppress host sandbox limit warnings in screen tests. */
	if (getenv("FYAI_TEST_NO_HOST_WARNINGS"))
		return;
	/* Only a run that starts sandboxed tools has anything to report: not a
	 * completion script, a listing or a configuration command. */
	if (!fyai_cfg_makes_requests(cfg) &&
	    !fyai_cmd_state_is(&cfg->cmd.reg, "tool"))
		return;
	key = cfg->sandbox_profile;
	if (!key || !fy_is_mapping(cfg->sandbox)) {
		cfg->sandbox_reported = NULL;
		return;
	}
	if (cfg->sandbox_reported && !strcmp(cfg->sandbox_reported, key))
		return;
	cfg->sandbox_reported = fy_gb_intern_string(cfg->gb, key);
	/* UDP that stays open is reported by `sandbox show`, not by each run. */
	tcp = fy_get(fy_get(cfg->sandbox, "network", fy_invalid), "tcp", fy_invalid);
	if (fy_is_valid(tcp) && !fyai_sandbox_net_restrictable(-1))
		fyai_cfg_warning(cfg, "sandbox '%s': TCP egress remains open; %s",
				 key, fyai_sandbox_tcp_limit());
	config_cover_report(ctx, key);
}

static int config_rederive_doc(struct fyai_ctx *ctx, fy_generic doc,
			       bool resolve)
{
	struct fyai_cfg *cfg = ctx->cfg;

	if (!cfg || !cfg->gb)
		return -1;

	cfg->config_doc = doc;
	if (fyai_config_apply(cfg, doc))
		return -1;
	fyai_config_sandbox_report(ctx);
	fyai_ui_config_reassert(ctx);

	if (cfg->markdown)
		fyai_markdown_load_style(cfg);
	fyai_config_focus_bg_check(cfg);

	/* A live display holds display configuration of its own. */
	if (fyai_ui_active(ctx))
		fyai_ui_config_changed(ctx);
	fyai_uimodel_state_update(ctx);

	if (!resolve)
		return 0;
	if (fyai_config_resolve_model(cfg))
		return -1;
	return fyai_config_grammar_gate(cfg);
}

/*
 * Overlay CLI overrides on the branch configuration. If the branch has no
 * stored configuration, use the invocation document.
 */
static fy_generic config_base(struct fyai_ctx *ctx)
{
	struct fyai_cfg *cfg = ctx->cfg;

	if (!fy_is_valid(ctx->bstate->config))
		return cfg->config_doc;
	return fy_is_valid(cfg->config_cli) ?
	       config_merge(cfg->gb, ctx->bstate->config, cfg->config_cli) :
	       ctx->bstate->config;
}

int fyai_config_rederive(struct fyai_ctx *ctx)
{
	struct fyai_cfg *cfg = ctx->cfg;
	fy_generic doc;

	if (!cfg || !cfg->gb)
		return -1;
	/* Arena changes replace the document after an in-session mutation;
	 * the session layer stays on top. */
	doc = config_merge(cfg->gb, config_base(ctx), cfg->config_session);
	return config_rederive_doc(ctx, doc, true);
}

static fy_generic config_schema_nearest(const char *path, const char *kw,
					fy_generic *nodep);

fy_generic fyai_config_schema_node(const char *path)
{
	fy_generic node;

	(void)config_schema_nearest(path, NULL, &node);
	return node;
}

int fyai_path_segment_decode(const char *s, size_t len, char *out,
			     size_t size)
{
	size_t i, n = 0;

	for (i = 0; i < len; i++) {
		if (n + 1 >= size)
			return -1;
		if (s[i] != '~') {
			out[n++] = s[i];
			continue;
		}
		if (i + 1 >= len || (s[i + 1] != '0' && s[i + 1] != '1'))
			return -1;
		out[n++] = s[i + 1] == '1' ? '/' : '~';
		i++;
	}
	out[n] = '\0';
	return (int)n;
}

const char *fyai_path_join(struct fy_generic_builder *gb, const char *path,
			   const char *key)
{
	fy_generic seg;

	seg = fy_gb_path_segment_escape(gb, key);
	if (!fy_is_string(seg))
		return NULL;
	return fy_gb_intern_string(gb, fy_sprintfa("%s%s%s", path,
						   *path ? "/" : "",
						   fy_castp(&seg, "")));
}

/*
 * The schema of member @key of the instance that @node describes: a named
 * property, else the schema of additional properties, else the first oneOf
 * or anyOf member that names the property. fy_invalid when no schema names it.
 */
static fy_generic config_schema_child(fy_generic node, const char *key)
{
	static const char *const alts[] = { "oneOf", "anyOf" };
	fy_generic child, alt;
	size_t i;

	child = fy_get(fy_get(node, "properties", fy_invalid), key, fy_invalid);
	if (fy_is_mapping(child))
		return child;
	child = fy_get(node, "additionalProperties", fy_invalid);
	if (fy_is_mapping(child))
		return child;
	for (i = 0; i < ARRAY_SIZE(alts); i++) {
		fy_foreach(alt, fy_get(node, alts[i], fy_invalid)) {
			child = fy_get(fy_get(alt, "properties", fy_invalid),
				       key, fy_invalid);
			if (fy_is_mapping(child))
				return child;
		}
	}
	return fy_invalid;
}

/*
 * The value of keyword @kw nearest to the end of the slash path @path, or
 * fy_invalid when no node on the path has it or @kw is NULL. A key below the
 * last node the schema names inherits from that node. *@nodep, when given, is
 * the node at @path, or fy_invalid when the schema does not name it. The
 * schema is cached for the process, so the values stay valid.
 */
static fy_generic config_schema_nearest(const char *path, const char *kw,
					fy_generic *nodep)
{
	fy_generic node, v, found;
	const char *p, *slash;
	char key[128];
	size_t len;

	node = fyai_config_schema(NULL);
	found = kw ? fy_get(node, kw, fy_invalid) : fy_invalid;
	for (p = path; p && *p && fy_is_valid(node); p = slash ? slash + 1 : "") {
		slash = strchr(p, '/');
		len = slash ? (size_t)(slash - p) : strlen(p);
		if (!len ||
		    fyai_path_segment_decode(p, len, key, sizeof(key)) < 0) {
			node = fy_invalid;
			break;
		}
		node = config_schema_child(node, key);
		v = kw ? fy_get(node, kw, fy_invalid) : fy_invalid;
		if (fy_is_valid(v))
			found = v;
	}
	if (nodep)
		*nodep = node;
	return found;
}

bool fyai_config_session_scoped(const char *path)
{
	return fy_equal(config_schema_nearest(path, "x-fyai-scope", NULL),
			"session");
}

static const char *const model_access_names[] = {
	[FYAI_MODEL_HIDDEN]	= "hidden",
	[FYAI_MODEL_READ]	= "read",
	[FYAI_MODEL_REVIEW]	= "review",
	[FYAI_MODEL_WRITE]	= "write",
};

const char *fyai_model_access_name(enum fyai_model_access access)
{
	if ((size_t)access >= ARRAY_SIZE(model_access_names))
		return model_access_names[FYAI_MODEL_HIDDEN];
	return model_access_names[access];
}

int fyai_model_access_parse(fy_generic v)
{
	size_t i;

	for (i = 0; i < ARRAY_SIZE(model_access_names); i++)
		if (fy_equal(v, model_access_names[i]))
			return (int)i;
	return -1;
}

/* An unknown value is hidden: a typing error must not open a key. */
static enum fyai_model_access config_model_access_of(fy_generic v)
{
	int access;

	access = fyai_model_access_parse(v);
	return access < 0 ? FYAI_MODEL_HIDDEN : (enum fyai_model_access)access;
}

enum fyai_model_access fyai_config_model_access(const char *path)
{
	fy_generic v;

	v = config_schema_nearest(path, "x-fyai-model", NULL);
	return fy_is_valid(v) ? config_model_access_of(v) : FYAI_MODEL_HIDDEN;
}

/* The bound on the depth of a schema walk; the schema is not recursive. */
#define FYAI_CONFIG_SCHEMA_DEPTH_MAX 64

static enum fyai_model_access
config_model_access_below(fy_generic node, enum fyai_model_access access,
			  int depth)
{
	static const char *const subs[] = { "additionalProperties", "items" };
	static const char *const alts[] = { "oneOf", "anyOf", "allOf" };
	enum fyai_model_access sub;
	fy_generic v, key, child;
	size_t i;

	if (!fy_is_mapping(node) || depth > FYAI_CONFIG_SCHEMA_DEPTH_MAX)
		return access;
	v = fy_get(node, "x-fyai-model", fy_invalid);
	if (fy_is_valid(v)) {
		sub = config_model_access_of(v);
		if (sub < access)
			access = sub;
	}
	fy_foreach_key_value(key, child, fy_get(node, "properties", fy_invalid))
		access = config_model_access_below(child, access, depth + 1);
	for (i = 0; i < ARRAY_SIZE(subs); i++)
		access = config_model_access_below(fy_get(node, subs[i],
							  fy_invalid),
						   access, depth + 1);
	for (i = 0; i < ARRAY_SIZE(alts); i++)
		fy_foreach(child, fy_get(node, alts[i], fy_invalid))
			access = config_model_access_below(child, access,
							   depth + 1);
	return access;
}

enum fyai_model_access fyai_config_model_access_tree(const char *path)
{
	enum fyai_model_access access;
	fy_generic v, node;

	v = config_schema_nearest(path, "x-fyai-model", &node);
	access = fy_is_valid(v) ? config_model_access_of(v) :
		 FYAI_MODEL_HIDDEN;
	return config_model_access_below(node, access, 0);
}

static int config_session_layer_set(struct fyai_ctx *ctx, const char *key,
				    fy_generic value);
static int config_session_layer_check(struct fyai_ctx *ctx, fy_generic layer,
				      const char *origin, bool adopt);

int fyai_config_session_set(struct fyai_ctx *ctx, const char *key,
			    fy_generic value)
{
	fyai_error_check(ctx, fyai_config_session_scoped(key), err,
			 "%s is stored configuration; it has no session value",
			 key);
	return config_session_layer_set(ctx, key, value);
err:
	return -1;
}

int fyai_config_invocation_set(struct fyai_ctx *ctx, const char *key,
			       fy_generic value)
{
	return config_session_layer_set(ctx, key, value);
}

static int config_session_layer_set(struct fyai_ctx *ctx, const char *key,
				    fy_generic value)
{
	struct fyai_cfg *cfg = ctx->cfg;
	fy_generic layer;

	layer = fy_is_valid(cfg->config_session) ? cfg->config_session :
		fy_map_empty;
	layer = fy_set_at_pathstr(cfg->gb, layer, key, value);
	fyai_error_check(ctx, fy_is_valid(layer), err,
			 "%s: cannot set the value", key);
	return config_session_layer_check(ctx, layer, key, true);
err:
	return -1;
}

/*
 * Check the session layer @layer over the configuration in force and, when
 * @adopt, make it the session layer and derive the run from it. @origin
 * names what is checked in a problem.
 */
static int config_session_layer_check(struct fyai_ctx *ctx, fy_generic layer,
				      const char *origin, bool adopt)
{
	struct fyai_cfg *cfg = ctx->cfg;
	fy_generic base, doc, report;

	/* The command-line layers stand over the branch configuration. */
	base = config_base(ctx);
	doc = config_merge(cfg->gb, base, layer);
	report = fyai_config_validate_report(cfg, doc, origin);
	if (!fyai_schema_valid(report)) {
		if (adopt)
			fyai_config_report_problems(cfg, report);
		return -1;
	}
	if (!adopt)
		return 0;
	cfg->config_session = layer;
	return config_rederive_doc(ctx, doc, true);
}

int fyai_config_session_layer_adopt(struct fyai_ctx *ctx, fy_generic layer)
{
	return config_session_layer_check(ctx, layer, "session", true);
}

bool fyai_config_session_layer_valid(struct fyai_ctx *ctx, fy_generic layer)
{
	return !config_session_layer_check(ctx, layer, "session", false);
}

fy_generic fyai_config_check(struct fyai_cfg *cfg, fy_generic *docp)
{
	fy_generic report;

	report = fyai_config_validate_report(cfg, *docp, "config");
	if (!fy_equal(fy_get(report, "result", fy_invalid), "ok"))
		return fy_get(report, "problems", fy_seq_empty);
	*docp = fy_get(report, "config", *docp);
	return fy_seq_empty;
}

int fyai_config_adopt_catalog(struct fyai_ctx *ctx)
{
	struct fyai_cfg *cfg = ctx->cfg;
	fy_generic catalog;

	if (!cfg || !cfg->gb || ctx->bstate->catalog.v == cfg->catalog_src)
		return 0;
	catalog = fy_invalid;
	if (fy_is_valid(ctx->bstate->catalog)) {
		catalog = fy_gb_internalize(cfg->gb, ctx->bstate->catalog);
		fyai_error_check(ctx, fy_is_valid(catalog), err_out,
				 "could not copy the catalogue of branch '%s'",
				 fyai_ctx_branch(ctx));
	}
	cfg->catalog = catalog;
	cfg->catalog_src = ctx->bstate->catalog.v;
	return 0;

err_out:
	return -1;
}

int fyai_config_adopt_arena(struct fyai_ctx *ctx)
{
	struct fyai_cfg *cfg = ctx->cfg;
	fy_generic doc, key;

	if (!cfg || !cfg->gb || !fy_is_valid(ctx->bstate->config))
		return -1;
	if (fyai_config_adopt_catalog(ctx))
		return -1;
	/* The prepared document contains --config and --set as higher layers,
	 * and the session layer is above them. */
	doc = config_merge(cfg->gb, ctx->bstate->config, cfg->config_doc);
	doc = config_merge(cfg->gb, doc, cfg->config_session);
	/* A run that does not read the model derives it when it changes the
	 * configuration, at its commit. */
	if (config_rederive_doc(ctx, doc, fyai_cfg_needs_model(cfg)))
		return -1;
	/* An explicit key is invocation state, not a member of the branch store. */
	if (fy_is_mapping(cfg->reload_state)) {
		key = fy_get(cfg->reload_state, "key", fy_invalid);
		if (fy_is_string(key) && *fy_castp(&key, "")) {
			cfg->api_key = fy_gb_intern_string(cfg->gb,
							fy_castp(&key, ""));
			if (!cfg->api_key) {
				fyai_cfg_error(cfg, "reload: cannot retain API key");
				return -1;
			}
			cfg->api_key_ref = "mem:cli";
			cfg->api_key_explicit = true;
			cfg->api_key_auto = false;
		}
	}
	return 0;
}

void fyai_config_set_defaults(struct fyai_cfg *cfg)
{
	cfg->api_key_auto = true;
	cfg->auth_mode = FYAI_AUTH_AUTO;
	cfg->api_mode = fyai_grammar_next(NULL)->mode;
	cfg->api_url = NULL;
	cfg->usage_url = NULL;
	cfg->system_prompt = DEFAULT_SYSTEM_PROMPT;
	cfg->parallel_tool_calls_prompt =
		DEFAULT_PARALLEL_TOOL_CALLS_PROMPT;
	cfg->max_tool_iterations = MAX_TOOL_LOOP_ITERATIONS;
	cfg->durable = true;
	cfg->max_tokens = DEFAULT_MAX_TOKENS;
	cfg->temperature = DEFAULT_TEMPERATURE;
	cfg->top_logprobs = -1;
	cfg->agent_max_branch_depth = DEFAULT_AGENT_MAX_BRANCH_DEPTH;
	cfg->agent_spawn = DEFAULT_AGENT_SPAWN;
	cfg->agent_max_live_agents = 16;
	cfg->agent_max_timeout_ms = DEFAULT_AGENT_MAX_TIMEOUT_MS;
	cfg->agent_hang_timeout_ms = DEFAULT_AGENT_HANG_TIMEOUT_MS;
	cfg->agent_timeout_kill = true;
	cfg->agent_transport_isolation = "none";
	cfg->transport_ctl_fd = -1;
	cfg->view.arena_fd = -1;
	cfg->retry_max_attempts = DEFAULT_RETRY_MAX_ATTEMPTS;
	cfg->retry_initial_delay_ms = DEFAULT_RETRY_INITIAL_DELAY_MS;
	cfg->retry_max_delay_ms = DEFAULT_RETRY_MAX_DELAY_MS;
	cfg->shell_timeout_ms = DEFAULT_SHELL_TIMEOUT_MS;
	cfg->shell_max_timeout_ms = DEFAULT_SHELL_MAX_TIMEOUT_MS;
	cfg->read_max_bytes = DEFAULT_READ_MAX_BYTES;
	cfg->read_hard_max_bytes = DEFAULT_READ_HARD_MAX_BYTES;
	cfg->media_max_bytes = DEFAULT_MEDIA_MAX_BYTES;
	cfg->media_max_per_message = DEFAULT_MEDIA_MAX_PER_MESSAGE;
	cfg->media_clipboard_command = "";
	cfg->media_clipboard_timeout_ms = DEFAULT_MEDIA_CLIPBOARD_TIMEOUT_MS;
	cfg->media_terminal_clipboard = "auto";
	cfg->media_paste_fit = "auto";
	cfg->media_image_cache_bytes = DEFAULT_MEDIA_IMAGE_CACHE_BYTES;
	cfg->media_convert = "auto";
	cfg->media_convert_size = DEFAULT_MEDIA_CONVERT_SIZE;
	cfg->media_converters = fy_invalid;
	cfg->canned_converters = fy_invalid;
	cfg->media_convert_timeout_ms = DEFAULT_MEDIA_CONVERT_TIMEOUT_MS;
	cfg->media_render_network = false;
	cfg->media_render_file_access = false;
	cfg->media_render_wait_ms = DEFAULT_MEDIA_RENDER_WAIT_MS;
	cfg->shell_max_output_tokens = DEFAULT_SHELL_MAX_OUTPUT_TOKENS;
	cfg->shell_tty = false;
	cfg->shell_shell = "";
	cfg->catalog_update_command = DEFAULT_CATALOG_UPDATE_COMMAND;
	cfg->claude_code_command = "claude";
	cfg->claude_code_provider = "anthropic";
	cfg->catalog_update_timeout_ms = DEFAULT_CATALOG_UPDATE_TIMEOUT_MS;
	cfg->catalog_update_credentials = fy_invalid;
	cfg->shell_login = false;
	cfg->shell_session_timeout_ms = DEFAULT_SHELL_SESSION_TIMEOUT_MS;
	cfg->shell_input_poll_ms = DEFAULT_SHELL_INPUT_POLL_MS;
	cfg->shell_hard_max_output_tokens =
		DEFAULT_SHELL_HARD_MAX_OUTPUT_TOKENS;
	cfg->tool_preview_lines = DEFAULT_TOOL_PREVIEW_LINES;
	cfg->tile_live_rows = DEFAULT_TILE_LIVE_ROWS;
	cfg->tool_command_lines = DEFAULT_TOOL_COMMAND_LINES;
	cfg->tool_history_lines = DEFAULT_TOOL_HISTORY_LINES;
	cfg->session_margin = FYAI_SESSION_MARGIN;
	cfg->work_layout = DEFAULT_WORK_LAYOUT;
	cfg->work_position = DEFAULT_WORK_POSITION;
	cfg->editor_mode = DEFAULT_EDITOR_MODE;
	cfg->completion_mode = DEFAULT_COMPLETION_MODE;
	cfg->chord_timeout_ms = DEFAULT_CHORD_TIMEOUT_MS;
	cfg->command_output = DEFAULT_COMMAND_OUTPUT;
	cfg->notice_output = DEFAULT_NOTICE_OUTPUT;
	cfg->command_bg = DEFAULT_COMMAND_BG;
	cfg->command_bg_mix = DEFAULT_COMMAND_BG_MIX;
	cfg->tool_display = DEFAULT_TOOL_DISPLAY;
	cfg->tool_diff_view = DEFAULT_TOOL_DIFF_VIEW;
	cfg->focus_mark = DEFAULT_FOCUS_MARK;
	cfg->inline_terminal_rows = DEFAULT_INLINE_TERMINAL_ROWS;
	cfg->focus_bg = DEFAULT_FOCUS_BG;
	cfg->focus_bg_mix = DEFAULT_FOCUS_BG_MIX;
	cfg->work_columns = 0;
	cfg->work_panels = DEFAULT_WORK_PANELS;
	cfg->page_layout = DEFAULT_PAGE_LAYOUT;
	cfg->work_panel_cols = 0;
	cfg->work_panel_rows = 0;
	cfg->work_min_tile_cols = DEFAULT_WORK_MIN_TILE_COLS;
	cfg->work_history_rows = DEFAULT_WORK_HISTORY_ROWS;
	cfg->work_open_delay_ms = DEFAULT_WORK_OPEN_DELAY_MS;
	cfg->work_max_rows = 0;
	cfg->work_zoom_rows = DEFAULT_WORK_ZOOM_ROWS;
	cfg->work_zoom_fixed_rows = 0;
	cfg->work_frame = DEFAULT_WORK_FRAME;
	cfg->work_cap = DEFAULT_WORK_CAP;
	cfg->tile_frame = DEFAULT_TILE_FRAME;
	cfg->terminal_host = "tiles";
	cfg->tile_sep = DEFAULT_TILE_SEP;
	cfg->work_controls = DEFAULT_WORK_CONTROLS;
	cfg->page_path = "";
	cfg->screen = DEFAULT_SCREEN;
	cfg->resume_report = "auto";
	cfg->program_status = "auto";
	cfg->record_file = "fyai-record-XXX.cast";
	cfg->recap_exchanges = DEFAULT_RECAP_EXCHANGES;
	cfg->tool_update_interval_ms = DEFAULT_TOOL_UPDATE_INTERVAL_MS;
	cfg->idle_poll_ms = 16;
	cfg->tool_detail = DEFAULT_TOOL_DETAIL;
	cfg->branch_on_conflict = DEFAULT_BRANCH_ON_CONFLICT;
	cfg->compact_threshold = DEFAULT_COMPACT_THRESHOLD;
	cfg->transcript_system = false;
	/* Use the defaults in the schema. */
	cfg->enable_tools = true;
	cfg->web_search = true;
	cfg->web_search_notice_emitted = false;
	cfg->enable_builtin_shell = false;
	cfg->model_access = FYAI_MODEL_REVIEW;
	cfg->markdown = true;
	cfg->parallel_tool_calls = true;
	cfg->tool_choice = "auto";
	cfg->stream = true;
	cfg->thinking = DEFAULT_THINKING;
	cfg->wire_logging = false;
	cfg->stream_logging = false;
	cfg->conversation_logging = false;
	cfg->mcp_logging = false;
	cfg->transport_logging = false;
	cfg->whitewash_api_keys = true;
	/* This is an opt-in because provider-side response retention is lossy. */
	cfg->response_chain = false;
	cfg->request_cache = true;
	cfg->markdown_mode = DEFAULT_MARKDOWN_MODE;
	cfg->markdown_update_interval_ms =
		DEFAULT_MARKDOWN_UPDATE_INTERVAL_MS;
	cfg->color = DEFAULT_COLOR;
	cfg->theme = DEFAULT_THEME;
	cfg->theme_ground = "terminal";
	cfg->theme_ansi = "auto";
	cfg->legibility = 2.5;
	cfg->theme_variant = NULL;
	cfg->markdown_theme = NULL;
	cfg->turn_separator = DEFAULT_TURN_SEPARATOR;
	cfg->tool_separator = DEFAULT_TOOL_SEPARATOR;
	cfg->section_separator = DEFAULT_SECTION_SEPARATOR;
	cfg->tool_group_fence = DEFAULT_TOOL_GROUP_FENCE;
	cfg->user_card_fence = DEFAULT_USER_CARD_FENCE;
	cfg->prompt_marker = "";	/* empty => built-in prompt marker */
	cfg->prompt_busy = "";		/* empty => theme glyph, else an ellipsis */
	cfg->prompt_top = "";		/* empty => built-in location row */
	cfg->prompt_bottom = "";	/* empty => DEFAULT_PROMPT_BOTTOM banner */
	cfg->branch_view = "tree";
	cfg->branch_preview = "auto";
	cfg->branch_preview_size = 40;
	cfg->branch_preview_width = 0;
	cfg->diagram_theme = "";
	cfg->diagram_charset = "auto";
	cfg->diagram_fit = "legend";
	cfg->table_border = 0;		/* 0 => follow the theme's table.border */
	cfg->catalog = fy_invalid;
	cfg->catalog_src = fy_invalid_value;
	cfg->config_doc = fy_invalid;
	cfg->canned_decisions = fy_invalid;
	cfg->reload_state = fy_invalid;
	cfg->sandbox = fy_invalid;
	cfg->mcp_enabled = false;
	cfg->mcp_startup_wait = true;
	cfg->mcp_endpoint = NULL;
	cfg->mcp_auth_token = NULL;
	cfg->mcp_auth_token_auto = true;
	cfg->mcp_protocol_version = "2025-11-25";
	cfg->mcp_protocol = "auto";
	cfg->mcp_probe_timeout = 5;
	cfg->mcp_servers = fy_invalid;
	cfg->mcp_controller = fy_invalid;
	cfg->mcp_timeout = 30;
	cfg->mcp_mrtr_rounds = 8;
	cfg->cmd.run = FYAI_RUN_NONE;
}

void fyai_config_cleanup(struct fyai_cfg *cfg)
{
	struct fyai_diag *diag;

	if (!cfg)
		return;

	free(cfg->reload_branch);
	free(cfg->reload_config);
	free(cfg->reload_session);
	free(cfg->reload_key);
	free(cfg->reload_arena);
	free(cfg->root_spec);
	free(cfg->terminal_input);
	markdown_palettes_destroy(cfg);
	if (cfg->gb)
		fy_generic_builder_destroy(cfg->gb);
	/* The diagnostics are not the configuration's: a later report goes there. */
	diag = cfg->diag;
	memset(cfg, 0, sizeof(*cfg));
	cfg->diag = diag;
}

enum {
	OPT_SANDBOX = 256,
	OPT_NEW,
	OPT_ANSWER,
	OPT_IMAGE,
	OPT_COLOR,
	OPT_THEME,
	OPT_CAST,
	OPT_CAST_COMPAT,
	OPT_LISTEN_SOURCES,
	OPT_SET,
	OPT_GET,
	OPT_DELETE,
	OPT_TRANSIENT,
	OPT_VERSION,
	OPT_ROOT,
	OPT_VIEW_PROJECT,
	OPT_VIEW_SCRATCH,
	OPT_VIEW_ARENA_FD,
	OPT_PROJECT,
	OPT_REMOTE,
	OPT_SINK_FRAMES,
	OPT_SPLIT,
	OPT_BOOTSTRAP,
	OPT_FLEET_PARENT,
	OPT_FLEET_TASK,
};

static const struct option long_options[] = {
	{ "help", no_argument, NULL, 'h' },
	{ "version", no_argument, NULL, OPT_VERSION },
	{ "config", required_argument, NULL, 'C' },
	{ "env", required_argument, NULL, 'e' },
	{ "model", required_argument, NULL, 'm' },
	{ "api-key", required_argument, NULL, 'k' },
	{ "branch", required_argument, NULL, 'b' },
	{ "root", required_argument, NULL, OPT_ROOT },
	{ "view-project", required_argument, NULL, OPT_VIEW_PROJECT },
	{ "view-scratch", required_argument, NULL, OPT_VIEW_SCRATCH },
	{ "view-arena-fd", required_argument, NULL, OPT_VIEW_ARENA_FD },
	{ "project", required_argument, NULL, OPT_PROJECT },
	{ "remote", required_argument, NULL, OPT_REMOTE },
	{ "sink-frames", no_argument, NULL, OPT_SINK_FRAMES },
	{ "split", no_argument, NULL, OPT_SPLIT },
	{ "bootstrap", no_argument, NULL, OPT_BOOTSTRAP },
	{ "fleet-parent", required_argument, NULL, OPT_FLEET_PARENT },
	{ "fleet-task", required_argument, NULL, OPT_FLEET_TASK },
	{ "sandbox", required_argument, NULL, OPT_SANDBOX },
	{ "color", required_argument, NULL, OPT_COLOR },
	{ "theme", required_argument, NULL, OPT_THEME },
	{ "cast", required_argument, NULL, OPT_CAST },
	{ "cast-compat", no_argument, NULL, OPT_CAST_COMPAT },
	{ "listen-sources", required_argument, NULL, OPT_LISTEN_SOURCES },
	{ "new", no_argument, NULL, OPT_NEW },
	{ "interactive", no_argument, NULL, 'i' },
	{ "debug", no_argument, NULL, 'd' },
	{ "answer", required_argument, NULL, OPT_ANSWER },
	{ "image", required_argument, NULL, OPT_IMAGE },
	{ "set", required_argument, NULL, OPT_SET },
	{ "get", required_argument, NULL, OPT_GET },
	{ "delete", required_argument, NULL, OPT_DELETE },
	{ "transient", no_argument, NULL, OPT_TRANSIENT },
	{ "ephemeral", no_argument, NULL, OPT_TRANSIENT },
	{ NULL, 0, NULL, 0 },
};

/*
 * The conventional API-key environment variable for a provider: its name
 * upper-cased with non-alphanumerics mapped to '_', suffixed "_API_KEY"
 * (openai -> OPENAI_API_KEY, openrouter -> OPENROUTER_API_KEY). Interned into
 * @gb (deduped, so stored once); returns NULL only when @name is too long.
 */
const char *fyai_config_provider_env_key(struct fy_generic_builder *gb,
					 const char *name)
{
	char buf[128];
	size_t i;

	if (strlen(name) + sizeof("_API_KEY") > sizeof(buf))
		return NULL;
	for (i = 0; name[i]; i++)
		buf[i] = isalnum((unsigned char)name[i]) ?
			 toupper((unsigned char)name[i]) : '_';
	strcpy(buf + i, "_API_KEY");
	return fy_gb_intern_string(gb, buf);
}

/* Resolve the model offering, provider, wire id, and derived endpoint. */
/*
 * True when the URL in force is one that fyai derived, rather than one the
 * user named: a built-in default, or the endpoint of any provider in the
 * catalogue. A derived URL belongs to the grammar it was derived for, so it
 * can be re-derived when the grammar changes; a URL that is none of these is
 * a proxy the user chose, and stays.
 */
static bool config_api_url_is_derived(fy_generic catalog, const char *url)
{
	fy_generic providers, provider, endpoints, endpoint;
	const char *root;

	if (fy_str_empty(url) || fyai_grammar_default_url(url))
		return true;
	providers = fy_get(catalog, "providers");
	fy_foreach(provider, providers) {
		root = fy_get(provider, "root_url", "");
		endpoints = fy_get(provider, "endpoints");
		fy_foreach(endpoint, endpoints) {
			const char *path = fy_get(endpoint, "endpoint", "");

			if (*root && *path &&
			    !strcmp(url, fy_sprintfa("%s%s", root, path)))
				return true;
		}
	}
	return false;
}

/*
 * A change of `api` alone leaves the URL of the old grammar. When the stored
 * URL is the catalogue URL of another grammar of the provider, the user did
 * not choose it: keep the grammar and derive the URL from it. A URL derived
 * for another provider (a built-in default, or the endpoint of another
 * catalogue provider) is also replaced, else the request and its key go to
 * that provider. Keep any other URL, such as a proxy.
 */
static void config_api_url_follow_grammar(struct fyai_cfg *cfg,
					  fy_generic catalog,
					  fy_generic cat_prov)
{
	const struct fyai_grammar *other;
	fy_generic ep, want;
	const char *root, *url;

	ep = fyai_catalog_endpoint(cat_prov, cfg->api_mode);
	if (fy_is_invalid(ep))
		return;
	root = fy_get(cat_prov, "root_url", "");
	url = fy_get(ep, "endpoint", "");
	want = fy_stringf(cfg->gb, "%s%s", root, url);
	if (fy_equal(want, cfg->api_url))
		return;
	fyai_grammar_foreach(other) {
		if (other->mode == cfg->api_mode)
			continue;
		ep = fyai_catalog_endpoint(cat_prov, other->mode);
		if (fy_is_invalid(ep))
			continue;
		if (!fy_equal(fy_stringf(cfg->gb, "%s%s", root,
					 fy_get(ep, "endpoint", "")),
			      cfg->api_url))
			continue;
		fyai_cfg_notice(cfg, "api_url %s is the endpoint of %s, not of %s; using %s",
				cfg->api_url, other->name,
				fyai_grammar(cfg)->name,
				fy_castp(&want, ""));
		cfg->api_url = fy_gb_intern_string(cfg->gb,
						   fy_castp(&want, ""));
		return;
	}
	if (config_api_url_is_derived(catalog, cfg->api_url)) {
		fyai_cfg_notice(cfg, "api_url %s is the endpoint of another provider; "
				"using %s", cfg->api_url, fy_castp(&want, ""));
		cfg->api_url = fy_gb_intern_string(cfg->gb,
						   fy_castp(&want, ""));
	}
}

static int config_resolve_catalog_model(struct fyai_cfg *cfg,
					fy_generic catalog,
					fy_generic *cat_provp)
{
	const struct fyai_grammar *other;
	fy_generic cat_prov, cat_offer, cat_ep, pinned_prov;
	fy_generic preferred_offer;
	const char *pmid, *slash;
	char *pfx;

	pinned_prov = fy_invalid;
	slash = cfg->model ? strchr(cfg->model, '/') : NULL;
	if (slash) {
		pfx = strndup(cfg->model, slash - cfg->model);
		if (!pfx)
			return -1;
		pinned_prov = fyai_catalog_provider(catalog, pfx);
		if (fy_is_valid(pinned_prov))
			cfg->model = fy_gb_intern_string(cfg->gb, slash + 1);
		free(pfx);
	}

	if (fy_is_valid(pinned_prov)) {
		cat_prov = pinned_prov;
		fyai_catalog_offering(cat_prov, cfg->model, &cat_offer);
	} else {
		cat_prov = fy_invalid;
		cat_offer = fy_invalid;
		if (cfg->provider && *cfg->provider) {
			cat_prov = fyai_catalog_provider(catalog, cfg->provider);
			preferred_offer = fyai_catalog_offering(cat_prov,
							 cfg->model, &cat_offer);
			if (fy_is_invalid(preferred_offer))
				cat_prov = fy_invalid;
		}
		if (fy_is_invalid(cat_prov))
			cat_prov = fyai_catalog_provider_for_model(catalog,
							cfg->model, &cat_offer);
	}
	if (fy_is_valid(cat_prov))
		cfg->provider = fy_gb_intern_string(cfg->gb,
						fy_get(cat_prov, "name", ""));
	pmid = fy_get(cat_offer, "provider_model_id", "");
	if (*pmid)
		cfg->model = fy_gb_intern_string(cfg->gb, pmid);

	/*
	 * The grammar and its URL are one choice. A stored pair belongs to the
	 * provider the model had when it was stored, so a model of another
	 * provider can arrive with a grammar that provider does not speak: the
	 * request is then built for one API and sent to the endpoint of another,
	 * and the server rejects it (an Anthropic Messages endpoint answering a
	 * Responses body complains about `tool_choice`, which one spells as a
	 * string and the other as an object).
	 */
	cat_ep = fyai_catalog_endpoint(cat_prov, cfg->api_mode);
	if (fy_is_valid(cat_prov) && fy_is_invalid(cat_ep)) {
		/* Take the first grammar the provider offers that fyai speaks. */
		fyai_grammar_foreach(other) {
			cat_ep = fyai_catalog_endpoint(cat_prov, other->mode);
			if (fy_is_valid(cat_ep)) {
				cfg->api_mode = other->mode;
				break;
			}
		}
		if (fy_is_valid(cat_ep)) {
			if (config_api_url_is_derived(catalog, cfg->api_url))
				cfg->api_url = fy_gb_intern_string(cfg->gb,
						fy_sprintfa("%s%s",
							fy_get(cat_prov, "root_url", ""),
							fy_get(cat_ep, "endpoint", "")));
			else
				/* The user named this URL: keep it, and say the
				 * grammar it must now accept. */
				fyai_cfg_notice(cfg, "api_url %s is kept for "
						"model '%s', which speaks %s; the "
						"endpoint must accept that grammar",
						cfg->api_url, cfg->model,
						fyai_api_to_string(cfg->api_mode));
		}
	}
	if (!cfg->api_url || !*cfg->api_url) {
		cat_ep = fyai_catalog_endpoint(cat_prov, cfg->api_mode);
		if (fy_is_valid(cat_ep))
			cfg->api_url = fy_gb_intern_string(cfg->gb,
					fy_sprintfa("%s%s",
						fy_get(cat_prov, "root_url", ""),
						fy_get(cat_ep, "endpoint", "")));
	}
	else if (fy_is_valid(cat_prov)) {
		config_api_url_follow_grammar(cfg, catalog, cat_prov);
	}
	*cat_provp = cat_prov;
	return 0;
}

/*
 * A model of a grammar that a local program serves: `PROVIDER/MODEL` with the
 * default provider of that grammar selects it, as does `api`. The program owns
 * its login. A model that the catalogue provider of the grammar offers goes
 * to the program as the id of that provider, with the limits of the
 * catalogue; another name goes as it is. True when @cfg is such a model.
 */
static bool config_resolve_local_model(struct fyai_cfg *cfg, fy_generic catalog)
{
	const struct fyai_grammar *grammar;
	fy_generic cat_model, offer, any_offer;
	const char *slash, *listed, *pmid, *own;
	size_t len;
	long long max_out;

	/*
	 * A model that a catalogue provider pins leaves a local program: the
	 * catalogue then selects the grammar of that provider.
	 */
	slash = strchr(cfg->model, '/');
	if (fyai_grammar(cfg)->cli && slash &&
	    fy_is_valid(fyai_catalog_provider(catalog,
			fy_sprintfa("%.*s", (int)(slash - cfg->model),
				    cfg->model)))) {
		cfg->api_mode = fyai_grammar_next(NULL)->mode;
		cfg->api_url = NULL;
		return false;
	}
	/*
	 * A bare name that the catalogue knows only under a provider the
	 * program does not serve (gpt-* on claude-code) leaves the program:
	 * staying would keep the program's provider on a model it cannot run.
	 */
	if (fyai_grammar(cfg)->cli && !slash) {
		own = fyai_grammar_catalog_provider(fyai_grammar(cfg), cfg);
		if (own && *own &&
		    fy_is_invalid(fyai_catalog_offering(
				fyai_catalog_provider(catalog, own),
				cfg->model, &any_offer)) &&
		    fy_is_valid(fyai_catalog_provider_for_model(catalog,
						cfg->model, &any_offer))) {
			cfg->api_mode = fyai_grammar_next(NULL)->mode;
			cfg->api_url = NULL;
			cfg->provider = NULL;
			return false;
		}
	}
	fyai_grammar_foreach(grammar) {
		if (!grammar->cli)
			continue;
		len = strlen(grammar->default_provider);
		if (strncmp(cfg->model, grammar->default_provider, len) ||
		    cfg->model[len] != '/')
			continue;
		cfg->api_mode = grammar->mode;
		cfg->model = fy_gb_intern_string(cfg->gb, cfg->model + len + 1);
		break;
	}
	grammar = fyai_grammar(cfg);
	if (!grammar->cli)
		return false;
	if (!*cfg->model)
		cfg->model = grammar->default_model;
	cfg->provider = grammar->default_provider;
	cfg->api_url = grammar->default_url;
	/* A catalogue name goes to the program as the id of its provider. */
	listed = fyai_grammar_catalog_provider(grammar, cfg);
	if (listed) {
		fyai_catalog_offering(fyai_catalog_provider(catalog, listed),
				      cfg->model, &offer);
		pmid = fy_get(offer, "provider_model_id", "");
		if (*pmid)
			cfg->model = fy_gb_intern_string(cfg->gb, pmid);
	}
	cfg->shell_tool_supported = false;
	cfg->web_search_supported = false;
	cfg->web_search_type = NULL;
	/* The CLI has no hosted search: the request is the CLI's, not ours. */
	cfg->web_search = false;
	cfg->response_compaction_supported = false;
	cat_model = fyai_catalog_resolved_model(catalog, cfg->model);
	cfg->image_input_supported = true;
	if (fy_is_valid(cat_model) && cfg->max_tokens == DEFAULT_MAX_TOKENS) {
		max_out = fy_get(cat_model, "max_output_tokens", 0LL);
		if (max_out > 0)
			cfg->max_tokens = (int)max_out;
	}
	return true;
}

int fyai_config_usage_target(const struct fyai_cfg *cfg, const char *name,
			     struct fyai_cfg *out)
{
	fy_generic catalog, prov, url;
	const char *policy, *provider;

	*out = *cfg;
	catalog = fyai_catalog_effective(out->catalog, out->gb);
	prov = fyai_catalog_provider(catalog, name);
	url = fy_get(prov, "usage_url", fy_invalid);
	if (!fy_is_string(url) || !*fy_castp(&url, ""))
		return 0;
	provider = fy_gb_intern_string(out->gb, fy_get(prov, "name", ""));
	out->usage_url = fy_gb_intern_string(out->gb, fy_castp(&url, ""));
	if (!provider || !out->usage_url) {
		fyai_cfg_error(out, "cannot retain the usage endpoint of "
			       "provider '%s'", name);
		return -1;
	}
	policy = fy_get(prov, "access_policy", "standard");
	if (!fyai_access_policy_parse(policy, &out->access_policy)) {
		fyai_cfg_error(out, "provider '%s' has unknown access policy '%s'",
			       provider, policy);
		return -1;
	}
	if (!cfg->provider || strcasecmp(cfg->provider, provider)) {
		out->api_key = NULL;
		out->api_key_ref = NULL;
		out->no_auth = false;
		out->chatgpt_auth = false;
	}
	out->provider = provider;
	/* A local program grammar has no HTTP profile. */
	if (fyai_grammar(out)->cli)
		out->api_mode = fyai_grammar_next(NULL)->mode;
	return 1;
}

/* Resolve model settings from the catalogue and provider defaults. */
int fyai_config_resolve_model(struct fyai_cfg *cfg)
{
	fy_generic catalog, cat_prov, cat_ep, cat_model, search_type;
	fy_generic usage_url;
	const char *env, *val;
	const char *secret_name;
	char *secret = NULL;
	size_t secret_len = 0;
	long long max_out;

	cfg->access_policy = FYAI_ACCESS_STANDARD;
	cfg->usage_url = NULL;

	/* Use a grammar-specific model when none is configured. */
	if (!cfg->model || !*cfg->model)
		cfg->model = fyai_grammar(cfg)->default_model;
	/* A provider prefix with nothing after it names no model. */
	if (cfg->model[strlen(cfg->model) - 1] == '/') {
		fyai_cfg_error(cfg, "model '%s' names a provider and no model",
			       cfg->model);
		return -1;
	}

	catalog = fyai_catalog_effective(cfg->catalog, cfg->gb);

	if (config_resolve_local_model(cfg, catalog))
		return 0;

	/* Resolve catalogue data even when the endpoint is overridden. */
	if (config_resolve_catalog_model(cfg, catalog, &cat_prov))
		return -1;

	/*
	 * Capability validation against the catalogue (skipped entirely for
	 * models it does not know).
	 */
	cat_model = fyai_catalog_resolved_model(catalog, cfg->model);
	if (fy_is_valid(cat_model)) {
		/* A decision model answers typed questions; it cannot chat. */
		if (fyai_catalog_model_has_cap(cat_model, "decisions")) {
			fyai_cfg_error(cfg, "model '%s' is a decision model: it "
				       "answers typed questions and cannot "
				       "chat; name it as the model of a decider "
				       "(decisions/NAME/model)", cfg->model);
			return -1;
		}
		if (!cfg->reasoning_optional &&
		    ((cfg->reasoning_effort && *cfg->reasoning_effort) ||
		     (cfg->reasoning_summary && *cfg->reasoning_summary)) &&
		    fyai_model_supports_temperature(cat_model)) {
			fyai_cfg_error(cfg, "model '%s' is not reasoning-capable (catalog)",
				cfg->model);
			return -1;
		}
		if (cfg->max_tokens == DEFAULT_MAX_TOKENS) {
			max_out = fy_get(cat_model, "max_output_tokens", 0LL);
			if (max_out > 0)
				cfg->max_tokens = (int)max_out;
		}
	}

	/*
	 * A model the catalogue does not know still resolves to the built-in
	 * default endpoint below (OpenAI/Anthropic per the selected grammar);
	 * give it the conventional provider for that grammar so the
	 * <PROVIDER>_API_KEY fallback and turn metadata work - otherwise a valid
	 * OpenAI-shaped model typed without a catalogue entry (e.g. gpt-4o-mini)
	 * fails with a misleading "no API key".
	 */
	if (!cfg->provider || !*cfg->provider)
		cfg->provider = fyai_grammar(cfg)->default_provider;

	/*
	 * Get endpoint capabilities from the catalogue by protocol. Do not use
	 * the endpoint position because providers can use different endpoint
	 * orders. Also find the provider by name. This lookup supplies provider
	 * capabilities when the catalogue does not contain the model.
	 *
	 * If the catalogue does not describe an endpoint, assume that the
	 * endpoint does not accept the built-in shell tool. The function shell
	 * tool is portable, but an unsupported declaration rejects the request.
	 */
	if (fy_is_invalid(cat_prov) && cfg->provider)
		cat_prov = fyai_catalog_provider(catalog, cfg->provider);
	val = fy_get(cat_prov, "access_policy", "standard");
	if (!fyai_access_policy_parse(val, &cfg->access_policy)) {
		fyai_cfg_error(cfg, "provider '%s' has unknown access policy '%s'",
			       cfg->provider ? cfg->provider : "", val);
		return -1;
	}
	usage_url = fy_get(cat_prov, "usage_url", fy_invalid);
	if (fy_is_string(usage_url) && *fy_castp(&usage_url, "")) {
		cfg->usage_url = fy_gb_intern_string(cfg->gb,
						     fy_castp(&usage_url, ""));
		if (!cfg->usage_url) {
			fyai_cfg_error(cfg, "cannot retain the usage endpoint of "
				       "provider '%s'",
				       cfg->provider ? cfg->provider : "?");
			return -1;
		}
	}
	cat_ep = fyai_catalog_endpoint(cat_prov, cfg->api_mode);
	cfg->shell_tool_supported = fy_get(fy_get(cat_ep, "capabilities"),
					   "shell_tool_supported", false);
	/* Image input is a model modality, independent of the provider. */
	cfg->image_input_supported = fy_is_valid(cat_model) &&
		config_contains(fy_get(cat_model, "modalities", fy_seq_empty),
				fy_value("image"));
	cfg->web_search_supported =
		fyai_catalog_endpoint_has_hosted_tool(cat_ep, "web_search");
	search_type = fyai_catalog_endpoint_hosted_tool_type(cat_ep,
							     "web_search");
	cfg->web_search_type = fy_is_string(search_type) ?
		fy_gb_intern_string(cfg->gb, fy_castp(&search_type, "")) : NULL;
	cfg->response_compaction_supported =
		fy_get(fy_get(cat_ep, "capabilities"),
		       "response_compaction_supported", false);

	/*
	 * With no explicit api_key (from --api-key or a config `api_key` env
	 * mapping), fall back to the provider's conventional environment
	 * variable, e.g. OPENAI_API_KEY / ANTHROPIC_API_KEY / OPENROUTER_API_KEY.
	 */
	if (cfg->api_key_auto && (!cfg->api_key || !*cfg->api_key) &&
	    cfg->provider && *cfg->provider) {
		env = fyai_config_provider_env_key(cfg->gb, cfg->provider);
		if (env) {
			val = getenv(env);
			if (val && *val)
				cfg->api_key = fy_gb_intern_string(cfg->gb, val);
		}
		secret_name = fy_sprintfa("fyai:api-key/%s", cfg->provider);

		if ((!cfg->api_key || !*cfg->api_key) &&
		    !fyai_transport_supervised() &&
		    fyai_secret_kernel_get(secret_name, &secret, &secret_len) == FYAI_SECRET_OK) {
			cfg->api_key = fy_gb_intern_string(cfg->gb, secret);
			fyai_secret_clear_and_free(&secret, &secret_len);
		}
	}

	if (fy_str_empty(cfg->api_url))
		cfg->api_url = fyai_grammar(cfg)->default_url;

	return 0;
}

/* Does the model take reasoning options? An unknown model can. */
static bool config_model_reasons(struct fyai_cfg *cfg)
{
	fy_generic catalog, model;

	catalog = fyai_catalog_effective(cfg->catalog, cfg->gb);
	model = fyai_catalog_resolved_model(catalog, cfg->model);
	return fy_is_invalid(model) || !fyai_model_supports_temperature(model);
}

/*
 * Disable or reject a feature that the grammar or the endpoint cannot carry,
 * before a request that the API would reject is sent.
 */
int fyai_config_grammar_gate(struct fyai_cfg *cfg)
{
	const struct fyai_grammar *grammar = fyai_grammar(cfg);

	if (cfg->web_search && !cfg->web_search_supported) {
		if (!cfg->web_search_notice_emitted)
			fyai_cfg_notice(cfg, "native web search is not supported by provider '%s' "
					"for the %s endpoint; disabling it",
					cfg->provider ? cfg->provider : "",
					grammar->name);
		cfg->web_search_notice_emitted = true;
		cfg->web_search = false;
	}

	/*
	 * The configuration commonly enables the built-in shell for every
	 * model. Where the endpoint does not accept its declaration, use the
	 * function shell tool instead of failing the run. Not a failure: an
	 * error here would also demote the next real one.
	 */
	if (cfg->enable_builtin_shell && !fyai_provider_native_shell(cfg)) {
		if (!grammar->builtin_shell)
			fyai_cfg_notice(cfg, "the built-in shell tool is not "
					"available with the %s; using the "
					"function shell tool", grammar->title);
		else if (cfg->chatgpt_auth)
			fyai_cfg_notice(cfg, "the built-in shell tool is not "
					"accepted with ChatGPT authentication; "
					"using the function shell tool");
		else
			fyai_cfg_notice(cfg, "the built-in shell tool is an "
					"OpenAI feature; provider '%s' does "
					"not accept it, using the function "
					"shell tool",
					cfg->provider ? cfg->provider : "");
		cfg->enable_builtin_shell = false;
		cfg->enable_tools = true;
	}
	if (cfg->reasoning_optional && fyai_grammar_reasoning_set(cfg) &&
	    (!grammar->reasoning || !config_model_reasons(cfg))) {
		fyai_cfg_notice(cfg, "model '%s' takes no reasoning options "
				"with the %s; the persona runs without them",
				cfg->model ? cfg->model : "", grammar->title);
		cfg->reasoning_effort = NULL;
		cfg->reasoning_summary = NULL;
	}
	if (!grammar->reasoning && fyai_grammar_reasoning_set(cfg)) {
		fyai_cfg_error(cfg, "reasoning options are not supported "
			"with the %s yet", grammar->title);
		return -1;
	}
	if (!grammar->logprobs && (cfg->logprobs || cfg->top_logprobs >= 0)) {
		fyai_cfg_error(cfg, "logprobs are not supported with the %s",
			       grammar->title);
		return -1;
	}
	return 0;
}

static int config_queue_op(struct fyai_cfg *cfg, char op, const char *key,
			   const char *value, bool persistent, bool command)
{
	struct fyai_config_op *co;

	if (cfg->config_op_count >= ARRAY_SIZE(cfg->config_ops)) {
		fyai_cfg_error(cfg, "too many config operations, max %zu",
			ARRAY_SIZE(cfg->config_ops));
		return -1;
	}
	co = &cfg->config_ops[cfg->config_op_count++];
	co->op = op;
	co->key = fy_gb_intern_string(cfg->gb, key);
	co->value = value ? fy_gb_intern_string(cfg->gb, value) : NULL;
	co->persistent = persistent;
	co->command = command;
	return 0;
}

static int config_queue_set_literal(struct fyai_cfg *cfg, const char *key,
				    const char *value, bool persistent,
				    bool command)
{
	return config_queue_op(cfg, 's', key, value, persistent, command);
}

static int config_queue_set_quoted(struct fyai_cfg *cfg, const char *key,
				   const char *value, bool persistent,
				   bool command)
{
	char *buf, *p;
	const char *s;
	size_t len, extra;
	int rc;

	extra = 2;
	for (s = value; *s; s++) {
		extra++;
		if (*s == '\'')
			extra++;
	}
	buf = malloc(extra + 1);
	if (!buf)
		return -1;
	p = buf;
	*p++ = '\'';
	for (s = value; *s; s++) {
		*p++ = *s;
		if (*s == '\'')
			*p++ = '\'';
	}
	*p++ = '\'';
	*p = '\0';
	rc = config_queue_set_literal(cfg, key, buf, persistent, command);
	len = strlen(buf);
	memset(buf, 0, len);
	free(buf);
	return rc;
}

int fyai_config_queue_set(struct fyai_cfg *cfg, const char *key,
			  const char *value, bool quoted)
{
	return quoted ? config_queue_set_quoted(cfg, key, value, false, false) :
		config_queue_set_literal(cfg, key, value, false, false);
}

static bool config_has_command_ops(struct fyai_cfg *cfg)
{
	size_t i;

	for (i = 0; i < cfg->config_op_count; i++)
		if (cfg->config_ops[i].command)
			return true;
	return false;
}

/* Replay every queued set and delete over @*docp. */
static int config_ops_replay(struct fyai_cfg *cfg, fy_generic *docp)
{
	struct fyai_config_op *co;
	fy_generic doc = *docp, v;
	size_t i;

	for (i = 0; i < cfg->config_op_count; i++) {
		co = &cfg->config_ops[i];
		switch (co->op) {
		case 's':
			v = config_parse_value(cfg->gb, co->value);
			if (fy_is_invalid(v)) {
				fyai_cfg_error(cfg, "config override %s: cannot parse value '%s'",
					co->key, co->value);
				return -1;
			}
			doc = fy_set_at_pathstr(cfg->gb, doc, co->key, v);
			if (fy_is_invalid(doc)) {
				fyai_cfg_error(cfg, "config override %s: failed",
					co->key);
				return -1;
			}
			break;
		case 'd':
			doc = fy_delete_at_pathstr(cfg->gb, doc, co->key);
			if (fy_is_invalid(doc)) {
				fyai_cfg_error(cfg, "config override %s: delete failed",
					co->key);
				return -1;
			}
			break;
		default:
			break;
		}
	}
	*docp = doc;
	return 0;
}

/*
 * Fold every pending --set into @cfg as the highest-precedence layer, so this
 * invocation sees the edited values. Builds one transient document by replaying
 * every queued set/delete in order, then overlays it via fyai_config_apply.
 * Store the resulting --set ops on top of any explicit --config in
 * cfg->config_cli so branch config derivation overlays them.
 */
static int apply_config_set_ops(struct fyai_cfg *cfg)
{
	fy_generic doc, cli;

	if (!cfg->config_op_count)
		return 0;
	doc = fy_is_valid(cfg->config_doc) ?
	      cfg->config_doc : fy_map_empty;
	/* Layer --set ops over any explicit --config already in config_cli. */
	cli = fy_is_mapping(cfg->config_cli) ? cfg->config_cli : fy_map_empty;
	if (config_ops_replay(cfg, &doc) || config_ops_replay(cfg, &cli))
		return -1;
	cfg->config_cli = cli;
	/* CLI --set/-m overrides never touch the arena, but `config effective`
	 * (and anything else reading cfg->config_doc this run) should still
	 * see the model_info: block for whatever model they landed on. */
	doc = fyai_config_sync_catalog(cfg->gb,
				       fyai_catalog_effective(cfg->catalog, cfg->gb),
				       doc);
	cfg->config_doc = doc;
	return fyai_config_apply(cfg, doc);
}

struct config_cli_options {
	const char *config;
	const char *env;
	const char *api_key;
	int arg_index;
	bool help;
	/* The words of the options that a client of --remote keeps for itself. */
	bool *remote_own;
};

static int config_parse_set_option(struct fyai_cfg *cfg, int argc, char *argv[])
{
	char *eq, *k;
	int rc;

	eq = strchr(optarg, '=');
	if (eq) {
		k = strndup(optarg, eq - optarg);
		if (!k)
			return -1;
		rc = config_queue_op(cfg, 's', k, eq + 1, true, true);
		free(k);
	} else {
		if (optind >= argc) {
			fyai_cfg_error(cfg, "--set %s: missing value", optarg);
			return -1;
		}
		rc = config_queue_op(cfg, 's', optarg, argv[optind++],
				      true, true);
	}
	return rc;
}

/* Parse the command-line options that configure the current invocation. */
static int config_parse_cli_options(struct fyai_cfg *cfg, int argc, char *argv[],
				    struct config_cli_options *options)
{
	struct stat st;
	char *end;
	long fd;
	int opt, first, i;

	options->config = NULL;
	options->env = NULL;
	options->api_key = NULL;
	options->help = false;
	options->remote_own = fy_gb_alloc(cfg->gb, (size_t)argc * sizeof(bool),
					  _Alignof(bool));
	if (!options->remote_own) {
		fyai_cfg_error(cfg, "cannot allocate the options of the command line");
		return -1;
	}
	memset(options->remote_own, 0, (size_t)argc * sizeof(bool));

	optind = 0;
	optarg = NULL;

	/* '+' stops parsing at the first non-option (the verb or prompt). */
	for (;;) {
		first = optind > 0 ? optind : 1;
		opt = getopt_long(argc, argv, "+hvC:e:m:k:b:id", long_options, NULL);
		if (opt == -1)
			break;
		switch (opt) {
		case 'h':
			options->help = true;
			break;
		case 'v':
		case OPT_VERSION:
			printf("fyai %s\n", VERSION);
			return 1;
		case 'C':
			options->config = fy_gb_intern_string(cfg->gb, optarg);
			break;
		case 'e':
			options->env = fy_gb_intern_string(cfg->gb, optarg);
			break;
		case 'b':
			if (fyai_cfg_set_branch(cfg, optarg))
				return -1;
			break;
		case 'm':
			if (config_queue_set_quoted(cfg, "model", optarg,
						    false, false))
				return -1;
			break;
		case 'k':
			options->api_key = fy_gb_intern_string(cfg->gb, optarg);
			break;
		case OPT_SANDBOX:
			if (config_queue_set_quoted(cfg, "sandbox_profile", optarg,
						    false, false))
				return -1;
			break;
		case OPT_NEW:
			cfg->new_conversation = true;
			break;
		case 'i':
			cfg->interactive = true;
			break;
		case 'd':
			cfg->debug++;
			/*
			 * Unmask the detail behind a failure: the routine
			 * fallbacks, and the chain of callers unwinding behind
			 * the error that caused it, each with its origin.
			 */
			fyai_diag_enable(fyai_cfg_diag(cfg), FYAIET_DEBUG, true);
			fyai_diag_enable(fyai_cfg_diag(cfg), FYAIET_INFO, true);
			fyai_diag_set_source(fyai_cfg_diag(cfg), true);
			break;
		case OPT_COLOR:
			if (config_queue_set_quoted(cfg, "display/color", optarg,
						    false, false))
				return -1;
			break;
		case OPT_CAST_COMPAT:
			cfg->cast_compat = true;
			break;
		case OPT_LISTEN_SOURCES:
			cfg->listen_sources = fy_gb_intern_string(cfg->gb, optarg);
			break;
		case OPT_CAST:
			cfg->cast_path = fy_gb_intern_string(cfg->gb, optarg);
			if (fyai_cfg_ignore_path(cfg, optarg))
				return -1;
			break;
		case OPT_THEME:
			if (config_queue_set_quoted(cfg, "display/theme", optarg,
						    false, false))
				return -1;
			break;
		case OPT_ANSWER:
			if (cfg->answer_count >= ARRAY_SIZE(cfg->answers)) {
				fyai_cfg_error(cfg, "too many answers, max %zu",
					ARRAY_SIZE(cfg->answers));
				return -1;
			}
			cfg->answers[cfg->answer_count++] =
				fy_gb_intern_string(cfg->gb, optarg);
			break;
		case OPT_IMAGE:
			if (cfg->image_count >= ARRAY_SIZE(cfg->images)) {
				fyai_cfg_error(cfg, "too many images, max %zu",
					ARRAY_SIZE(cfg->images));
				return -1;
			}
			cfg->images[cfg->image_count++] =
				fy_gb_intern_string(cfg->gb, optarg);
			break;
		case OPT_SET:
			if (config_parse_set_option(cfg, argc, argv))
				return -1;
			break;
		case OPT_GET:
			if (config_queue_op(cfg, 'g', optarg, NULL, false, true))
				return -1;
			break;
		case OPT_DELETE:
			if (config_queue_op(cfg, 'd', optarg, NULL, true, true))
				return -1;
			break;
		case OPT_VIEW_PROJECT:
			cfg->view.project = fy_gb_intern_string(cfg->gb, optarg);
			break;
		case OPT_VIEW_SCRATCH:
			cfg->view.scratch = fy_gb_intern_string(cfg->gb, optarg);
			break;
		case OPT_VIEW_ARENA_FD:
			errno = 0;
			fd = strtol(optarg, &end, 10);
			if (errno || !*optarg || *end || fd < 3 || fd > INT_MAX ||
			    fstat((int)fd, &st) || !S_ISDIR(st.st_mode)) {
				fyai_cfg_error(cfg, "view: '%s' names no arena directory", optarg);
				return -1;
			}
			if (fyai_fsview_arena_adopt(&cfg->view, cfg->gb, &cfg->arena_dir, (int)fd)) {
				fyai_cfg_error(cfg, "view: cannot adopt the arena descriptor %ld: %s",
					       fd, strerror(errno));
				return -1;
			}
			break;
		case OPT_ROOT:
			if (fyai_cfg_set_root(cfg, optarg))
				return -1;
			break;
		case OPT_TRANSIENT:
			cfg->transient = true;
			break;
		case OPT_BOOTSTRAP:
			cfg->bootstrap_confirmed = true;
			break;
		case OPT_FLEET_PARENT:
			cfg->fleet_parent = fy_gb_intern_string(cfg->gb, optarg);
			break;
		case OPT_FLEET_TASK:
			cfg->fleet_task = strtoll(optarg, NULL, 10);
			if (cfg->fleet_task <= 0) {
				fyai_cfg_error(cfg, "--fleet-task '%s': not a task", optarg);
				return -1;
			}
			break;
		case OPT_PROJECT:
		case OPT_REMOTE:
		case OPT_SPLIT:
			if (opt == OPT_PROJECT) {
				cfg->project = fy_gb_intern_string(cfg->gb, optarg);
			} else if (opt == OPT_SPLIT) {
				/* The words of --remote, to a worker of this process. */
				cfg->remote = true;
				cfg->split = true;
			} else {
				/* "." is the server that this directory finds. */
				cfg->remote = true;
				cfg->remote_socket = strcmp(optarg, ".") ?
					fy_gb_intern_string(cfg->gb, optarg) : NULL;
			}
			/* A long option without a short form has words of its own. */
			for (i = first; i < optind && i < argc; i++)
				options->remote_own[i] = true;
			break;
		case OPT_SINK_FRAMES:
			cfg->sink_frames = true;
			break;
		default:
			fyai_cfg_error(cfg, "run 'fyai help' for the commands and "
				   "options");
			return -1;
		}
	}
	options->arg_index = optind;
	return 0;
}

/*
 * Select the branch that the resume verb names, before the configuration is
 * loaded. The branch is selected for this invocation only, exactly as --branch
 * is, so stored HEAD does not move. With no branch and no --last, the picker
 * selects during the session. Returns 0, or -1 with a diagnostic raised.
 */
int fyai_config_select_resume(struct fyai_cfg *cfg)
{
	struct fyai_resume_args *args = &cfg->cmd.args.resume;
	char cwd[PATH_MAX];
	char *name;

	if (args->branch)
		return fyai_cfg_set_branch(cfg, args->branch);
	if (!args->last)
		return 0;

	if (!getcwd(cwd, sizeof(cwd))) {
		fyai_cfg_error(cfg, "resume: cannot read the current directory");
		return -1;
	}
	name = fyai_peek_branch_pick(NULL, cfg->root_spec, cwd, args->all, NULL);
	if (!name) {
		fyai_cfg_error(cfg, args->all ?
			"resume: no resumable session; run fyai to start one" :
			"resume: no resumable session started in this "
			"directory; use --all, or run fyai to start one");
		return -1;
	}
	if (fyai_cfg_set_branch(cfg, name)) {
		free(name);
		return -1;
	}
	free(name);
	return 0;
}

/* The state that the steps of the setup share. */
struct config_setup {
	struct fyai_cfg *cfg;
	int argc;
	char **argv;
	int arg_index;
	struct config_cli_options cli;
	char **help_argv;
	char *remote_argv[4];
	int ret;
};

/* Make the builder and the diagnostics, and read the reload state. */
static int config_setup_init(struct config_setup *s)
{
	struct fyai_cfg *cfg = s->cfg;
	struct fy_generic_builder_cfg gb_cfg;
	const char *version;

	memset(&gb_cfg, 0, sizeof(gb_cfg));
	gb_cfg.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED;
	cfg->gb = fy_generic_builder_create(&gb_cfg);
	if (!cfg->gb)
		goto err_out;

	fyai_config_set_defaults(cfg);
	cfg->config_session = fy_invalid;
	cfg->config_cli = fy_invalid;
	cfg->remote_args = fy_invalid;
	cfg->remote_resume = fy_invalid;
	if (getenv(FYAI_RELOAD_FD_ENV)) {
		cfg->reload_state = config_reload_read(cfg);
		if (!fy_is_mapping(cfg->reload_state))
			goto err_out;
		cfg->arena_dir = fy_get(cfg->reload_state, "arena", "");
		if (!cfg->arena_dir || !*cfg->arena_dir) {
			fyai_cfg_error(cfg, "reload: missing arena path");
			goto err_out;
		}
	}

	/*
	 * main() gives the command line of a Claude Agent SDK the claude-sdk
	 * command. A command line that still has the form of an SDK asks for
	 * the version, or could not be given the command.
	 */
	if (fyai_claude_sdk_argv(s->argc, s->argv)) {
		version = fyai_claude_sdk_version(s->argc, s->argv);
		fyai_cfg_error_check(cfg, version, err_out,
				     "cannot make the arguments of claude-sdk");
		printf("%s\n", version);
		s->ret = 1;
		return 1;
	}
	return 0;
err_out:
	s->ret = -1;
	return -1;
}

/*
 * Return true when this TTY invocation should default to --split mode
 * (terminal client + child worker, enabling /background). Applies to bare
 * interactive invocations, explicit -i prompts, and the resume/switch verbs;
 * excludes non-TTY runs, --remote, --sink-frames, -h, one-shot prompts, and
 * other verbs.
 */
static bool config_split_default(const struct config_setup *s)
{
	const struct fyai_cfg *cfg = s->cfg;
	const char *word;

	if (cfg->remote || cfg->sink_frames || s->cli.help ||
	    !isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO))
		return false;
	if (s->arg_index >= s->argc)
		return true;
	word = s->argv[s->arg_index];
	if (!strcmp(word, "resume") || !strcmp(word, "switch"))
		return true;
	return cfg->interactive && !fyai_cmd_is_verb(word);
}

/* Parse the global options, and the arguments of --remote and -h. */
static int config_setup_args(struct config_setup *s)
{
	struct fyai_cfg *cfg = s->cfg;
	int rc, i;

	rc = config_parse_cli_options(cfg, s->argc, s->argv, &s->cli);
	if (rc > 0) {
		s->ret = rc;
		return 1;
	}
	if (rc < 0)
		goto err_out;
	s->arg_index = s->cli.arg_index;
	if (config_split_default(s))
		cfg->remote = cfg->split = true;

	/*
	 * --remote keeps its own options and gives every other word to the
	 * server; this process runs `remote run`. Without it, --project is the
	 * directory to work in.
	 */
	if (cfg->remote) {
		cfg->remote_args = fy_seq_empty;
		for (i = 1; i < s->argc; i++) {
			if (i < s->arg_index && s->cli.remote_own[i])
				continue;
			cfg->remote_args = fy_append(cfg->gb, cfg->remote_args,
						     fy_value(cfg->gb, s->argv[i]));
			if (i < s->arg_index)
				cfg->remote_globals++;
		}
		fyai_cfg_error_check(cfg, fy_is_sequence(cfg->remote_args), err_out,
				     "cannot keep the command line of --remote");
		cfg->remote_words = s->arg_index < s->argc;
		s->remote_argv[0] = s->argv[0];
		s->remote_argv[1] = (char *)"remote";
		s->remote_argv[2] = (char *)"run";
		s->remote_argv[3] = NULL;
		s->argv = s->remote_argv;
		s->argc = 3;
		s->arg_index = 1;
		s->cli.help = false;
	} else if (cfg->project && chdir(cfg->project)) {
		fyai_cfg_error(cfg, "--project '%s': %s", cfg->project, strerror(errno));
		goto err_out;
	}

	/*
	 * -h is the help command: `fyai -h WORDS` is `fyai help WORDS`. The
	 * registry copies the words it parses, so the vector lives only for
	 * this call.
	 */
	if (s->cli.help) {
		s->help_argv = calloc((size_t)(s->argc - s->arg_index) + 2,
				   sizeof(*s->help_argv));
		fyai_cfg_error_check(cfg, s->help_argv, err_out,
				     "cannot make the arguments of help");
		s->help_argv[0] = (char *)"help";
		for (i = s->arg_index; i < s->argc; i++)
			s->help_argv[1 + i - s->arg_index] = s->argv[i];
		s->argc = 1 + s->argc - s->arg_index;
		s->argv = s->help_argv;
		s->arg_index = 0;
	}
	return 0;
err_out:
	s->ret = -1;
	return -1;
}

/* Load the configuration and fold in the reload state and --set. */
static int config_setup_load(struct config_setup *s)
{
	struct fyai_cfg *cfg = s->cfg;
	fy_generic doc, session, key;
	char *def_arena_dir = NULL;
	int rc;

	/*
	 * $FYAI_BRANCH backs --branch and must be settled before the config is
	 * loaded: the config lives in the branch entry, so the branch has to be
	 * known to read the right one.
	 */
	if (fyai_cfg_branch_from_env(cfg))
		goto err_out;

	/*
	 * A verb of the registry is parsed here, and its early hook runs: the
	 * resume verb selects a branch for the same reason, before the
	 * configuration of that branch is read.
	 */
	if (s->arg_index < s->argc && fyai_cmd_is_verb(s->argv[s->arg_index]) &&
	    fyai_cmd_early(cfg, s->argc - s->arg_index, s->argv + s->arg_index))
		goto err_out;

	rc = fyai_config_load(cfg, s->cli.config, s->cli.env);
	if (rc)
		goto err_out;
	if (fy_is_mapping(cfg->reload_state)) {
		doc = fy_get(cfg->reload_state, "config", fy_invalid);
		session = fy_get(cfg->reload_state, "session", fy_invalid);
		key = fy_get(cfg->reload_state, "key", fy_invalid);
		if (!fy_is_mapping(doc) ||
		    (fy_is_valid(session) && !fy_is_null(session) &&
		     !fy_is_mapping(session)) ||
		    (fy_is_valid(key) && !fy_is_null(key) &&
		     !fy_is_string(key))) {
			fyai_cfg_error(cfg, "reload: invalid configuration handoff");
			goto err_out;
		}
		if (fy_is_mapping(session)) {
			cfg->config_session = session;
			if (fyai_config_validate_document(cfg,
				config_merge(cfg->gb, doc, session),
				"reload session config"))
				goto err_out;
			if (fyai_config_apply(cfg, session))
				goto err_out;
		}
		if (fy_is_string(key) && *fy_castp(&key, "")) {
			cfg->api_key = fy_gb_intern_string(cfg->gb,
							fy_castp(&key, ""));
			if (!cfg->api_key) {
				fyai_cfg_error(cfg, "reload: cannot retain API key");
				goto err_out;
			}
			cfg->api_key_ref = "mem:cli";
			cfg->api_key_explicit = true;
			cfg->api_key_auto = false;
		}
	}

	/*
	 * Fold pending --set edits into this run before model/theme resolution,
	 * so `--set model=X` (or display/theme, etc.) takes effect immediately.
	 * They also persist at storage-open time (see fyai_apply_config_ops).
	 */
	if (apply_config_set_ops(cfg))
		goto err_out;
	/* Command-line secrets have absolute precedence over configuration
	 * intent, including a pending --set api_key operation. */
	if (s->cli.api_key) {
		cfg->api_key = s->cli.api_key;
		cfg->api_key_ref = "mem:cli";
		cfg->api_key_explicit = true;
		cfg->api_key_auto = false;
	}

	/*
	 * Resolve the Markdown selector once. Its palette, background variant,
	 * fenced-code theme, and terminal chrome feed every subsequent render.
	 */
	if (cfg->markdown)
		fyai_markdown_load_style(cfg);
	fyai_config_focus_bg_check(cfg);

	/* if no arena dir, use the default */
	if (!cfg->arena_dir) {
		def_arena_dir = fyai_default_arena_dir();
		cfg->arena_dir = fy_gb_intern_string(cfg->gb, def_arena_dir);
		free(def_arena_dir);
		def_arena_dir = NULL;
	}
	return 0;
err_out:
	s->ret = -1;
	return -1;
}

/* Dispatch a verb, a config run or a prompt. */
static int config_setup_dispatch(struct config_setup *s)
{
	struct fyai_cfg *cfg = s->cfg;
	const char *verb = NULL;
	bool stdin_prompt;
	char *prompt = NULL;

	/*
	 * A known verb at optind dispatches; otherwise it's a prompt. A command
	 * of the registry hides a table verb of the same name.
	 */
	verb = s->arg_index < s->argc && fyai_cmd_is_verb(s->argv[s->arg_index]) ?
	       s->argv[s->arg_index] : NULL;

	if (!verb && s->arg_index >= s->argc && !cfg->interactive &&
	    config_has_command_ops(cfg)) {
		/*
		 * A bare --set/--get/--delete run (no verb, no prompt, and not
		 * -i) is a config-only invocation: dispatch the config verb as
		 * a no-op so storage opens without requiring an API key; the
		 * global ops run in fyai_run. An explicit -i still wants the
		 * interactive prompt loop even with pending --set ops queued -
		 * those still run in fyai_run either way.
		 */
		cfg->cmd.run = FYAI_RUN_CONFIG;
		s->ret = 0;
	} else if (verb) {
		s->argv += s->arg_index;
		s->argc -= s->arg_index;
		/* The flags of a registry command come from its definition,
		 * and the gate below reads them. */
		if (fyai_cmd_configure(cfg, s->argc, s->argv))
			goto err_out;
		s->ret = 0;
	} else {
		stdin_prompt = (!cfg->interactive && s->arg_index >= s->argc &&
				!terminal_is_tty(STDIN_FILENO)) ||
			       (s->arg_index < s->argc && s->argc - s->arg_index == 1 &&
				!strcmp(s->argv[s->arg_index], "-"));

		/* No prompt and a terminal on stdin: drop into interactive mode. */
		if (s->arg_index >= s->argc && !stdin_prompt)
			cfg->interactive = true;

		/*
		 * An interactive session that names no branch starts one of
		 * its own, so the conversation the last session left is kept
		 * and is resumed deliberately. --new clears a named branch and
		 * a pinned root is read-only, so neither starts a session.
		 */
		cfg->fresh_session = cfg->interactive && !cfg->branch_explicit &&
			!cfg->new_conversation && !cfg->root_spec;

		prompt = NULL;
		if (stdin_prompt) {
			prompt = read_all_stdin();
			cfg->stdin_consumed = true;
			if (!prompt) {
				fyai_cfg_error(cfg, "failed to read prompt from stdin");
				goto err_out;
			}
		} else if (s->arg_index < s->argc) {
			prompt = join_args(s->argc - s->arg_index, s->argv + s->arg_index);
			if (!prompt) {
				fyai_cfg_error(cfg, "Out of memory");
				goto err_out;
			}
		}
		/*
		 * A session started again on a fresh view has had its first prompt already.
		 * The mark is for this process alone: a program that the session runs does not inherit it.
		 */
		if (getenv("FYAI_SESSION_RESTART")) {
			unsetenv("FYAI_SESSION_RESTART");
			free(prompt);
			prompt = NULL;
		}
		cfg->prompt = fy_gb_intern_string(cfg->gb, prompt ? prompt : "");
		free(prompt);
		prompt = NULL;

		cfg->cmd.run = FYAI_RUN_PROMPT;
		s->ret = 0;
	}
	return 0;
err_out:
	s->ret = -1;
	return -1;
}

int fyai_config_setup(struct fyai_cfg *cfg, int argc, char *argv[])
{
	struct config_setup s = { .cfg = cfg, .argc = argc, .argv = argv,
				  .ret = -1 };
	struct fyai_diag *diag;
	int rc;

	if (!cfg)
		return -1;

	/* The diagnostics are a dependency of the configuration: the owner
	 * set them before this call, and every report below goes there. */
	diag = cfg->diag;
	memset(cfg, 0, sizeof(*cfg));
	cfg->diag = diag;

	rc = config_setup_init(&s) || config_setup_args(&s) ||
	     config_setup_load(&s) || config_setup_dispatch(&s);
	if (rc)
		goto out;

	/*
	 * Features with no Messages-API mapping yet: extended thinking (the
	 * reasoning options), the OpenAI built-in shell tool, and logprobs.
	 * Reject them up front rather than sending a request the API 400s.
	 * Only request-making verbs are affected (this runs after verb
	 * dispatch so the verb flags are known); config verbs must be able
	 * to inspect and fix such a config.
	 */
	/* Resolving the model parses the catalogue: only a run that reads it
	 * pays for that. */
	if (fyai_cfg_needs_model(cfg) && fyai_config_resolve_model(cfg)) {
		s.ret = -1;
		goto out;
	}
	if (fyai_cfg_makes_requests(cfg) && fyai_config_grammar_gate(cfg)) {
		s.ret = -1;
		goto out;
	}

	free(s.help_argv);
	return s.ret;

out:
	free(s.help_argv);
	fyai_config_cleanup(cfg);
	return s.ret;
}
