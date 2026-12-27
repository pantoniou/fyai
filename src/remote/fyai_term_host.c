/* SPDX-License-Identifier: MIT */
/*
 * Terminal hosts: the terminal managers that show panes of fyai
 * (fyai_term_host.h).
 *
 *   rex   rex run --split=right|below --focus=false --cwd DIR --label L
 *             --json [-b ANCHOR] -- CMD...      the block id in its JSON
 *         rex block close|focus ID, rex block ls --json
 *   tmux  tmux split-window -h|-v [-d] -P -F '#{pane_id}' [-t ANCHOR]
 *             [-c DIR] CMD...                  the pane id on its output
 *         tmux kill-pane|select-pane -t ID, tmux list-panes -a -F ...
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "fyai.h"
#include "fyai_buf.h"
#include "fyai_event.h"
#include "fyai_host.h"
#include "fyai_term_host.h"
#include "utils.h"

/* How long a command of the host may take, in ms. */
#define TERM_HOST_TIMEOUT_MS	5000
/* The most words of a command that opens a pane, its program included. */
#define TERM_HOST_ARGS		48

static const char *const term_host_names[] = {
	[FYAI_TERM_HOST_NONE] = "none",
	[FYAI_TERM_HOST_TILES] = "tiles",
	[FYAI_TERM_HOST_REX] = "rex",
	[FYAI_TERM_HOST_TMUX] = "tmux",
};

const char *fyai_term_host_name(enum fyai_term_host host)
{
	return (size_t)host < ARRAY_SIZE(term_host_names) ?
	       term_host_names[host] : "?";
}

int fyai_term_host_parse(const char *name, enum fyai_term_host *hostp)
{
	size_t i;

	for (i = 0; name && i < ARRAY_SIZE(term_host_names); i++)
		if (!strcmp(name, term_host_names[i])) {
			*hostp = (enum fyai_term_host)i;
			return 0;
		}
	return -1;
}

