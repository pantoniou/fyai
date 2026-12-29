/*
 * fyai_transport_boot.c - start the credential transport and become its client
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#define FYAI_MODULE FYAIEM_INIT

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include "fyai_trace.h"
#include "fyai_memfd.h"
#include "fyai.h"
#include "fyai_host.h"
#include "fyai_pidfd.h"
#include "fyai_agent.h"
#include "fyai_event.h"
#include "fyai_secret.h"
#include "fyai_auth.h"
#include "fyai_transport.h"
#include "fyai_transport_boot.h"
#include "fyai_config.h"
#include "fyai_transport_cfg.h"
#include "fyai_systemone.h"
#include "fyai_transport_client.h"
#include "fyai_transport_ctl.h"
#include "fyai_transport_sock.h"
#include "utils.h"
#include "fyai_resume_report.h"

/* What the component reports into its sink. */
#define fyai_transport_error(_tp, _fmt, ...) \
	fyai_diag_type((_tp)->diag, FYAIET_ERROR, \
		       (_fmt) , ## __VA_ARGS__)

#define fyai_transport_error_check(_tp, _cond, _label, _fmt, ...) \
	fyai_diag_check((_tp)->diag, (_cond), _label, (_fmt) , \
			## __VA_ARGS__)

extern char **environ;

static int ctx_call(struct fyai_transport_state *tp, struct fy_generic_builder *gb,
			    fy_generic req, int fd, fy_generic *reply, const char **why);

/* The execution id of the supervisor, which is also the root agent. */
#define ROOT_EXEC_ID 1
#define FYAI_CTL_DRAIN_BATCH 32

bool fyai_transport_supervised(void)
{
	const char *fd = getenv(FYAI_TRANSPORT_FD_ENV);

	return fd && *fd;
}

bool fyai_env_is_credential(const char *name)
{
	static const char *const suffixes[] = { "_API_KEY", "_APIKEY", NULL };
	size_t n = strlen(name), i;
	size_t s;

	/* The MCP client reads this one; it is not a model credential. */
	if (!strcasecmp(name, "MCP_API_KEY"))
		return false;
	for (i = 0; suffixes[i]; i++) {
		s = strlen(suffixes[i]);

		if (n > s && !strcasecmp(name + n - s, suffixes[i]))
			return true;
	}
	return false;
}

/* Remove the credentials of the model providers from the environment. */
static int env_scrub(const struct fyai_cfg *cfg)
{
	char name[256];
	const char *ref;
	size_t i, len;
	bool removed;
	int rc = 0;
	const char *eq, *end;
	size_t n;

	do {
		removed = false;
		for (i = 0; environ && environ[i]; i++) {
			eq = strchr(environ[i], '=');

			len = eq ? (size_t)(eq - environ[i]) : strlen(environ[i]);
			if (len >= sizeof(name)) {
				rc = -1;
				continue;
			}
			memcpy(name, environ[i], len);
			name[len] = '\0';
			if (!fyai_env_is_credential(name))
				continue;
			if (unsetenv(name) < 0) {
				rc = -1;
				continue;
			}
			removed = true;
			break;
		}
	} while (removed);

	/* The variables that the credential source of this run names. */
	ref = cfg->api_key_ref;
	while (ref && *ref) {
		end = strchr(ref, '|');
		n = end ? (size_t)(end - ref) : strlen(ref);

		if (n > 4 && !strncmp(ref, "env:", 4) && n - 4 < sizeof(name)) {
			memcpy(name, ref + 4, n - 4);
			name[n - 4] = '\0';
			if (unsetenv(name) < 0)
				rc = -1;
		}
		ref = end ? end + 1 : NULL;
	}
	return rc;
}

/* The control conversation. */

struct boot {
	struct fyai_cfg *cfg;
	int ctl;
	long long seq;
	bool found;		/* the `found` field of the last ok reply */
	char error[256];
};

/* Wait for the reply to @req, skipping events. */
static int boot_call(struct boot *b, struct fy_generic_builder *gb,
		     fy_generic req, int fd, const char **why)
{
	struct pollfd pfd = { .fd = b->ctl, .events = POLLIN };
	fy_generic reply, op, m;
	int rc;

	rc = fyai_ctl_send(b->ctl, req, fd, 0);
	if (rc) {
		*why = "cannot send to the credential transport";
		return rc;
	}
	for (;;) {
		rc = poll(&pfd, 1, 30000);
		if (rc < 0 && errno == EINTR)
			continue;
		if (rc <= 0) {
			*why = "the credential transport did not answer";
			return rc < 0 ? -errno : -ETIMEDOUT;
		}
		rc = fyai_ctl_recv(b->ctl, gb, &reply, NULL);
		if (rc == -EAGAIN)
			continue;
		if (rc) {
			*why = "the credential transport exited before it was ready";
			return rc;
		}
		op = fy_get(reply, "op", fy_invalid);
		if (fy_equal(op, "event"))
			continue;
		if (fy_equal(op, "ok")) {
			b->found = fy_get(reply, "found", false);
			return 0;
		}
		if (fy_equal(op, "error")) {
			m = fy_get(reply, "message", fy_invalid);
			snprintf(b->error, sizeof(b->error), "the credential transport refused: %s",
				 fy_is_string(m) ? fy_castp(&m, "") : "no reason");
			*why = b->error;
			return -EPERM;
		}
		*why = "the credential transport sent an unexpected reply";
		return -EPROTO;
	}
}

static int boot_send(struct boot *b, fy_generic (*build)(struct boot *,
			 struct fy_generic_builder *, void *), void *arg, int fd,
		     const char **why)
{
	char storage[2 * FYAI_CTL_MAX + FY_GENERIC_BUILDER_LINEAR_IN_PLACE_MIN_SIZE];
	struct fy_generic_builder *gb;

	gb = fy_generic_builder_create_in_place(FYGBCF_SCOPE_LEADER, NULL,
						 storage, sizeof(storage));
	if (!gb) {
		*why = "out of memory";
		return -ENOMEM;
	}
	return boot_call(b, gb, build(b, gb, arg), fd, why);
}

struct admit_arg {
	struct fyai_transport_allow *allow;
	size_t n;
};

static fy_generic build_init(struct boot *b, struct fy_generic_builder *gb, void *arg)
{
	enum fyai_transport_level *level = arg;

	return fy_mapping(gb, "op", "init", "seq", ++b->seq,
			  "version", (long long)FYAI_CTL_VERSION,
			  "level", fyai_transport_level_name(*level),
			  "log", b->cfg->transport_logging,
			  "wire", b->cfg->wire_logging,
			  "whitewash", b->cfg->whitewash_api_keys);
}

static fy_generic build_credential(struct boot *b, struct fy_generic_builder *gb,
				   void *arg)
{
	(void)arg;
	return fy_mapping(gb, "op", "credential", "seq", ++b->seq, "name", "cli",
			  "value", b->cfg->api_key);
}

static fy_generic build_probe(struct boot *b, struct fy_generic_builder *gb,
			      void *arg)
{
	const char *source = arg;

	return fy_mapping(gb, "op", "probe", "seq", ++b->seq, "credential", source);
}

static fy_generic build_profiles(struct boot *b, struct fy_generic_builder *gb,
				 void *arg)
{
	return fy_mapping(gb, "op", "profiles", "seq", ++b->seq, "profiles",
			  fyai_ctl_profiles_encode(gb, arg));
}

static fy_generic build_admit(struct boot *b, struct fy_generic_builder *gb,
			      void *arg)
{
	struct admit_arg *a = arg;

	return fy_mapping(gb, "op", "admit", "seq", ++b->seq,
			  "id", (long long)ROOT_EXEC_ID, "parent", 0LL,
			  "pid", (long long)getpid(), "uid", (long long)getuid(),
			  "grant", fyai_ctl_grant_encode(gb, a->allow, a->n));
}

/* Start the transport: fork it and execute this program as `fyai transport`. */
static pid_t transport_spawn(struct fyai_cfg *cfg, int ctl_child, int ctl_parent)
{
	const char *argv[9];
	pid_t pid;
	int n = 0;

	pid = fork();
	if (pid)
		return pid;
	close(ctl_parent);
	argv[n++] = "fyai";
	argv[n++] = "--color";
	argv[n++] = "off";
	argv[n++] = "transport";
	argv[n++] = "--control-fd";
	argv[n++] = fy_sprintfa("%d", ctl_child);
	if (cfg->arena_dir && *cfg->arena_dir) {
		argv[n++] = "--arena";
		argv[n++] = cfg->arena_dir;
	}
	argv[n] = NULL;
	/* The child starts with the signal state of a new program. */
	{
		sigset_t none;

		sigemptyset(&none);
		sigprocmask(SIG_SETMASK, &none, NULL);
	}
	fyai_exec_self(argv);
	_exit(127);
}

/* Copy @argv without the arguments that carry a key. */
static char **argv_without_key(int argc, char **argv)
{
	char **out = calloc((size_t)argc + 1, sizeof(*out));
	int i, n = 0;

	if (!out)
		return NULL;
	for (i = 0; i < argc; i++) {
		if (!strcmp(argv[i], "--")) {
			while (i < argc)
				out[n++] = argv[i++];
			break;
		}
		if (!strcmp(argv[i], "-k") || !strcmp(argv[i], "--api-key")) {
			i++;			/* and its value */
			continue;
		}
		if (!strncmp(argv[i], "--api-key=", 10) ||
		    (argv[i][0] == '-' && argv[i][1] == 'k'))
			continue;
		out[n++] = argv[i];
	}
	out[n] = NULL;
	return out;
}

/* Give the next image the stdin prompt that this one consumed. */
static int stdin_restore(const struct fyai_cfg *cfg)
{
	size_t len, done = 0;
	int fd;
	ssize_t n;

	if (!cfg->stdin_consumed || !fyai_memfd_available())
		return 0;
	len = cfg->prompt ? strlen(cfg->prompt) : 0;
	fd = fyai_memfd("fyai-stdin", false);
	if (fd < 0)
		return -1;
	while (done < len) {
		n = write(fd, cfg->prompt + done, len - done);

		if (n <= 0) {
			close(fd);
			return -1;
		}
		done += n;
	}
	if (lseek(fd, 0, SEEK_SET) < 0 || dup2(fd, STDIN_FILENO) < 0) {
		close(fd);
		return -1;
	}
	if (fd != STDIN_FILENO)
		close(fd);
	return 0;
}

static void transport_kill(pid_t pid)
{
	kill(pid, SIGKILL);
	waitpid(pid, NULL, 0);
}

static int transport_sanitize(struct fyai_cfg *cfg, int argc, char **argv,
			      char ***nargv)
{
	int rc;

	rc = env_scrub(cfg);
	fyai_cfg_error_check(cfg, !rc, err,
			     "credential isolation: cannot remove the credentials "
			     "from the environment");
	*nargv = argv_without_key(argc, argv);
	fyai_cfg_error_check(cfg, *nargv, err,
			     "credential isolation: cannot prepare the next image");
	rc = stdin_restore(cfg);
	fyai_cfg_error_check(cfg, !rc, err,
			     "credential isolation: cannot prepare the next image");
	return 0;
err:
	return -1;
}

static int fyai_credential_isolation_available(struct fyai_cfg *cfg,
						enum fyai_transport_level level)
{
	fyai_cfg_error_check(cfg, fyai_host_isolation_available(), err,
			     "credential isolation is not available on this system");
	fyai_cfg_error_check(cfg, !self_is_valgrinded(), err,
			     "credential isolation cannot run under valgrind: "
			     "the program cannot execute itself there");
	fyai_cfg_error_check(cfg, fyai_exec_self_available(), err,
			     "credential isolation cannot execute this program again");
	fyai_cfg_error_check(cfg, level != FYAI_TL_A, err,
			     "level-a needs the cgroup setup, which is not available yet; "
			     "use level-b or auto");
	return 0;
err:
	return -1;
}

const char *fyai_transport_effective_level(const struct fyai_transport_state *tp)
{
	const char *level;

	if (!tp->client)
		return "none";
	level = getenv(FYAI_TRANSPORT_ISOLATION_ENV);
	return level && *level ? level : "on";
}

void fyai_transport_status_text(struct fyai_transport_state *tp, char *buf, size_t size)
{
	char storage[4 * FYAI_CTL_MAX + FY_GENERIC_BUILDER_LINEAR_IN_PLACE_MIN_SIZE];
	const char *req = getenv(FYAI_TRANSPORT_REQUESTED_ENV);
	const char *level = fyai_transport_effective_level(tp);
	struct fy_generic_builder *gb;
	char asked[64] = "";
	fy_generic reply, lv;
	const char *why = "cannot create the transport status builder";
	int rc;

	if (!tp->client) {
		snprintf(buf, size, "none");
		return;
	}
	gb = fy_generic_builder_create_in_place(FYGBCF_SCOPE_LEADER, NULL,
					      storage, sizeof(storage));
	if (gb) {
		rc = ctx_call(tp, gb, fy_mapping(gb, "op", "status",
				"seq", ++tp->seq), -1, &reply, &why);
		if (!rc) {
			lv = fy_get(reply, "level", fy_invalid);
			if (fy_is_string(lv))
				level = fy_gb_intern_string(gb, fy_castp(&lv, ""));
			if (req && *req && strcmp(req, level))
				snprintf(asked, sizeof(asked), "requested %s; ", req);
			snprintf(buf, size, "%s (%stransport pid %lld; execution %llu of %zu; "
				 "%zu profiles; %lld in flight)", level, asked,
				 (long long)fy_get(reply, "pid", 0LL),
				 (unsigned long long)tp->exec,
				 (size_t)fy_len(fy_get(reply, "executions", fy_seq_empty)),
				 (size_t)fy_len(fy_get(reply, "profiles", fy_seq_empty)),
				 (long long)fy_get(reply, "active", 0LL));
			return;
		}
	}
	if (req && *req && strcmp(req, level))
		snprintf(asked, sizeof(asked), "requested %s; ", req);
	snprintf(buf, size, "%s (%stransport not answering: %s; process %ld, "
		 "channel %s)", level, asked, why, (long)tp->pid,
		 fyai_tclient_alive(tp->client) ? "up" : "down");
}

static inline bool transport_wants_chatgpt(const struct fyai_cfg *cfg)
{
	const char *why = NULL;

	return cfg->auth_mode == FYAI_AUTH_CHATGPT ||
	       (cfg->auth_mode == FYAI_AUTH_AUTO && !cfg->no_auth &&
		!fyai_api_local(cfg->api_mode) &&
		fy_str_empty(cfg->api_key) && !fyai_auth_chatgpt_eligible(cfg, &why));
}

int fyai_transport_bootstrap(struct fyai_cfg *cfg, int argc, char **argv)
{
	struct fyai_transport_grant grant = { 0 };
	struct fyai_transport_allow allow[FYAI_TPC_KINDS];
	char names[FYAI_TPC_KINDS][FYAI_TPC_NAME_MAX];
	enum fyai_transport_level level;
	struct admit_arg admit;
	struct boot b = { .cfg = cfg };
	const char *why = NULL;
	bool login, has_credential, session = fyai_cfg_session_mode(cfg);
	char **nargv = NULL, fdbuf[16];
	const char *env_key;
	int ctl[2] = { -1, -1 }, agent[2] = { -1, -1 };
	pid_t pid = -1;
	int rc;
	const char *over = getenv(FYAI_TRANSPORT_ISOLATION_ENV);
	const char *requested;

	/*
	 * The environment sets the level for one run; a test can turn it on. The
	 * user's value stays the level of every restart, and is marked so. In a
	 * supervised image the variable otherwise holds the level that the
	 * bootstrap chose, which is not what the configuration asks for.
	 */
	if (over && *over &&
	    (!fyai_transport_supervised() || getenv(FYAI_TRANSPORT_FORCED_ENV))) {
		cfg->agent_transport_isolation = fy_gb_intern_string(cfg->gb, over);
		cfg->layer_transport = NULL;
		if (!fyai_transport_supervised())
			setenv(FYAI_TRANSPORT_FORCED_ENV, "1", 1);
	}
	/*
	 * The transport of a session in a view is started by the first image,
	 * outside the view. An image inside one cannot start it: a level that
	 * was asked for later applies when fyai starts again.
	 */
	if (fyai_transport_supervised() || cfg->tool_exec || cfg->view.project ||
	    !fyai_cfg_makes_requests(cfg))
		return 0;
	requested = fyai_config_transport_isolation(cfg);
	rc = fyai_transport_level_parse(requested, &level);
	fyai_cfg_error_check(cfg, !rc, err,
			     "agent/transport_isolation: '%s' is not none, auto, "
			     "level-a, or level-b", requested);
	if (level == FYAI_TL_NONE)
		return 0;
	/* The host is asked for the best it has; a level that it lacks is an error. */
	if (level == FYAI_TL_AUTO)
		level = FYAI_TL_B;
	rc = fyai_credential_isolation_available(cfg, level);
	if (rc)
		goto err;

	/* The transport resolves the login source without exposing its tokens. */
	login = transport_wants_chatgpt(cfg) && !cfg->no_auth &&
		!fyai_api_local(cfg->api_mode);
	if (login) {
		rc = fyai_auth_chatgpt_eligible(cfg, &why);
		fyai_cfg_error_check(cfg, !rc || session, err, "%s", why);
		login = !rc;
	}
	if (login) {
		cfg->api_key_ref = FYAI_AUTH_CHATGPT_REF;
		cfg->chatgpt_auth = true;
		cfg->api_url = fyai_auth_chatgpt_url();
	}
	/* A local program holds its own login (fyai_claude_cli.c). */
	has_credential = login || cfg->no_auth || !fy_str_empty(cfg->api_key) ||
			 fyai_api_local(cfg->api_mode);
	if (!has_credential && !session) {
		env_key = cfg->provider ?
			fyai_config_provider_env_key(cfg->gb, cfg->provider) :
			NULL;
		fyai_cfg_error(cfg, "no API key for provider '%s' (set %s, "
			       "--api-key, or the secret api-key/%s); credential "
			       "isolation needs an API key, a login, or a "
			       "provider that takes none",
			       cfg->provider ? cfg->provider : "?",
			       env_key ? env_key : "<PROVIDER>_API_KEY",
			       cfg->provider ? cfg->provider : "PROVIDER");
		goto err;
	}

	rc = fyai_transport_profiles_add(&grant, cfg, &why);
	if (rc) {
		fyai_cfg_error(cfg, "credential isolation: %s", why);
		return -1;
	}
	admit.allow = allow;
	admit.n = fyai_transport_allow_for(cfg, names, allow);

	if (socketpair(AF_UNIX, SOCK_SEQPACKET, 0, ctl) ||
	    socketpair(AF_UNIX, SOCK_SEQPACKET, 0, agent)) {
		fyai_cfg_error(cfg, "credential isolation: cannot create the "
			       "channels: %s", strerror(errno));
		goto err;
	}
	b.ctl = ctl[0];
	pid = transport_spawn(cfg, ctl[1], ctl[0]);
	if (pid < 0) {
		fyai_cfg_error(cfg, "credential isolation: cannot start the "
			       "transport: %s", strerror(errno));
		goto err;
	}
	close(ctl[1]);
	ctl[1] = -1;

	rc = boot_send(&b, build_init, &level, -1, &why);
	if (!rc && login && !session) {
		rc = boot_send(&b, build_probe, (void *)FYAI_AUTH_CHATGPT_REF, -1, &why);
		if (!rc && !b.found) {
			why = cfg->auth_mode == FYAI_AUTH_CHATGPT ?
				"not logged in; run `fyai auth login`" :
				"no API key and no ChatGPT login: set a key or run `fyai auth login`";
			rc = -ENOENT;
		}
	}
	if (!rc && cfg->api_key_ref && !strcmp(cfg->api_key_ref, "mem:cli") &&
	    cfg->api_key && *cfg->api_key)
		rc = boot_send(&b, build_credential, NULL, -1, &why);
	if (!rc)
		rc = boot_send(&b, build_profiles, &grant, -1, &why);
	if (!rc)
		rc = boot_send(&b, build_admit, &admit, agent[1], &why);
	if (rc) {
		fyai_cfg_error(cfg, "credential isolation: %s", why);
		goto err;
	}
	close(agent[1]);
	agent[1] = -1;

	/* From here on, nothing of the credentials may reach the next image. */
	if (transport_sanitize(cfg, argc, argv, &nargv))
		goto err;
	fcntl(agent[0], F_SETFD, 0);
	fcntl(ctl[0], F_SETFD, 0);
	snprintf(fdbuf, sizeof(fdbuf), "%d", agent[0]);
	setenv(FYAI_TRANSPORT_FD_ENV, fdbuf, 1);
	snprintf(fdbuf, sizeof(fdbuf), "%d", ctl[0]);
	setenv(FYAI_TRANSPORT_CTL_ENV, fdbuf, 1);
	snprintf(fdbuf, sizeof(fdbuf), "%d", ROOT_EXEC_ID);
	setenv(FYAI_TRANSPORT_EXEC_ENV, fdbuf, 1);
	snprintf(fdbuf, sizeof(fdbuf), "%ld", (long)pid);
	setenv(FYAI_TRANSPORT_PID_ENV, fdbuf, 1);
	snprintf(fdbuf, sizeof(fdbuf), "%ld", (long)getpid());
	setenv(FYAI_TRANSPORT_OWNER_ENV, fdbuf, 1);
	/*
	 * The next image names the profiles from its configuration, and it no
	 * longer has the --api-key that made the source: say where the key is.
	 */
	if (cfg->api_key_ref)
		setenv(FYAI_TRANSPORT_KEYREF_ENV, cfg->api_key_ref, 1);
	/* What was asked for, so that `auto` can be told from what it became. */
	setenv(FYAI_TRANSPORT_REQUESTED_ENV, requested, 1);
	/* The next image finds the level from the environment, not the key. */
	setenv(FYAI_TRANSPORT_ISOLATION_ENV, fyai_transport_level_name(level), 1);

	fyai_transport_grant_clear(&grant);
	/* The transport is forked already; only the next image gets the token. */
	fyai_resume_handoff();
	fyai_exec_self((const char *const *)nargv);
	fyai_resume_handoff_end();
	fyai_cfg_error(cfg, "credential isolation: cannot execute this program "
		       "again: %s", strerror(errno));
err:
	free(nargv);
	fyai_transport_grant_clear(&grant);
	if (pid > 0)
		transport_kill(pid);
	for (rc = 0; rc < 2; rc++) {
		if (ctl[rc] >= 0)
			close(ctl[rc]);
		if (agent[rc] >= 0)
			close(agent[rc]);
	}
	return -1;
}

/* The supervisor. */

/*
 * Drain the control channel. The transport answers each request and reports
 * events; nobody waits for them here, so a full socket must not build up.
 */
static enum fyai_event_action ctl_drain(const struct fyai_event *ev)
{
	struct fyai_transport_state *tp = ev->userdata;
	char storage[2 * FYAI_CTL_MAX + FY_GENERIC_BUILDER_LINEAR_IN_PLACE_MIN_SIZE];
	struct fy_generic_builder *gb;
	fy_generic m, e, d;
	unsigned int n;
	int rc;

	gb = fy_generic_builder_create_in_place(FYGBCF_SCOPE_LEADER, NULL,
						 storage, sizeof(storage));
	if (!gb)
		return FYAIEA_CONTINUE;
	for (n = 0; n < FYAI_CTL_DRAIN_BATCH; n++) {
		fy_generic_builder_reset(gb);
		rc = fyai_ctl_recv(tp->ctl, gb, &m, NULL);
		if (!rc && fy_equal(fy_get(m, "op", fy_invalid), "event")) {
			e = fy_get(m, "event", fy_invalid);
			d = fy_get(m, "detail", fy_invalid);
			fyai_transport_trace(
				tp, "%s: %s",
				fy_is_string(e) ? fy_castp(&e, "") : "event",
				fy_is_string(d) ? fy_castp(&d, "") : "");
		}
		if (rc == -EAGAIN)
			return FYAIEA_CONTINUE;
		if (rc) {
			/* The transport is gone; the next request reports it. */
			if (tp->src) {
				fyai_event_source_remove(tp->src);
				tp->src = NULL;
			}
			return FYAIEA_CONTINUE;
		}
	}
	return FYAIEA_CONTINUE;
}

/*
 * One request on the control connection of this process, and its reply. The
 * wait is a poll on the descriptor, not a nested event loop. This process has
 * one thread, so the drain source cannot run while the call waits and cannot
 * take the reply. Calls occur only for setup, configuration changes, child
 * admission, explicit status, and credential checks; transfers use the client.
 */
static int ctx_call2(struct fyai_transport_state *tp, struct fy_generic_builder *gb,
		     fy_generic req, int fd, int fd2, fy_generic *reply,
		     const char **why);

static int ctx_call(struct fyai_transport_state *tp, struct fy_generic_builder *gb,
		    fy_generic req, int fd, fy_generic *reply, const char **why)
{
	return ctx_call2(tp, gb, req, fd, -1, reply, why);
}

static int ctx_call2(struct fyai_transport_state *tp, struct fy_generic_builder *gb,
		     fy_generic req, int fd, int fd2, fy_generic *reply,
		     const char **why)
{
	struct pollfd pfd = { .fd = tp->ctl, .events = POLLIN };
	fy_generic op, m;
	int rc;

	*why = NULL;
	if (tp->ctl <= STDERR_FILENO) {
		*why = "this process has no control connection to the transport";
		return -ENOTCONN;
	}
	rc = fyai_ctl_send2(tp->ctl, req, fd, fd2, 0);
	if (rc) {
		snprintf(tp->why, sizeof(tp->why),
			 "cannot send to the credential transport on descriptor %d: %s",
			 tp->ctl, strerror(rc < 0 ? -rc : rc));
		*why = tp->why;
		return rc;
	}
	for (;;) {
		rc = poll(&pfd, 1, 30000);
		if (rc < 0 && errno == EINTR)
			continue;
		if (rc <= 0) {
			*why = "the credential transport did not answer";
			return rc < 0 ? -errno : -ETIMEDOUT;
		}
		rc = fyai_ctl_recv(tp->ctl, gb, reply, NULL);
		if (rc == -EAGAIN)
			continue;
		if (rc) {
			*why = "the credential transport is not available";
			return rc;
		}
		op = fy_get(*reply, "op", fy_invalid);
		/* Asynchronous logging acknowledgements have sequence zero. */
		if (fy_equal(op, "event") || !fy_get(*reply, "seq", 0LL))
			continue;
		if (fy_not_equal(fy_get(*reply, "seq", fy_invalid),
				 fy_get(req, "seq", fy_invalid))) {
			*why = "the credential transport returned an unexpected reply sequence";
			return -EPROTO;
		}
		if (fy_equal(op, "ok"))
			return 0;
		m = fy_get(*reply, "message", fy_invalid);
		*why = fy_is_string(m) ? fy_gb_intern_string(gb, fy_castp(&m, "")) :
			"the credential transport refused without a reason";
		return -EPERM;
	}
}

static bool names_have(const struct fyai_transport_state *tp, const char *name)
{
	unsigned int i;

	for (i = 0; i < tp->nnames; i++)
		if (!strcmp(tp->names[i], name))
			return true;
	return false;
}

static void names_add(struct fyai_transport_state *tp, const char *name)
{
	if (names_have(tp, name))
		return;
	if (tp->nnames >= ARRAY_SIZE(tp->names))
		return;
	snprintf(tp->names[tp->nnames++],
		 sizeof(tp->names[0]), "%.*s",
		 (int)sizeof(tp->names[0]) - 1, name);
}

/* Most profile names one configuration and its personas need. */
#define ENSURE_MAX	FYAI_CTL_MAX_GRANT

/*
 * Add the profiles that @cfg needs to @grant and its names to @names, without
 * repeating a name that is there. A profile that the configuration cannot
 * have is left out, and @why says why.
 */
static int ensure_add(const struct fyai_cfg *cfg, struct fyai_transport_grant *grant,
		      char names[][FYAI_TPC_NAME_MAX], size_t *n, const char **why)
{
	char one[FYAI_TPC_KINDS][FYAI_TPC_NAME_MAX];
	struct fyai_transport_allow allow[FYAI_TPC_KINDS];
	size_t i, j, cnt;
	int rc;

	rc = fyai_transport_profiles_add(grant, cfg, why);
	if (rc)
		return rc;
	cnt = fyai_transport_allow_for(cfg, one, allow);
	for (i = 0; i < cnt; i++) {
		for (j = 0; j < *n; j++)
			if (!strcmp(names[j], one[i]))
				break;
		if (j == *n && *n < ENSURE_MAX)
			snprintf(names[(*n)++], FYAI_TPC_NAME_MAX, "%.*s",
				 FYAI_TPC_NAME_MAX - 1, one[i]);
	}
	return 0;
}

/*
 * Add the profiles of every configured persona. A persona that does not
 * resolve is left out: a sub-agent that uses it fails when it starts, and an
 * unused persona must not fail this run.
 */
static void ensure_personas(struct fyai_ctx *ctx, struct fyai_transport_grant *grant,
			    char names[][FYAI_TPC_NAME_MAX], size_t *n)
{
	fy_generic personas = fy_get(fy_get(ctx->cfg->config_doc, "agent"),
				     "personas", fy_invalid);
	fy_generic key, persona;
	struct fyai_diag *diag = ctx->cfg->diag;
	struct fyai_cfg pc;
	const char *why;
	int rc;

	if (!fy_is_mapping(personas))
		return;
	fy_foreach_key_value(key, persona, personas) {
		if (!fy_is_mapping(persona))
			continue;
		/* The copy is a probe: what it raises is of no use to the user. */
		ctx->cfg->diag = NULL;
		rc = fyai_agent_persona_cfg(ctx, persona, false, &pc);
		ctx->cfg->diag = diag;
		if (rc)
			continue;
		(void)ensure_add(&pc, grant, names, n, &why);
	}
}

/* True when this execution holds a control connection that can state profiles. */
static bool ensure_can_state(const struct fyai_ctx *ctx)
{
	return ctx->transport->client &&
	       (ctx->transport->role == FYAI_TRANSPORT_OWNER ||
		ctx->transport->role == FYAI_TRANSPORT_SUPERVISOR) &&
	       ctx->transport->ctl > STDERR_FILENO;
}

/*
 * State @grant to the transport, and grant this execution the names in
 * @names besides those it has. Return 0 or -1, with a diagnostic.
 */
static int ensure_send(struct fyai_ctx *ctx, struct fyai_transport_grant *grant,
		       char names[][FYAI_TPC_NAME_MAX], size_t nneed)
{
	struct fy_generic_builder_cfg cfg = { .flags = FYGBCF_SCOPE_LEADER };
	struct fyai_transport_allow allow[ENSURE_MAX];
	struct fy_generic_builder *gb;
	fy_generic reply;
	const char *why = NULL;
	size_t i, n = 0;
	int rc;

	gb = fy_generic_builder_create(&cfg);
	fyai_error_check(ctx, gb, err, "out of memory");

	rc = ctx_call(ctx->transport, gb, fy_mapping(gb, "op", "profiles",
			"seq", ++ctx->transport->seq, "merge", true,
			"profiles", fyai_ctl_profiles_encode(gb, grant)),
		       -1, &reply, &why);
	fyai_error_check(ctx, !rc, err, "credential isolation: %s", why);

	/* The grant lists every name this execution may use, old and new. */
	for (i = 0; i < ctx->transport->nnames && n < ENSURE_MAX; i++) {
		allow[n].profile = ctx->transport->names[i];
		allow[n++].model = NULL;
	}
	for (i = 0; i < nneed && n < ENSURE_MAX; i++) {
		if (names_have(ctx->transport, names[i]))
			continue;
		allow[n].profile = names[i];
		allow[n++].model = NULL;
	}
	rc = ctx_call(ctx->transport, gb, fy_mapping(gb, "op", "grant",
			"seq", ++ctx->transport->seq,
			"id", (long long)ctx->transport->exec,
			"grant", fyai_ctl_grant_encode(gb, allow, n)),
		       -1, &reply, &why);
	fyai_error_check(ctx, !rc, err, "credential isolation: %s", why);
	for (i = 0; i < nneed; i++)
		names_add(ctx->transport, names[i]);
	fy_generic_builder_destroy(gb);
	return 0;
err:
	if (gb)
		fy_generic_builder_destroy(gb);
	return -1;
}

/*
 * Add the profiles of the decision models that the deciders use, with and
 * without images, so that a `decide` tool child that inherits the grant of
 * this execution can reach them. A decider that does not resolve is left out.
 */
static void ensure_deciders(struct fyai_ctx *ctx, struct fyai_transport_grant *grant,
			    char names[][FYAI_TPC_NAME_MAX], size_t *n)
{
	struct fy_generic_builder_cfg gcfg = { .flags = FYGBCF_SCOPE_LEADER };
	struct fy_generic_builder *gb;
	fy_generic list, e, url, cred;
	const char *why;
	char name[FYAI_TPC_NAME_MAX];
	bool images;
	size_t j;

	gb = fy_generic_builder_create(&gcfg);
	if (!gb)
		return;
	list = fyai_systemone_endpoints(ctx->cfg, gb);
	fy_foreach(e, list) {
		url = fy_get(e, "url", fy_invalid);
		cred = fy_get(e, "credential", fy_invalid);
		if (!fy_is_string(url) || !fy_is_string(cred))
			continue;
		for (images = false; ; images = true) {
			if (!fyai_transport_url_profile_add(grant,
					fy_castp(&url, ""), fy_castp(&cred, ""), NULL,
					fyai_systemone_headers(images), images,
					&why) &&
			    fyai_transport_url_profile_name(fy_castp(&url, ""),
					fy_castp(&cred, ""), images, name,
					sizeof(name))) {
				for (j = 0; j < *n; j++)
					if (!strcmp(names[j], name))
						break;
				if (j == *n && *n < ENSURE_MAX)
					snprintf(names[(*n)++], FYAI_TPC_NAME_MAX,
						 "%s", name);
			}
			if (images)
				break;
		}
	}
	fy_generic_builder_destroy(gb);
}

int fyai_transport_ensure(struct fyai_ctx *ctx)
{
	struct fyai_transport_grant grant = { 0 };
	char names[ENSURE_MAX][FYAI_TPC_NAME_MAX];
	const char *why = NULL;
	size_t nneed = 0, i;
	struct fyai_transport_allow root[FYAI_TPC_KINDS];
	char rn[FYAI_TPC_KINDS][FYAI_TPC_NAME_MAX];
	size_t cnt;
	bool all;
	int rc;

	/*
	 * Only the user session states profiles: it holds the primary control
	 * connection, as the supervisor or as the session in a view. A sub-agent
	 * has the grant its parent gave it, and the transport refuses what that
	 * grant lacks.
	 */
	if (!ensure_can_state(ctx))
		return 0;
	/* The personas change with the configuration; the model can change without. */
	if (ctx->transport->stated && ctx->transport->gen == ctx->cfg->config_generation) {
		cnt = fyai_transport_allow_for(ctx->cfg, rn, root);
		all = true;

		for (i = 0; i < cnt; i++)
			all &= names_have(ctx->transport, root[i].profile);
		if (all)
			return 0;
	}

	rc = ensure_add(ctx->cfg, &grant, names, &nneed, &why);
	fyai_error_check(ctx, !rc, err, "credential isolation: %s", why);
	ensure_personas(ctx, &grant, names, &nneed);
	ensure_deciders(ctx, &grant, names, &nneed);
	rc = ensure_send(ctx, &grant, names, nneed);
	if (rc)
		goto err;
	ctx->transport->gen = ctx->cfg->config_generation;
	ctx->transport->stated = true;
	fyai_transport_grant_clear(&grant);
	return 0;
err:
	fyai_transport_grant_clear(&grant);
	return -1;
}

int fyai_transport_ensure_usage(struct fyai_ctx *ctx,
				const struct fyai_cfg *cfg)
{
	struct fyai_transport_grant grant = { 0 };
	char names[1][FYAI_TPC_NAME_MAX];
	const char *why = NULL;
	int rc;

	if (!ensure_can_state(ctx) ||
	    !fyai_transport_profile_name(cfg, FYAI_TPC_USAGE, names[0],
					 sizeof(names[0])) ||
	    names_have(ctx->transport, names[0]))
		return 0;
	rc = fyai_transport_usage_profile_add(&grant, cfg, &why);
	fyai_error_check(ctx, !rc, err, "credential isolation: %s", why);
	rc = ensure_send(ctx, &grant, names, 1);
	if (rc)
		goto err;
	fyai_transport_grant_clear(&grant);
	return 0;
err:
	fyai_transport_grant_clear(&grant);
	return -1;
}

int fyai_transport_ensure_url(struct fyai_ctx *ctx, const char *url,
			      const char *credential, const char *key_header,
			      const char *const *headers, bool images, char *name, size_t size)
{
	struct fyai_transport_grant grant = { 0 };
	char names[1][FYAI_TPC_NAME_MAX];
	const char *why = NULL;
	int rc;

	rc = fyai_transport_url_profile_name(url, credential, images, name, size);
	fyai_error_check(ctx, rc, err, "credential isolation: the request has "
			 "no URL or no credential source");
	if (!ensure_can_state(ctx) || names_have(ctx->transport, name))
		return 0;
	rc = fyai_transport_url_profile_add(&grant, url, credential,
					    key_header, headers, images, &why);
	fyai_error_check(ctx, !rc, err, "credential isolation: %s", why);
	snprintf(names[0], sizeof(names[0]), "%s", name);
	rc = ensure_send(ctx, &grant, names, 1);
	if (rc)
		goto err;
	fyai_transport_grant_clear(&grant);
	return 0;
err:
	fyai_transport_grant_clear(&grant);
	return -1;
}

void fyai_transport_ctl_lend(struct fyai_transport_state *tp)
{
	if (!tp->src)
		return;
	fyai_event_source_remove(tp->src);
	tp->src = NULL;
}

void fyai_transport_ctl_reclaim(struct fyai_transport_state *tp)
{
	if (!tp->client || tp->ctl <= STDERR_FILENO || tp->src)
		return;
	(void)fyai_event_add_fd(fyai_loop_get(tp->loop), tp->ctl, FYAIEV_READ,
				ctl_drain, tp, &tp->src);
}

int fyai_transport_admit_child(struct fyai_transport_state *tp, pid_t pid, int pidfd,
			       int agent_fd, int ctl_fd, uint64_t *exec_id)
{
	struct fy_generic_builder_cfg cfg = { .flags = FYGBCF_SCOPE_LEADER };
	struct fyai_transport_allow allow[8];
	struct fy_generic_builder *gb;
	fy_generic reply;
	const char *why;
	unsigned int i;
	int rc;

	gb = fy_generic_builder_create(&cfg);
	fyai_transport_error_check(tp, gb, err, "out of memory");
	for (i = 0; i < tp->nnames; i++) {
		allow[i].profile = tp->names[i];
		allow[i].model = NULL;
	}
	rc = ctx_call2(tp, gb, fy_mapping(gb, "op", "admit",
			"seq", ++tp->seq,
			"id", 0LL, "parent", (long long)tp->exec,
			"pid", (long long)pid, "uid", (long long)getuid(),
			"grant", fyai_ctl_grant_encode(gb, allow,
						       tp->nnames)),
		       agent_fd, pidfd, &reply, &why);
	fyai_transport_error_check(
		tp, !rc, err_gb,
		"credential isolation: cannot register the sub-agent: %s", why);
	*exec_id = fy_get(reply, "id", 0LL);
	fyai_transport_error_check(
		tp, *exec_id, err_gb,
		"credential isolation: the transport gave no execution id");
	/* A child that shares the control connection of this process has no other. */
	if (ctl_fd >= 0) {
		rc = ctx_call(tp, gb, fy_mapping(gb, "op", "ctl",
				"seq", ++tp->seq, "id", (long long)*exec_id),
			      ctl_fd, &reply, &why);
		fyai_transport_error_check(tp, !rc, err_gb,
					   "credential isolation: cannot give the sub-agent a control "
					   "connection: %s",
					   why);
	}
	fy_generic_builder_destroy(gb);
	return 0;
err_gb:
	fy_generic_builder_destroy(gb);
err:
	return -1;
}

fy_generic fyai_transport_spawn_state(struct fyai_transport_state *tp,
				      struct fy_generic_builder *gb,
				      uint64_t exec_id)
{
	fy_generic names = fy_seq_empty;
	unsigned int i;

	for (i = 0; i < tp->nnames; i++)
		names = fy_append(gb, names, fy_value(gb, tp->names[i]));
	return fy_gb_mapping(gb, "exec", (long long)exec_id, "names", names);
}

int fyai_transport_child_attach(struct fyai_ctx *ctx, fy_generic state)
{
	struct fyai_transport_state *tp = ctx->transport;
	uint64_t exec_id = fy_get(state, "exec", 0LL);
	fy_generic name;

	fyai_error_check(ctx, exec_id &&
			 fcntl(FYAI_TRANSPORT_CHILD_AGENT_FD, F_GETFD) >= 0 &&
			 fcntl(FYAI_TRANSPORT_CHILD_CTL_FD, F_GETFD) >= 0, err,
			 "the credential transport channels of this sub-agent are not open");
	tp->client = fyai_tclient_open(fyai_ctx_loop(ctx), fyai_ctx_diag(ctx),
					      FYAI_TRANSPORT_CHILD_AGENT_FD, exec_id);
	fyai_error_check(ctx, tp->client, err,
			 "cannot open the credential transport client");
	tp->exec = exec_id;
	/* What the parent granted this child: it can grant no more to its own. */
	fy_foreach(name, fy_get(state, "names", fy_invalid)) {
		if (fy_is_string(name))
			names_add(tp, fy_castp(&name, ""));
	}
	tp->ctl = FYAI_TRANSPORT_CHILD_CTL_FD;
	(void)fyai_event_add_fd(fyai_loop_get(tp->loop), tp->ctl, FYAIEV_READ,
				ctl_drain, tp, &tp->src);
	tp->role = FYAI_TRANSPORT_CHILD;
	return 0;
err:
	return -1;
}

bool fyai_transport_holds_control(const struct fyai_transport_state *tp)
{
	return tp->client && tp->ctl > STDERR_FILENO &&
	       (tp->role == FYAI_TRANSPORT_OWNER ||
		tp->role == FYAI_TRANSPORT_SUPERVISOR);
}

bool fyai_transport_have_source(struct fyai_transport_state *tp, const char *src)
{
	struct fy_generic_builder_cfg gcfg = { .flags = FYGBCF_SCOPE_LEADER };
	struct fy_generic_builder *gb;
	fy_generic reply;
	bool found = false;
	const char *why;

	if (!tp->client)
		return false;
	/* Without a control connection only the transport can tell. */
	if (tp->ctl <= STDERR_FILENO)
		return true;
	gb = fy_generic_builder_create(&gcfg);
	if (!gb)
		return false;
	if (!ctx_call(tp, gb, fy_mapping(gb, "op", "probe",
			"seq", ++tp->seq, "credential", src), -1, &reply, &why))
		found = fy_get(reply, "found", false);
	fy_generic_builder_destroy(gb);
	return found;
}

bool fyai_transport_have_credential(struct fyai_transport_state *tp, const struct fyai_cfg *cfg)
{
	char src[512];

	/* A local program holds its own login (fyai_claude_cli.c). */
	if (cfg->no_auth || (cfg->api_key && *cfg->api_key) ||
	    fyai_api_local(cfg->api_mode))
		return true;
	if (!tp->client || !fyai_transport_credential_source(cfg, src, sizeof(src)))
		return false;
	return fyai_transport_have_source(tp, src);
}

int fyai_transport_describe(struct fyai_transport_state *tp, struct fy_generic_builder *gb,
			    uint64_t exec_id, fy_generic *out)
{
	fy_generic reply;
	const char *why;
	int rc;

	*out = fy_invalid;
	fyai_transport_error_check(tp, tp->client, err,
			"there is no credential transport in this run");
	rc = ctx_call(tp, gb, fy_mapping(gb, "op", "describe",
			"seq", ++tp->seq, "id", (long long)exec_id),
		      -1, &reply, &why);
	fyai_transport_error_check(tp, !rc, err, "profiles: %s",
			why ? why : "the credential transport did not answer");
	*out = reply;
	return 0;
err:
	return -1;
}

int fyai_transport_command(struct fyai_transport_state *tp, struct fy_generic_builder *gb,
			   const char *const *words, size_t nwords,
			   int format, fy_generic *out)
{
	fy_generic list = fy_seq_empty, reply;
	const char *why;
	size_t i;
	int rc;

	*out = fy_invalid;
	fyai_transport_error_check(tp, tp->client, err,
			"there is no credential transport in this run");
	for (i = 0; i < nwords; i++)
		list = fy_append(gb, list, fy_value(gb, words[i]));
	rc = ctx_call(tp, gb, fy_mapping(gb, "op", "cmd",
			"seq", ++tp->seq, "words", list,
			"format", (long long)format),
		      -1, &reply, &why);
	fyai_transport_error_check(tp, !rc, err, "%s",
			why ? why : "the credential transport did not answer");
	*out = fy_get(reply, "data", fy_null);
	return 0;
err:
	return -1;
}

int fyai_transport_env_grant(struct fyai_transport_state *tp, const char *const *names)
{
	struct fy_generic_builder_cfg gcfg = { .flags = FYGBCF_SCOPE_LEADER };
	struct fy_generic_builder *gb;
	fy_generic list = fy_seq_empty, reply;
	const char *why;
	size_t n = 0;
	int sv[2] = { -1, -1 };
	int rc;

	if (!tp->client || !names || !*names)
		return 0;
	fyai_transport_env_release(tp);
	gb = fy_generic_builder_create(&gcfg);
	fyai_transport_error_check(tp, gb, err, "out of memory");
	rc = fyai_transport_socketpair(sv);
	fyai_transport_error_check(
		tp, !rc, err_gb,
		"credential isolation: cannot make the credential channel: %s",
		strerror(errno));
	for (; *names && n < 16; names++, n++)
		list = fy_append(gb, list, fy_value(gb, *names));
	rc = ctx_call(tp, gb, fy_mapping(gb, "op", "envgrant",
			"seq", ++tp->seq, "names", list), sv[1], &reply, &why);
	close(sv[1]);
	sv[1] = -1;
	fyai_transport_error_check(
		tp, !rc, err_gb,
		"credential isolation: cannot get the credentials of the "
		"configured command: %s",
		why);
	fy_generic_builder_destroy(gb);
	tp->envfd = sv[0];
	return 0;
err_gb:
	fy_generic_builder_destroy(gb);
err:
	if (sv[0] >= 0)
		close(sv[0]);
	if (sv[1] >= 0)
		close(sv[1]);
	return -1;
}

void fyai_transport_env_take(struct fyai_transport_state *tp)
{
	char buf[65536];
	char *eq;
	ssize_t len;
	size_t off;

	if (tp->envfd <= STDERR_FILENO)
		return;
	len = recv(tp->envfd, buf, sizeof(buf) - 1, 0);
	close(tp->envfd);
	tp->envfd = 0;
	if (len <= 0)
		return;
	buf[len] = '\0';
	/* NAME=VALUE, each closed by a NUL. */
	for (off = 0; off < (size_t)len; off += strlen(buf + off) + 1) {
		eq = strchr(buf + off, '=');

		if (!eq || eq == buf + off)
			continue;
		*eq = '\0';
		if (setenv(buf + off, eq + 1, 1) < 0)
			fyai_transport_error(
				tp,
				"could not restore %s in the environment: %s",
				buf + off, strerror(errno));
	}
	fyai_secret_clear(buf, sizeof(buf));
}

void fyai_transport_env_release(struct fyai_transport_state *tp)
{
	if (tp->envfd > STDERR_FILENO)
		close(tp->envfd);
	tp->envfd = 0;
}

void fyai_transport_sync_logging(struct fyai_transport_state *tp)
{
	int rc;

	if (!tp->client || tp->ctl <= STDERR_FILENO)
		return;
	rc = fyai_ctl_send(tp->ctl,
			    fy_mapping("op", "log", "seq", 0LL,
				       "on", tp->cfg->transport_logging,
				       "wire", tp->cfg->wire_logging,
				       "whitewash", tp->cfg->whitewash_api_keys),
			    -1, MSG_DONTWAIT);
	fyai_transport_error_check(tp, !rc, out,
				   "could not update transport logging: %s",
				   strerror(-rc));
out:
	return;
}

int fyai_transport_attach(struct fyai_ctx *ctx)
{
	const char *fd = getenv(FYAI_TRANSPORT_FD_ENV);
	const char *exec = getenv(FYAI_TRANSPORT_EXEC_ENV);
	const char *ctl = getenv(FYAI_TRANSPORT_CTL_ENV);
	const char *pid = getenv(FYAI_TRANSPORT_PID_ENV);
	const char *owner = getenv(FYAI_TRANSPORT_OWNER_ENV);
	const char *keyref = getenv(FYAI_TRANSPORT_KEYREF_ENV);
	char names[FYAI_TPC_KINDS][FYAI_TPC_NAME_MAX];
	struct fyai_transport_allow allow[FYAI_TPC_KINDS];
	size_t n, i;
	int fdn, ctln;

	ctx->transport->ctl = -1;
	if (fy_str_empty(fd))
		return 0;
	/* Every image of the run names its profiles from the same source. */
	if (!fy_str_empty(keyref))
		ctx->cfg->api_key_ref = fy_gb_intern_string(ctx->cfg->gb, keyref);
	/* An executed child has its channels from its parent; see the spawn. */
	if (ctx->cfg->tool_exec)
		return 0;
	fdn = atoi(fd);
	ctln = ctl ? atoi(ctl) : -1;
	fyai_error_check(ctx, fdn > 2 && exec && fcntl(fdn, F_GETFD) >= 0, err,
			 "the credential transport channel is not open");
	ctx->transport->client = fyai_tclient_open(fyai_ctx_loop(ctx), fyai_ctx_diag(ctx),
						   fdn, exec ? strtoull(exec, NULL, 10) : 0);
	fyai_error_check(ctx, ctx->transport->client, err,
			 "cannot open the credential transport client");
	if (ctln > 2 && fcntl(ctln, F_GETFD) >= 0) {
		ctx->transport->ctl = ctln;
		(void)fyai_event_add_fd(fyai_ctx_loop(ctx), ctln, FYAIEV_READ,
					ctl_drain, ctx->transport, &ctx->transport->src);
	}
	ctx->transport->exec = exec ? strtoull(exec, NULL, 10) : 0;
	/* The bootstrap stated the profiles of this configuration. */
	n = fyai_transport_allow_for(ctx->cfg, names, allow);
	for (i = 0; i < n; i++)
		names_add(ctx->transport, allow[i].profile);
	ctx->transport->pid = pid ? (pid_t)atol(pid) : 0;
	if (owner && (pid_t)atol(owner) == getpid())
		ctx->transport->role = FYAI_TRANSPORT_OWNER;
	else if (owner && !strcmp(owner, "0"))
		ctx->transport->role = FYAI_TRANSPORT_SUPERVISOR;
	else
		ctx->transport->role = FYAI_TRANSPORT_SECONDARY;
	return 0;
err:
	return -1;
}

int fyai_transport_preflight(struct fyai_transport_state *tp)
{
	struct fyai_cfg *cfg = tp->cfg;
	struct fyai_transport_grant grant = { 0 };
	const char *why = NULL;
	int rc;

	/* A run that has the transport has nothing left to check. */
	if (tp->client)
		return 0;
	rc = fyai_credential_isolation_available(cfg, FYAI_TL_B);
	if (rc)
		return -1;
	if (transport_wants_chatgpt(cfg)) {
		rc = fyai_auth_chatgpt_eligible(cfg, &why);
		fyai_cfg_error_check(cfg, !rc, err, "credential isolation: %s", why);
	} else {
		fyai_cfg_error_check(cfg, cfg->no_auth || !fy_str_empty(cfg->api_key) ||
				     fyai_api_local(cfg->api_mode), err,
				     "credential isolation: no API key; it needs a key, "
				     "a login, or a provider that takes none");
	}
	rc = fyai_transport_profiles_add(&grant, cfg, &why);
	fyai_transport_grant_clear(&grant);
	fyai_cfg_error_check(cfg, !rc, err, "credential isolation: %s", why);
	return 0;
err:
	return -1;
}

int fyai_transport_config_changed(struct fyai_transport_state *tp, const char **why)
{
	enum fyai_transport_level level;
	bool want;

	if (fyai_transport_level_parse(fyai_config_transport_isolation(tp->cfg),
				       &level))
		return 0;
	want = level != FYAI_TL_NONE;
	if (want == (tp->client != NULL))
		return 0;
	if (getenv(FYAI_TRANSPORT_FORCED_ENV)) {
		*why = "$FYAI_TRANSPORT_ISOLATION sets the level of this run";
		return -1;
	}
	/*
	 * A live transport stays until fyai starts again: it holds the key. A
	 * restart inside a view cannot start one.
	 */
	return want && !tp->cfg->view.project ? 1 : 0;
}

void fyai_transport_env_unchannel(void)
{
	static const char *const names[] = {
		FYAI_TRANSPORT_FD_ENV, FYAI_TRANSPORT_CTL_ENV,
		FYAI_TRANSPORT_EXEC_ENV, FYAI_TRANSPORT_PID_ENV,
		FYAI_TRANSPORT_OWNER_ENV,
	};
	size_t i;

	for (i = 0; i < sizeof(names) / sizeof(names[0]); i++)
		unsetenv(names[i]);
}

void fyai_transport_detach(struct fyai_transport_state *tp)
{
	if (!tp->client)
		return;
	/*
	 * A reload executes this program again. The next image takes over the
	 * channels and the transport, whatever the configuration says now: the
	 * transport can hold the only copy of the key. Drop the client and the
	 * drain source, and leave the descriptors and the process alone.
	 */
	if (tp->cfg->reload_branch) {
		(void)fyai_tclient_release(tp->client);
		tp->client = NULL;
		if (tp->src) {
			fyai_event_source_remove(tp->src);
			tp->src = NULL;
		}
		tp->pid = 0;
		tp->role = FYAI_TRANSPORT_NONE;
		return;
	}
	fyai_tclient_close(tp->client);
	tp->client = NULL;
	if (tp->src) {
		fyai_event_source_remove(tp->src);
		tp->src = NULL;
	}
	if (tp->ctl >= 0) {
		if (tp->role == FYAI_TRANSPORT_OWNER) {
			(void)fyai_ctl_send(tp->ctl,
				fy_mapping("op", "shutdown", "seq", 0LL),
				-1, MSG_DONTWAIT);
		}
		close(tp->ctl);
		tp->ctl = -1;
	}
	/* Only the process that started the transport reaps it. */
	if (tp->role == FYAI_TRANSPORT_OWNER &&
	    tp->pid > 0) {
		kill(tp->pid, SIGTERM);
		waitpid(tp->pid, NULL, 0);
	}
	tp->pid = 0;
	tp->role = FYAI_TRANSPORT_NONE;
}

int fyai_transport_worker_attach(int sync_fd, int agent_fd, int ctl_fd)
{
	uint64_t exec_id;
	char value[32];
	const char *old;
	int old_fd;
	ssize_t len;

	len = read(sync_fd, &exec_id, sizeof(exec_id));
	if (len != sizeof(exec_id))
		return -1;
	/*
	 * The channels of the parent are closed, but not a number that the
	 * caller has just filled with a channel of this worker: the fixed
	 * slots replaced the inherited descriptors there.
	 */
	old = getenv(FYAI_TRANSPORT_FD_ENV);
	old_fd = old ? atoi(old) : -1;
	if (old_fd > STDERR_FILENO && old_fd != agent_fd && old_fd != ctl_fd &&
	    old_fd != sync_fd)
		close(old_fd);
	old = getenv(FYAI_TRANSPORT_CTL_ENV);
	old_fd = old ? atoi(old) : -1;
	if (old_fd > STDERR_FILENO && old_fd != agent_fd && old_fd != ctl_fd &&
	    old_fd != sync_fd)
		close(old_fd);
	snprintf(value, sizeof(value), "%d", agent_fd);
	if (setenv(FYAI_TRANSPORT_FD_ENV, value, 1))
		return -1;
	snprintf(value, sizeof(value), "%d", ctl_fd);
	if (setenv(FYAI_TRANSPORT_CTL_ENV, value, 1))
		return -1;
	snprintf(value, sizeof(value), "%llu", (unsigned long long)exec_id);
	return setenv(FYAI_TRANSPORT_EXEC_ENV, value, 1);
}

int fyai_transport_worker_admit(struct fyai_transport_state *tp, pid_t pid,
				      int agent_fd, int ctl_fd, int sync_fd)
{
	uint64_t exec_id;
	int pidfd = -1, rc;
	ssize_t len;

	pidfd = fyai_pidfd_open(pid);
	rc = fyai_transport_admit_child(tp, pid, pidfd, agent_fd, ctl_fd,
					&exec_id);
	if (pidfd >= 0)
		close(pidfd);
	if (rc)
		return -1;
	len = write(sync_fd, &exec_id, sizeof(exec_id));
	fyai_transport_error_check(tp, len == sizeof(exec_id), err,
				   "could not start worker transport: %s",
				   strerror(errno));
	return 0;
err:
	return -1;
}

void fyai_transport_state_init(struct fyai_transport_state *state,
			       struct fyai_loop *loop, struct fyai_cred *cred,
			       struct fyai_cfg *cfg, struct fyai_diag *diag)
{
	memset(state, 0, sizeof(*state));
	state->loop = loop;
	state->cred = cred;
	state->cfg = cfg;
	state->diag = diag;
	state->ctl = -1;
	state->envfd = -1;
}