int fyai_term_host_run(const char *const *argv, char **outp)
{
	struct fyai_buf out = { 0 };
	int fds[2], null, status = 0;
	fyai_event_ms_t end = fyai_event_now_ms() + TERM_HOST_TIMEOUT_MS, now;
	struct pollfd pfd;
	char chunk[4096];
	sigset_t none;
	ssize_t n;
	pid_t pid;
	int rc;

	if (outp)
		*outp = NULL;
	if (fyai_host_pipe(fds))
		return -1;
	pid = fork();
	if (pid < 0) {
		close(fds[0]);
		close(fds[1]);
		return -1;
	}
	if (!pid) {
		/* The host and what it starts, such as a server of tmux and its
		 * panes, take the signals: fyai blocks them for its loop. */
		sigemptyset(&none);
		(void)sigprocmask(SIG_SETMASK, &none, NULL);
		(void)signal(SIGPIPE, SIG_DFL);
		(void)signal(SIGQUIT, SIG_DFL);
		(void)signal(SIGINT, SIG_DFL);
		null = open("/dev/null", O_RDWR);
		if (null >= 0) {
			(void)dup2(null, STDIN_FILENO);
			(void)dup2(null, STDERR_FILENO);
		}
		(void)dup2(fds[1], STDOUT_FILENO);
		execvp(argv[0], (char *const *)argv);
		_exit(127);
	}
	close(fds[1]);
	pfd.fd = fds[0];
	pfd.events = POLLIN;
	for (;;) {
		now = fyai_event_now_ms();
		rc = poll(&pfd, 1, (int)(end > now ? end - now : 0));
		if (rc < 0 && errno == EINTR)
			continue;
		if (rc <= 0)
			break;
		n = read(fds[0], chunk, sizeof(chunk));
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			break;
		if (fyai_buf_append_data(&out, chunk, (size_t)n))
			break;
	}
	close(fds[0]);
	if (fyai_event_now_ms() >= end)
		(void)kill(pid, SIGKILL);
	while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
		;
	if (outp && out.data)
		*outp = out.data;
	else
		free(out.data);
	return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

static char *term_first_line(char *out);

/* Return true when the block @id is among the live blocks of Rex. */
static bool term_rex_owns(const char *id)
{
	struct fy_generic_builder *gb;
	fy_generic ids, item;
	bool found = false;

	gb = fy_generic_builder_create(NULL);
	if (!gb)
		return false;
	if (!fyai_term_host_alive(FYAI_TERM_HOST_REX, gb, &ids))
		fy_foreach(item, ids)
			found = found || !strcmp(fy_castp(&item, ""), id);
	fy_generic_builder_destroy(gb);
	return found;
}

/* Return true when the tmux pane @pane has our terminal as its tty. */
static bool term_tmux_owns(const char *pane)
{
	char *const argv[] = { "tmux", "display-message", "-p", "-t",
			       (char *)pane, "#{pane_tty}", NULL };
	const char *mine = ttyname(STDIN_FILENO);
	char *out = NULL;
	bool same;

	if (!mine || fyai_term_host_run((const char *const *)argv, &out)) {
		free(out);
		return false;
	}
	same = out && !strcmp(term_first_line(out), mine);
	free(out);
	return same;
}

enum fyai_term_host fyai_term_host_detect(void)
{
	static const char *const rex[] = { "rex", "version", NULL };
	static const char *const tmux[] = { "tmux", "-V", NULL };
	const char *block, *pane;

	/*
	 * An inherited variable can name a host that this terminal is not in,
	 * for example a gnome-terminal that started inside a Rex block. Take a
	 * host only when it owns this terminal.
	 */
	block = getenv("REX_BLOCK");
	if (block && *block && !fyai_term_host_run(rex, NULL) &&
	    term_rex_owns(block))
		return FYAI_TERM_HOST_REX;
	pane = getenv("TMUX_PANE");
	if (!fy_str_empty(getenv("TMUX")) && pane && *pane &&
	    !fyai_term_host_run(tmux, NULL) && term_tmux_owns(pane))
		return FYAI_TERM_HOST_TMUX;
	return FYAI_TERM_HOST_NONE;
}

/*
 * The first string of @v under one of the keys that name a block, as a
 * generic (a short string lives in the generic itself), or fy_invalid.
 */
static fy_generic term_rex_id(fy_generic v)
{
	/* `rex run --json` gives {anchor_id, block_ids: [ID], split_ids, ...}. */
	static const char *const keys[] = { "block_ids", "block_id" };
	fy_generic item, id;
	size_t i;

	if (fy_is_string(v))
		return *fy_castp(&v, "") ? v : fy_invalid;
	if (fy_is_sequence(v)) {
		fy_foreach(item, v)
			if (fy_is_valid(id = term_rex_id(item)))
				return id;
		return fy_invalid;
	}
	if (!fy_is_mapping(v))
		return fy_invalid;
	for (i = 0; i < ARRAY_SIZE(keys); i++) {
		item = fy_get(v, keys[i], fy_invalid);
		if (fy_is_valid(item) && fy_is_valid(id = term_rex_id(item)))
			return id;
	}
	return fy_invalid;
}

/* Collect into @ids every string under a `block_id` key of @v, as `rex block
 * ls --json` gives them: {blocks: [{block_id, label, ...}]}. */
static fy_generic term_rex_ids(struct fy_generic_builder *gb, fy_generic v,
			       fy_generic ids)
{
	fy_generic item, key;

	if (fy_is_sequence(v)) {
		fy_foreach(item, v)
			ids = term_rex_ids(gb, item, ids);
	} else if (fy_is_mapping(v)) {
		fy_foreach(key, v) {
			item = fy_get(v, fy_castp(&key, ""), fy_invalid);
			if (fy_equal(key, "block_id") && fy_is_string(item))
				ids = fy_append(gb, ids, item);
			else
				ids = term_rex_ids(gb, item, ids);
		}
	}
	return ids;
}

/* The first line of @out without blanks at its ends, in place. */
static char *term_first_line(char *out)
{
	char *s = out, *e;

	while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r')
		s++;
	e = s + strcspn(s, "\r\n");
	while (e > s && (e[-1] == ' ' || e[-1] == '\t'))
		e--;
	*e = '\0';
	return s;
}

int fyai_term_host_open(enum fyai_term_host host, const char *const *argv,
			const char *label, const char *cwd, const char *anchor,
			bool below, bool focus, char **idp)
{
	struct fy_generic_builder *gb;
	const char *words[TERM_HOST_ARGS + 24];
	const char *title[8];
	char *out = NULL, *id = NULL;
	fy_generic v;
	size_t i;
	int n = 0;

	*idp = NULL;
	if (host == FYAI_TERM_HOST_REX) {
		if (!anchor)
			anchor = getenv("REX_BLOCK");
		words[n++] = "rex";
		words[n++] = "run";
		words[n++] = below ? "--split=below" : "--split=right";
		words[n++] = focus ? "--focus=true" : "--focus=false";
		if (cwd) {
			words[n++] = "--cwd";
			words[n++] = cwd;
		}
		if (label) {
			words[n++] = "--label";
			words[n++] = label;
		}
		words[n++] = "--json";
		if (anchor && *anchor) {
			words[n++] = "-b";
			words[n++] = anchor;
		}
		words[n++] = "--";
	} else if (host == FYAI_TERM_HOST_TMUX) {
		if (!anchor)
			anchor = getenv("TMUX_PANE");
		words[n++] = "tmux";
		words[n++] = "split-window";
		words[n++] = below ? "-v" : "-h";
		if (!focus)
			words[n++] = "-d";
		words[n++] = "-P";
		words[n++] = "-F";
		words[n++] = "#{pane_id}";
		if (anchor && *anchor) {
			words[n++] = "-t";
			words[n++] = anchor;
		}
		if (cwd) {
			words[n++] = "-c";
			words[n++] = cwd;
		}
	} else
		return -1;
	for (i = 0; argv[i]; i++) {
		if (i >= TERM_HOST_ARGS)
			return -1;
		words[n++] = argv[i];
	}
	words[n] = NULL;
	if (fyai_term_host_run(words, &out))
		goto err;
	if (host == FYAI_TERM_HOST_REX) {
		gb = fy_generic_builder_create(NULL);
		if (!gb)
			goto err;
		v = out ? term_rex_id(fyut_parse_json_string(gb, out)) : fy_invalid;
		if (fy_is_valid(v))
			id = strdup(fy_castp(&v, ""));
		fy_generic_builder_destroy(gb);
	} else if (out && *term_first_line(out))
		id = strdup(term_first_line(out));
	free(out);
	if (!id)
		return -1;
	/* tmux has no label at the split: the title of the pane holds it. */
	if (host == FYAI_TERM_HOST_TMUX && label) {
		n = 0;
		title[n++] = "tmux";
		title[n++] = "select-pane";
		title[n++] = "-t";
		title[n++] = id;
		title[n++] = "-T";
		title[n++] = label;
		title[n] = NULL;
		(void)fyai_term_host_run(title, NULL);
	}
	*idp = id;
	return 0;
err:
	free(out);
	return -1;
}

int fyai_term_host_close(enum fyai_term_host host, const char *id)
{
	const char *rex[] = { "rex", "block", "close", id, NULL };
	const char *tmux[] = { "tmux", "kill-pane", "-t", id, NULL };

	if (host == FYAI_TERM_HOST_REX)
		return fyai_term_host_run(rex, NULL) ? -1 : 0;
	if (host == FYAI_TERM_HOST_TMUX)
		return fyai_term_host_run(tmux, NULL) ? -1 : 0;
	return -1;
}

int fyai_term_host_focus(enum fyai_term_host host, const char *id)
{
	const char *rex[] = { "rex", "block", "focus", id, NULL };
	const char *tmux[] = { "tmux", "select-pane", "-t", id, NULL };

	if (host == FYAI_TERM_HOST_REX)
		return fyai_term_host_run(rex, NULL) ? -1 : 0;
	if (host == FYAI_TERM_HOST_TMUX)
		return fyai_term_host_run(tmux, NULL) ? -1 : 0;
	return -1;
}

int fyai_term_host_alive(enum fyai_term_host host, struct fy_generic_builder *gb,
			 fy_generic *idsp)
{
	static const char *const rex[] = { "rex", "block", "ls", "--json", NULL };
	static const char *const tmux[] = { "tmux", "list-panes", "-a", "-F",
					    "#{pane_id}", NULL };
	fy_generic ids = fy_seq_empty;
	char *out = NULL, *line, *save = NULL;

	*idsp = fy_seq_empty;
	if (host == FYAI_TERM_HOST_REX) {
		if (fyai_term_host_run(rex, &out))
			goto err;
		if (out)
			ids = term_rex_ids(gb, fyut_parse_json_string(gb, out), ids);
	} else if (host == FYAI_TERM_HOST_TMUX) {
		if (fyai_term_host_run(tmux, &out))
			goto err;
		for (line = out ? strtok_r(out, "\r\n", &save) : NULL; line;
		     line = strtok_r(NULL, "\r\n", &save))
			if (*line)
				ids = fy_append(gb, ids, fy_value(gb, line));
	} else
		return -1;
	free(out);
	*idsp = ids;
	return fy_is_valid(ids) ? 0 : -1;
err:
	free(out);
	return -1;
}
