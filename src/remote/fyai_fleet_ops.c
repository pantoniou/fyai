/* SPDX-License-Identifier: MIT */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "fyai.h"
#include "fyai_arena.h"
#include "fyai_branch.h"
#include "fyai_buf.h"
#include "fyai_fleet.h"
#include "fyai_fleet_ops.h"
#include "fyai_fleet_watch.h"
#include "fyai_host.h"
#include "fyai_pending.h"
#include "fyai_remote.h"
#include "fyai_storage.h"
#include "fyai_tools.h"
#include "utils.h"

#define FYAI_MODULE FYAIEM_REMOTE

/* Default directory globs skipped during fleet scan when config omits them. */
static const char *const fleet_exclude_default[] = {
	"node_modules", "build*", ".cache",
};

/* Maximum argv length for delegated `fleet` subprocesses (including NULL). */
#define FLEET_CHILD_ARGS	16

/* True if this process has an open arena (reads must delegate to a child). */
static bool fleet_arena_open(struct fyai_ctx *ctx)
{
	return ctx->arena->durable_allocator != NULL;
}

/*
 * Delegate `fleet SUB --output json REST...` to an arena-free child process
 * and parse its JSON sequence output into *@rowsp. @words is {SUB, REST...,
 * NULL}. Places `--output json` before REST so trailing positional args work.
 */
static int fleet_child(struct fyai_ctx *ctx, struct fy_generic_builder *gb,
		       const char *const *words, fy_generic *rowsp)
{
	struct fyai_buf out = { 0 }, err = { 0 };
	int fds[2][2] = { { -1, -1 }, { -1, -1 } }, null = -1, status = 0, i, rc = -1;
	const char *argv[FLEET_CHILD_ARGS];
	struct pollfd pfd[2];
	char self[PATH_MAX], chunk[4096];
	const char *cause;
	size_t argc = 0;
	ssize_t n;
	pid_t pid = -1;

	n = fyai_host_executable(self, sizeof(self));
	fyai_error_check(ctx, n > 0 && (size_t)n < sizeof(self), out,
			 "fleet: cannot find this program");
	self[n] = '\0';
	argv[argc++] = self;
	argv[argc++] = "fleet";
	argv[argc++] = *words++;
	argv[argc++] = "--output";
	argv[argc++] = "json";
	for (; *words && argc < FLEET_CHILD_ARGS - 1; words++)
		argv[argc++] = *words;
	argv[argc] = NULL;
	null = open("/dev/null", O_RDONLY | O_CLOEXEC);
	rc = null < 0 || fyai_host_pipe(fds[0]) || fyai_host_pipe(fds[1]);
	fyai_error_check(ctx, !rc, out, "fleet: cannot make the pipes of the scan: %s",
			 strerror(errno));
	rc = -1;
	pid = fork();
	fyai_error_check(ctx, pid >= 0, out, "fleet: cannot fork the scan: %s",
			 strerror(errno));
	if (!pid) {
		if (dup2(null, STDIN_FILENO) < 0 || dup2(fds[0][1], STDOUT_FILENO) < 0 ||
		    dup2(fds[1][1], STDERR_FILENO) < 0)
			_exit(126);
		fyai_close_fds_from(STDERR_FILENO + 1);
		fyai_loop_restore_signal_mask(ctx->loop);
		signal(SIGPIPE, SIG_DFL);
		execv(self, (char *const *)argv);
		_exit(127);
	}
	fyai_diag_tracef(fyai_ctx_diag(ctx),
			 "spawn", "fleet %s, pid %ld", argv[2], (long)pid);
	for (i = 0; i < 2; i++) {
		close(fds[i][1]);
		fds[i][1] = -1;
		pfd[i].fd = fds[i][0];
		pfd[i].events = POLLIN;
	}
	while (pfd[0].fd >= 0 || pfd[1].fd >= 0) {
		if (poll(pfd, 2, -1) < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		for (i = 0; i < 2; i++) {
			if (pfd[i].fd < 0 || !pfd[i].revents)
				continue;
			n = read(pfd[i].fd, chunk, sizeof(chunk));
			if (n < 0 && errno == EINTR)
				continue;
			if (n <= 0 || fyai_buf_append_data(i ? &err : &out, chunk,
							   (size_t)n))
				pfd[i].fd = -1;
		}
	}
	while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
		;
	pid = -1;
	if (fyai_buf_append_data(&out, "", 1) || fyai_buf_append_data(&err, "", 1))
		goto out;
	/* Strip duplicate module prefix from child stderr before reporting. */
	while (err.len > 1 && (err.data[err.len - 2] == '\n' || err.data[err.len - 2] == ' '))
		err.data[--err.len - 1] = '\0';
	cause = err.data;
	if (!strncmp(cause, "remote: ", strlen("remote: ")))
		cause += strlen("remote: ");
	fyai_error_check(ctx, WIFEXITED(status) && !WEXITSTATUS(status), out,
			 "%s", *cause ? cause : fy_sprintfa("fleet: the scan %s %d",
				WIFEXITED(status) ? "exited with status" :
				"ended by signal", WIFEXITED(status) ?
				WEXITSTATUS(status) : WTERMSIG(status)));
	*rowsp = fyut_parse_json_string(gb, out.data);
	fyai_error_check(ctx, fy_is_sequence(*rowsp), out,
			 "fleet: the scan gave no rows");
	rc = 0;
out:
	if (pid > 0)
		while (waitpid(pid, NULL, 0) < 0 && errno == EINTR)
			;
	for (i = 0; i < 2; i++) {
		if (fds[i][0] >= 0)
			close(fds[i][0]);
		if (fds[i][1] >= 0)
			close(fds[i][1]);
	}
	if (null >= 0)
		close(null);
	fyai_buf_free(&out);
	fyai_buf_free(&err);
	return rc;
}

struct fleet_walk {
	struct fy_generic_builder *gb;
	const char *root;
	size_t turns;
	/* Collected {project, sessions, live} entries per project. */
	fy_generic projects;
};

static int fleet_found(const char *dir, void *data)
{
	struct fleet_walk *w = data;
	struct fy_generic_builder *gb = w->gb;
	const char *rel = strcmp(dir, w->root) ? dir + strlen(w->root) + 1 : ".";
	fy_generic rows, live;

	/* Unreadable arenas still appear with an empty stored session list. */
	if (fyai_peek_sessions(fy_sprintfa("%s/.fyai/arena", dir), gb, NULL,
			       w->turns, &rows))
		rows = fy_seq_empty;
	live = fyai_remote_project_sessions(dir, gb);
	w->projects = fy_append(gb, w->projects, fy_mapping(gb,
		"project", fy_value(gb, rel), "sessions", rows, "live", live));
	return fy_is_valid(w->projects) ? 0 : -1;
}

/*
 * Scan the fleet tree rooted at cwd into @w using root `fleet/scan` config.
 */
static int fleet_collect(struct fyai_ctx *ctx, struct fy_generic_builder *gb,
			 size_t turns, struct fleet_walk *w)
{
	fy_generic config = fy_invalid, scan, exclude;
	char *cwd, *root = NULL;
	size_t i;
	int rc = -1;

	w->gb = gb;
	w->turns = turns;
	w->projects = fy_seq_empty;
	cwd = getcwd(NULL, 0);
	fyai_error_check(ctx, cwd, out, "fleet: cannot read the current directory");
	root = fyai_fleet_root_of(cwd);
	fyai_error_check(ctx, root, out, "fleet: no project holds '%s'", cwd);
	/* Fall back to defaults if root config is unreadable. */
	if (fyai_peek_arena_config(fy_sprintfa("%s/.fyai/arena", root), NULL, NULL,
				   gb, &config, NULL, NULL, NULL))
		config = fy_invalid;
	scan = fy_get(fy_get(config, "fleet", fy_invalid), "scan", fy_invalid);
	exclude = fy_get(scan, "exclude", fy_invalid);
	if (!fy_is_sequence(exclude)) {
		exclude = fy_seq_empty;
		for (i = 0; i < ARRAY_SIZE(fleet_exclude_default); i++)
			exclude = fy_append(gb, exclude,
					    fy_value(gb, fleet_exclude_default[i]));
	}
	w->root = root;
	rc = fyai_fleet_scan(root, (int)fy_get(scan, "depth",
					       (long long)DEFAULT_FLEET_SCAN_DEPTH),
			     exclude, fleet_found, w);
	fyai_error_check(ctx, rc >= 0, out, "fleet: cannot scan the root '%s'", root);
	fyai_error_check(ctx, !rc, out, "fleet: cannot keep the projects of the root");
out:
	free(root);
	free(cwd);
	w->root = NULL;
	return rc ? -1 : 0;
}

/* Find the entry in @rows with matching @branch, or return fy_invalid. */
static fy_generic fleet_row_of(fy_generic rows, fy_generic branch)
{
	fy_generic row;

	fy_foreach(row, rows)
		if (fy_equal(fy_get(row, "branch", fy_invalid), branch))
			return row;
	return fy_invalid;
}

/*
 * Build a list row for one session in @name: prefer live server state if
 * present, else derive "stored", "running" (live lock owner), or "lost" (dead
 * lock owner with pending work).
 */
static fy_generic fleet_list_row(struct fy_generic_builder *gb, fy_generic name,
				 fy_generic row, fy_generic live)
{
	fy_generic owner = fy_get(row, "owner", fy_invalid), out;
	fy_generic lineage = fy_get(row, "fleet", fy_invalid);
	fy_generic task = fy_get(lineage, "task", fy_invalid);
	fy_generic parent = fy_get(lineage, "parent", fy_invalid);
	fy_generic title = fy_get(row, "description", fy_invalid);
	const char *state;

	if (fy_is_valid(live)) {
		out = fy_mapping(gb, "project", name, "branch", fy_get(row, "branch", ""),
				 "state", fyai_remote_live_state(live),
				 "attached", fy_get(live, "attached", false),
				 "pid", fy_get(live, "pid", 0LL));
		if (fy_is_mapping(fy_get(live, "question", fy_invalid)))
			out = fy_assoc(gb, out, "question",
				       fy_get(live, "question", fy_invalid));
		if (fy_is_int(fy_get(live, "generation", fy_invalid)))
			out = fy_assoc(gb, out, "generation",
				       fy_get(live, "generation", 0LL));
	} else {
		state = !fy_is_valid(owner) ? "stored" :
			fyai_pending_owner_alive(owner) ? "running" : "lost";
		out = fy_mapping(gb, "project", name, "branch", fy_get(row, "branch", ""),
				 "state", state, "attached", false);
		if (!strcmp(state, "running"))
			out = fy_assoc(gb, out, "pid", fy_get(owner, "pid", 0LL));
	}
	if (fy_is_string(title) && !fy_empty(title))
		out = fy_assoc(gb, out, "title", title);
	if (fy_is_int(task))
		out = fy_assoc(gb, out, "task", task);
	if (fy_is_string(fy_get(parent, "branch", fy_invalid)))
		out = fy_assoc(gb, out, "parent", fy_stringf(gb, "%s:%s",
			fy_get(parent, "project", "."), fy_get(parent, "branch", "")));
	return out;
}

int fyai_fleet_rows_list(struct fyai_ctx *ctx, struct fy_generic_builder *gb,
			 fy_generic *rowsp)
{
	static const char *const words[] = { "list", NULL };
	struct fleet_walk w;
	fy_generic project, name, row, live, out = fy_seq_empty;

	if (fleet_arena_open(ctx))
		return fleet_child(ctx, gb, words, rowsp);
	if (fleet_collect(ctx, gb, 0, &w))
		return -1;
	fy_foreach(project, w.projects) {
		name = fy_get(project, "project", fy_invalid);
		fy_foreach(row, fy_get(project, "sessions", fy_seq_empty))
			out = fy_append(gb, out, fleet_list_row(gb, name, row,
				fleet_row_of(fy_get(project, "live", fy_seq_empty),
					     fy_get(row, "branch", fy_invalid))));
		/* Include live sessions that have not published a turn yet. */
		fy_foreach(live, fy_get(project, "live", fy_seq_empty)) {
			if (fy_is_valid(fleet_row_of(fy_get(project, "sessions",
							    fy_seq_empty),
						     fy_get(live, "branch", fy_invalid))))
				continue;
			out = fy_append(gb, out, fleet_list_row(gb, name,
				fy_mapping(gb, "branch", fy_get(live, "branch", "")),
				live));
		}
	}
	*rowsp = out;
	return fy_is_valid(out) ? 0 : -1;
}

fy_generic fyai_fleet_rows_in(struct fy_generic_builder *gb, fy_generic rows,
			      const char *project)
{
	fy_generic row, out = fy_seq_empty;
	const char *name;
	size_t len;

	if (!project || !*project)
		return rows;
	len = strlen(project);
	while (len > 1 && project[len - 1] == '/')
		len--;
	/* "." matches the entire fleet. */
	if (len == 1 && project[0] == '.')
		return rows;
	fy_foreach(row, rows) {
		name = fy_get(row, "project", ".");
		if (!strncmp(name, project, len) &&
		    (!name[len] || name[len] == '/'))
			out = fy_append(gb, out, row);
	}
	return out;
}

int fyai_fleet_rows_scan(struct fyai_ctx *ctx, struct fy_generic_builder *gb,
			 fy_generic *rowsp)
{
	static const char *const words[] = { "scan", NULL };
	struct fleet_walk w;
	fy_generic project, out = fy_seq_empty;

	if (fleet_arena_open(ctx))
		return fleet_child(ctx, gb, words, rowsp);
	if (fleet_collect(ctx, gb, 0, &w))
		return -1;
	fy_foreach(project, w.projects)
		out = fy_append(gb, out, fy_mapping(gb,
			"project", fy_get(project, "project", fy_invalid),
			"sessions", (long long)fy_len(fy_get(project, "sessions",
							   fy_seq_empty)),
			"live", (long long)fy_len(fy_get(project, "live",
						       fy_seq_empty))));
	*rowsp = out;
	return fy_is_valid(out) ? 0 : -1;
}

/* Flatten task maps from root session @rows into task row mappings. */
static fy_generic fleet_task_rows(struct fy_generic_builder *gb, fy_generic rows)
{
	fy_generic row, key, task, out = fy_seq_empty;

	fy_foreach(row, rows)
		fy_foreach_key_value(key, task, fy_get(row, "tasks", fy_map_empty))
			out = fy_append(gb, out, fy_mapping(gb,
				"id", strtoll(fy_castp(&key, "0"), NULL, 10),
				"session", fy_get(row, "branch", ""),
				"name", fy_stringf(gb, "%s:%s",
						   fy_get(task, "project", "."),
						   fy_get(task, "branch", "")),
				"state", fy_get(task, "state", "open"),
				"text", fy_get(task, "text", "")));
	return out;
}

int fyai_fleet_rows_tasks(struct fyai_ctx *ctx, struct fy_generic_builder *gb,
			  fy_generic *rowsp)
{
	static const char *const words[] = { "tasks", NULL };
	fy_generic rows;
	char *cwd, *root = NULL;
	int rc = -1;

	if (fleet_arena_open(ctx))
		return fleet_child(ctx, gb, words, rowsp);
	cwd = getcwd(NULL, 0);
	fyai_error_check(ctx, cwd, out, "fleet: cannot read the current directory");
	root = fyai_fleet_root_of(cwd);
	fyai_error_check(ctx, root, out, "fleet: no project holds '%s'", cwd);
	rc = fyai_peek_sessions(fy_sprintfa("%s/.fyai/arena", root), gb, NULL, 0, &rows);
	fyai_error_check(ctx, !rc, out, "fleet: cannot read the root '%s'", root);
	*rowsp = fleet_task_rows(gb, rows);
	rc = fy_is_valid(*rowsp) ? 0 : -1;
out:
	free(root);
	free(cwd);
	return rc;
}

/* Search limits: max whitespace-separated terms and snippet context radius. */
#define FLEET_QUERY_WORDS	8
#define FLEET_SNIPPET		80

struct fleet_query {
	char *words[FLEET_QUERY_WORDS];
	size_t count;
	char *buf;
};

static void fleet_query_free(struct fleet_query *q)
{
	free(q->buf);
	memset(q, 0, sizeof(*q));
}

static int fleet_query_parse(struct fleet_query *q, const char *query)
{
	char *p, *save = NULL, *word;

	memset(q, 0, sizeof(*q));
	q->buf = strdup(query);
	if (!q->buf)
		return -1;
	for (p = q->buf; *p; p++)
		*p = (char)tolower((unsigned char)*p);
	for (word = strtok_r(q->buf, " \t\n", &save); word && q->count < FLEET_QUERY_WORDS;
	     word = strtok_r(NULL, " \t\n", &save))
		q->words[q->count++] = word;
	return q->count ? 0 : -1;
}

/* Collect searchable {where, text} pairs for a session. */
static fy_generic fleet_search_fields(struct fy_generic_builder *gb, fy_generic project,
				      fy_generic row)
{
	fy_generic fields, item;

	fields = fy_sequence(gb,
		fy_mapping(gb, "where", "project", "text", project),
		fy_mapping(gb, "where", "branch", "text", fy_get(row, "branch", "")),
		fy_mapping(gb, "where", "description", "text",
			   fy_get(row, "description", "")));
	fy_foreach(item, fy_get(row, "texts", fy_seq_empty))
		fields = fy_append(gb, fields, fy_mapping(gb,
			"where", fy_get(item, "role", "message"),
			"text", fy_get(item, "text", "")));
	return fields;
}

/*
 * True if every term in @q matches at least one entry in @fields. Sets *@hitp
 * and *@wherep from the latest field matching q->words[0].
 */
static bool fleet_search_match(struct fy_generic_builder *gb,
			       const struct fleet_query *q, fy_generic fields,
			       fy_generic *hitp, fy_generic *wherep)
{
	fy_generic field, text;
	const char *s, *at;
	size_t i, start, len;
	bool found;

	for (i = 0; i < q->count; i++) {
		found = false;
		fy_foreach(field, fields) {
			text = fy_get(field, "text", fy_invalid);
			s = fy_castp(&text, "");
			at = strcasestr(s, q->words[i]);
			if (!at)
				continue;
			found = true;
			/* Overwrite so the newest matching field wins. */
			if (!i) {
				start = (size_t)(at - s) > FLEET_SNIPPET ?
					(size_t)(at - s) - FLEET_SNIPPET : 0;
				len = strlen(s + start);
				if (len > 2 * FLEET_SNIPPET + strlen(q->words[0]))
					len = 2 * FLEET_SNIPPET + strlen(q->words[0]);
				*hitp = fy_stringf(gb, "%s%.*s%s", start ? "..." : "",
						   (int)len, s + start,
						   s[start + len] ? "..." : "");
				*wherep = fy_get(field, "where", fy_invalid);
			}
		}
		if (!found)
			return false;
	}
	return true;
}

int fyai_fleet_rows_search(struct fyai_ctx *ctx, struct fy_generic_builder *gb,
			   const char *query, long long limit, fy_generic *rowsp)
{
	struct fleet_query q;
	struct fleet_walk w;
	fy_generic project, name, row, task, hit, where, out = fy_seq_empty;
	char count[24];
	const char *words[FLEET_CHILD_ARGS];
	size_t n = 0;
	int rc = -1;

	if (limit <= 0)
		limit = 20;
	if (limit > FYAI_FLEET_SEARCH_MAX)
		limit = FYAI_FLEET_SEARCH_MAX;
	if (fleet_arena_open(ctx)) {
		snprintf(count, sizeof(count), "%lld", limit);
		words[n++] = "search";
		words[n++] = "--limit";
		words[n++] = count;
		words[n++] = query;
		words[n] = NULL;
		return fleet_child(ctx, gb, words, rowsp);
	}
	fyai_error_check(ctx, !fleet_query_parse(&q, query), out_free,
			 "fleet: the query has no word");
	if (fleet_collect(ctx, gb, FYAI_FLEET_SEARCH_TURNS, &w))
		goto out_free;
	fy_foreach(project, w.projects) {
		name = fy_get(project, "project", fy_invalid);
		fy_foreach(row, fy_get(project, "sessions", fy_seq_empty)) {
			hit = where = fy_invalid;
			if ((long long)fy_len(out) < limit &&
			    fleet_search_match(gb, &q, fleet_search_fields(gb, name, row),
					       &hit, &where))
				out = fy_append(gb, out, fy_mapping(gb,
					"name", fy_stringf(gb, "%s:%s", fy_castp(&name, "."),
							   fy_get(row, "branch", "")),
					"kind", "session", "where", where, "text", hit));
			fy_foreach(task, fleet_task_rows(gb, fy_sequence(gb, row))) {
				hit = where = fy_invalid;
				if ((long long)fy_len(out) < limit &&
				    fleet_search_match(gb, &q, fy_sequence(gb,
						fy_mapping(gb, "where", "task", "text",
							   fy_get(task, "text", ""))),
						       &hit, &where))
					out = fy_append(gb, out, fy_mapping(gb,
						"name", fy_get(task, "name", ""),
						"kind", "task", "where",
						fy_stringf(gb, "task %lld of %s",
							   fy_get(task, "id", 0LL),
							   fy_get(task, "session", "")),
						"text", hit));
			}
		}
	}
	*rowsp = out;
	rc = fy_is_valid(out) ? 0 : -1;
out_free:
	fleet_query_free(&q);
	return rc;
}

/*
 * Split @name (`PROJECT:BRANCH` or local `BRANCH`) into *@dirp (NULL for cwd
 * project; caller frees) and *@branchp (borrows from @name).
 */
static int fleet_name(struct fyai_ctx *ctx, const char *name, char **dirp,
		      const char **branchp)
{
	char *cwd = getcwd(NULL, 0);
	int rc;

	fyai_error_check(ctx, cwd, err, "cannot read the current directory");
	rc = fyai_fleet_name_split(cwd, name, dirp, branchp);
	free(cwd);
	fyai_error_check(ctx, !rc, err, "'%s' names no branch", name);
	return 0;
err:
	return -1;
}

int fyai_fleet_rows_read(struct fyai_ctx *ctx, struct fy_generic_builder *gb,
			 const char *name, long long turns, fy_generic *rowsp)
{
	const char *words[6], *branch;
	char count[24], *dir = NULL, *project = NULL;
	fy_generic rows;
	int rc = -1;

	if (turns <= 0)
		turns = 4;
	if (turns > FYAI_PEEK_TURNS_MAX)
		turns = FYAI_PEEK_TURNS_MAX;
	if (fleet_arena_open(ctx)) {
		snprintf(count, sizeof(count), "%lld", turns);
		words[0] = "read";
		words[1] = "--turns";
		words[2] = count;
		words[3] = name;
		words[4] = NULL;
		return fleet_child(ctx, gb, words, rowsp);
	}
	if (fleet_name(ctx, name, &dir, &branch))
		return -1;
	if (!dir) {
		dir = getcwd(NULL, 0);
		fyai_error_check(ctx, dir, out, "cannot read the current directory");
	}
	project = fyai_fleet_project_of(dir);
	fyai_error_check(ctx, project, out, "fleet: no project holds '%s'", dir);
	rc = fyai_peek_sessions(fy_sprintfa("%s/.fyai/arena", project), gb, branch,
				(size_t)turns, &rows);
	fyai_error_check(ctx, !rc, out, "fleet: cannot read the project '%s'", project);
	rc = -1;
	fyai_error_check(ctx, !fy_empty(rows), out, "fleet: no session '%s'", name);
	*rowsp = fy_get(fy_get_at(rows, 0), "texts", fy_seq_empty);
	rc = 0;
out:
	free(project);
	free(dir);
	return rc;
}

/* Branch task map: staged bstate, else last published, else empty. */
static fy_generic fleet_tasks_of(struct fyai_ctx *ctx)
{
	struct fyai_branch b;

	if (fy_is_mapping(ctx->bstate->tasks))
		return ctx->bstate->tasks;
	if (fy_is_valid(ctx->bstate->prev) && fyai_branch_decode(ctx->bstate->prev, &b) &&
	    fy_is_mapping(b.tasks))
		return b.tasks;
	return fy_map_empty;
}

/* Return one greater than the highest numeric task ID in @tasks. */
static long long fleet_task_next(fy_generic tasks)
{
	fy_generic key, value;
	long long id, top = 0;

	fy_foreach_key_value(key, value, tasks) {
		(void)value;
		id = strtoll(fy_castp(&key, "0"), NULL, 10);
		if (id > top)
			top = id;
	}
	return top + 1;
}

/*
 * Update staged bstate tasks; publish immediately if @publish is true and the
 * branch is already stored, otherwise defer to the next turn publish.
 */
static int fleet_tasks_publish(struct fyai_ctx *ctx, fy_generic tasks, bool publish)
{
	ctx->bstate->tasks = tasks;
	if (!publish || ctx->bstate->session_unstored)
		return 0;
	fyai_branch_op_set(ctx, FYAI_BRANCH_OP_CONFIG, NULL);
	return fyai_publish_state(ctx);
}

/* Derive a default `fleet/<slug>` branch name from @task in @gb. */
static const char *fleet_task_branch(struct fy_generic_builder *gb, const char *task)
{
	char slug[33];
	size_t n = 0;
	bool dash = false;
	const char *p;

	for (p = task; *p && n < sizeof(slug) - 1; p++) {
		if (isalnum((unsigned char)*p) && !((unsigned char)*p & 0x80)) {
			if (dash && n)
				slug[n++] = '-';
			if (n < sizeof(slug) - 1)
				slug[n++] = (char)tolower((unsigned char)*p);
			dash = false;
		} else {
			dash = true;
		}
	}
	slug[n] = '\0';
	return fy_gb_intern_string(gb, fy_sprintfa("fleet/%s", n ? slug : "task"));
}

/* True if canonical @path equals @root or lies beneath it. */
static bool fleet_under(const char *path, const char *root)
{
	size_t len = strlen(root);

	return !strncmp(path, root, len) && (!path[len] || path[len] == '/');
}

/*
 * Resolve canonical path of @project under @root, returning NULL if it
 * escapes @root. Caller frees.
 */
static char *fleet_project_dir(const char *root, const char *project)
{
	char *dir;

	dir = realpath(strcmp(project, ".") ? fy_sprintfa("%s/%s", root, project) :
		       root, NULL);
	if (dir && fleet_under(dir, root))
		return dir;
	free(dir);
	return NULL;
}

/*
 * Test hook: if $FYAI_TEST_FLEET_LOSE_ROOT is set to a FIFO path, signal it
 * and _exit(9) to simulate a root crash between task persist and member launch.
 */
static void fleet_test_lose_root(void)
{
	const char *fifo = getenv("FYAI_TEST_FLEET_LOSE_ROOT");
	int fd;

	if (!fifo || !*fifo)
		return;
	fd = open(fifo, O_WRONLY);
	if (fd >= 0)
		close(fd);
	_exit(9);
}

int fyai_fleet_task_dispatch(struct fyai_ctx *ctx, fy_generic id, fy_generic task)
{
	struct fy_generic_builder *tgb = fyai_ctx_transient_gb(ctx);
	char *cwd, *root = NULL, *dir = NULL, *home = NULL;
	fy_generic args;
	int rc = -1;

	cwd = getcwd(NULL, 0);
	root = cwd ? fyai_fleet_root_of(cwd) : NULL;
	home = cwd ? fyai_fleet_project_of(cwd) : NULL;
	dir = root ? fleet_project_dir(root, fy_get(task, "project", ".")) : NULL;
	if (dir && home) {
		args = fy_sequence(tgb, "--fleet-parent",
			fy_stringf(tgb, "%s:%s", strcmp(home, root) ?
				   home + strlen(root) + 1 : ".",
				   fyai_ctx_branch(ctx)),
			"--fleet-task", fy_value(tgb, fy_castp(&id, "")));
		rc = fyai_remote_serve_ensure(ctx, dir) ? -1 :
		     fyai_remote_start(ctx, dir, fy_get(task, "branch", ""),
				       fy_get(task, "text", ""), args);
	}
	free(dir);
	free(home);
	free(root);
	free(cwd);
	return rc;
}

/* True if @project is relative with no empty, `.`, `..`, or `.fyai` parts. */
static bool fleet_project_valid(const char *project)
{
	const char *seg = project, *end;
	size_t len;

	if (!*project || *project == '/')
		return false;
	for (;; seg = end + 1) {
		end = strchr(seg, '/');
		len = end ? (size_t)(end - seg) : strlen(seg);
		if (!len || (len == 1 && *seg == '.') ||
		    (len == 2 && seg[0] == '.' && seg[1] == '.') ||
		    (len == 5 && !strncmp(seg, ".fyai", 5)))
			return false;
		if (!end)
			return true;
	}
}

/*
 * Create each path component of @project under @root, rejecting symlinks that
 * resolve outside @root before descending further. Sets *@dirp (caller frees).
 */
static int fleet_make_dir(struct fyai_ctx *ctx, const char *root,
			  const char *project, char **dirp)
{
	char *cur = NULL, *real = NULL, *next = NULL;
	const char *seg = project, *end;
	struct stat st;
	size_t len;
	bool made;
	int rc = -1;

	cur = strdup(root);
	fyai_error_check(ctx, cur, out, "fleet: out of memory");
	for (;; seg = end + 1) {
		end = strchr(seg, '/');
		len = end ? (size_t)(end - seg) : strlen(seg);
		if (asprintf(&next, "%s/%.*s", cur, (int)len, seg) < 0)
			next = NULL;
		fyai_error_check(ctx, next, out, "fleet: out of memory");
		free(cur);
		cur = next;
		next = NULL;
		made = !mkdir(cur, 0777) ||
		       (errno == EEXIST && !stat(cur, &st) && S_ISDIR(st.st_mode));
		fyai_error_check(ctx, made, out,
				 "fleet: cannot make the directory %s: %s", cur,
				 strerror(errno));
		real = realpath(cur, NULL);
		fyai_error_check(ctx, real && fleet_under(real, root), out,
				 "fleet: '%s' leaves the root '%s'", project,
				 root);
		free(real);
		real = NULL;
		if (!end)
			break;
	}
	*dirp = realpath(cur, NULL);
	fyai_error_check(ctx, *dirp, out, "fleet: cannot resolve %s: %s", cur,
			 strerror(errno));
	rc = 0;
out:
	free(real);
	free(next);
	free(cur);
	return rc;
}

int fyai_fleet_create(struct fyai_ctx *ctx, struct fy_generic_builder *gb,
		      const char *project, const char *task, const char *branch,
		      bool default_config, bool publish, fy_generic *resultp)
{
	fy_generic started = fy_invalid, config;
	char *cwd = NULL, *root = NULL, *dir = NULL, *home = NULL;
	bool created = false;
	int rc = -1;

	fyai_error_check(ctx, fleet_project_valid(project), err,
			 "fleet: '%s' is no project name: give a path of plain "
			 "names below the root", project);
	cwd = getcwd(NULL, 0);
	fyai_error_check(ctx, cwd, err, "cannot read the current directory");
	root = fyai_fleet_root_of(cwd);
	fyai_error_check(ctx, root, err, "fleet: no project holds '%s'", cwd);
	if (fleet_make_dir(ctx, root, project, &dir))
		goto err;
	/* Preserve an existing project at @dir without reinitializing it. */
	home = fyai_fleet_project_of(dir);
	if (!home || strcmp(home, dir)) {
		/* Strip fleet/root when copying config to a child project. */
		config = default_config ? fy_invalid :
			 fyai_config_fleet_root(gb, ctx->cfg->config_doc,
						 false);
		if (!default_config && !fy_is_valid(config)) {
			fyai_error(ctx, "fleet: cannot take the configuration "
				       "of this session");
			goto err;
		}
		if (fyai_arena_create(ctx, dir, config))
			goto err;
		created = true;
	}
	if (task) {
		if (fyai_fleet_start(ctx, gb, project, task, branch, publish,
				     &started))
			goto err;
		*resultp = fy_assoc(gb, started, "created", created);
	} else {
		*resultp = fy_mapping(gb, "project", project, "created",
				      created);
	}
	rc = 0;
err:
	free(home);
	free(dir);
	free(root);
	free(cwd);
	return rc;
}

int fyai_fleet_start(struct fyai_ctx *ctx, struct fy_generic_builder *gb,
		     const char *project, const char *task, const char *branch,
		     bool publish, fy_generic *resultp)
{
	fy_generic args = fy_invalid, tasks = fy_invalid;
	char *cwd = NULL, *root = NULL, *dir = NULL, *home = NULL;
	long long id = 0;
	bool queued = false, session;
	int rc = -1;

	cwd = getcwd(NULL, 0);
	fyai_error_check(ctx, cwd, out, "cannot read the current directory");
	root = fyai_fleet_root_of(cwd);
	fyai_error_check(ctx, root, out, "fleet: no project holds '%s'", cwd);
	dir = fleet_project_dir(root, project);
	fyai_error_check(ctx, dir, out,
			 "fleet: '%s' is no directory under the root '%s'", project,
			 root);
	if (!branch)
		branch = fleet_task_branch(gb, task);
	fyai_error_check(ctx, branch && fyai_branch_name_valid(branch), out,
			 "fleet: '%s' is not a valid branch", branch ? branch : "");
	/*
	 * Attach parent lineage when invoked from a session, and record a task
	 * when invoked from a root session (doc/fyai-fleet-sdd.md, section 9).
	 * Standalone CLI invocations have no session context.
	 */
	session = fleet_arena_open(ctx) && !ctx->cfg->transient;
	if (session) {
		home = fyai_fleet_project_of(cwd);
		args = fy_sequence(gb, "--fleet-parent",
			fy_stringf(gb, "%s:%s", home && strcmp(home, root) ?
				   home + strlen(root) + 1 : ".", fyai_ctx_branch(ctx)));
		if (home && !strcmp(home, root)) {
			queued = !fyai_fleet_has_room(ctx);
			tasks = fleet_tasks_of(ctx);
			id = fleet_task_next(tasks);
			args = fy_append(gb, fy_append(gb, args, fy_string("--fleet-task")),
					 fy_stringf(gb, "%lld", id));
			tasks = fy_assoc(ctx->arena->gb, tasks,
				fy_stringf(ctx->arena->gb, "%lld", id),
				fy_mapping(ctx->arena->gb, "project", project,
					   "branch", branch, "text", task,
					   "created", (long long)fyai_branch_timestamp(),
					   "state", queued ? "queued" : "open"));
			fyai_error_check(ctx, fy_is_mapping(tasks), out,
					 "fleet: cannot keep the task");
		}
	}
	/* Persist task before launch so root recovery dispatches it. */
	if (id && fleet_tasks_publish(ctx, tasks, publish || ctx->cfg->durable))
		goto out;
	if (id && !queued)
		fleet_test_lose_root();
	/*
	 * A session worker may have no server, and the server of a session
	 * serves once and only its own project. So from a session a member gets
	 * a server of its own when none serves it. From the command line a
	 * server must already run; a start with none fails with a message.
	 */
	if (queued)
		rc = 0;
	else if (session ? fyai_remote_serve_ensure(ctx, dir) :
			   fyai_remote_serve_beside(ctx, dir))
		rc = -1;
	else
		rc = fyai_remote_start(ctx, dir, branch, task, args);
	/* Mark the task dropped if member launch failed. */
	if (rc && id) {
		fy_generic key = fy_stringf(ctx->arena->gb, "%lld", id);

		tasks = fy_assoc(ctx->arena->gb, tasks, key,
				 fy_assoc(ctx->arena->gb, fy_get(tasks, key),
					  "state", "dropped"));
		if (fy_is_mapping(tasks))
			(void)fleet_tasks_publish(ctx, tasks, publish || ctx->cfg->durable);
	}
	/* Subscribe root supervision to the newly started member. */
	if (!rc && id && !queued && fyai_fleet_watch_add(ctx, fy_sprintfa("%s:%s", project, branch)))
		fyai_warning(ctx, "fleet: '%s:%s' runs, but this session does not "
			     "hear of it", project, branch);
	if (!rc) {
		*resultp = fy_mapping(gb, "project", project, "branch", branch,
				      "name", fy_stringf(gb, "%s:%s", project, branch));
		if (id)
			*resultp = fy_assoc(gb, *resultp, "task", id);
		if (queued)
			*resultp = fy_assoc(gb, *resultp, "queued", true);
	}
out:
	free(home);
	free(dir);
	free(root);
	free(cwd);
	return rc ? -1 : 0;
}

int fyai_fleet_adopt(struct fyai_ctx *ctx, struct fy_generic_builder *gb,
		     const char *name, const char *text, bool publish,
		     long long *idp)
{
	fy_generic tasks;
	const char *full, *colon, *project, *home_name;
	char *cwd = NULL, *root = NULL, *home = NULL;
	long long id;
	int rc = -1;

	fyai_error_check(ctx, fyai_fleet_is_root(ctx) && fleet_arena_open(ctx) &&
			 !ctx->cfg->transient, out,
			 "fleet: only a root session adopts a session");
	fyai_error_check(ctx, fyai_fleet_has_room(ctx), out,
			 "fleet: the most members that fleet/max_live allows run; "
			 "wait for one to end");
	full = fyai_fleet_name_full(ctx, gb, name);
	if (!full)
		goto out;
	colon = strchr(full, ':');
	project = fy_gb_intern_string(gb, fy_sprintfa("%.*s", (int)(colon - full), full));
	cwd = getcwd(NULL, 0);
	root = cwd ? fyai_fleet_root_of(cwd) : NULL;
	home = cwd ? fyai_fleet_project_of(cwd) : NULL;
	fyai_error_check(ctx, root && home, out, "fleet: no project holds this session");
	home_name = fy_gb_intern_string(gb, fy_sprintfa("%s:%s", strcmp(home, root) ?
			home + strlen(root) + 1 : ".", fyai_ctx_branch(ctx)));
	tasks = fleet_tasks_of(ctx);
	id = fleet_task_next(tasks);
	/* Assign lineage first so adopting a non-live session fails cleanly. */
	if (fyai_fleet_supervise(ctx, full, "fyai_session_lineage",
				 fy_mapping(gb, "parent", home_name, "task", id)))
		goto out;
	tasks = fy_assoc(ctx->arena->gb, tasks, fy_stringf(ctx->arena->gb, "%lld", id),
		fy_mapping(ctx->arena->gb, "project", project, "branch", colon + 1,
			   "text", text && *text ? text : "Adopted session",
			   "created", (long long)fyai_branch_timestamp(),
			   "state", "open"));
	fyai_error_check(ctx, fy_is_mapping(tasks), out, "fleet: cannot keep the task");
	rc = fleet_tasks_publish(ctx, tasks, publish);
	if (!rc && fyai_fleet_watch_add(ctx, full))
		fyai_warning(ctx, "fleet: '%s' is adopted, but this session does not "
			     "hear of it", full);
	if (!rc && idp)
		*idp = id;
out:
	free(home);
	free(root);
	free(cwd);
	return rc ? -1 : 0;
}

int fyai_fleet_dequeue(struct fyai_ctx *ctx)
{
	struct fy_generic_builder *gb = ctx->arena->gb, *tgb = fyai_ctx_transient_gb(ctx);
	fy_generic tasks, key, task, pick = fy_invalid, mark;
	const char *project, *branch, *name, *id = NULL;
	char *cause;
	long long best = 0, n;
	int started = 0, rc;

	if (!fyai_fleet_is_root(ctx) || !fleet_arena_open(ctx) || ctx->cfg->transient)
		return 0;
	while (fyai_fleet_has_room(ctx)) {
		tasks = fleet_tasks_of(ctx);
		pick = fy_invalid;
		best = 0;
		/* Pick oldest queued task (lowest numeric ID). */
		fy_foreach_key_value(key, task, tasks) {
			if (!fy_equal(fy_get(task, "state", fy_invalid), "queued"))
				continue;
			n = strtoll(fy_castp(&key, "0"), NULL, 10);
			if (!best || n < best) {
				best = n;
				pick = task;
				id = fy_gb_intern_string(tgb, fy_castp(&key, ""));
			}
		}
		if (!best)
			break;
		project = fy_get(pick, "project", ".");
		branch = fy_get(pick, "branch", "");
		name = fy_gb_intern_string(tgb, fy_sprintfa("%s:%s", project, branch));
		/* Mark open before launch so crash recovery dispatches it. */
		mark = fy_assoc(gb, pick, "state", fy_value(gb, "open"));
		tasks = fy_assoc(gb, tasks, fy_value(gb, id), mark);
		if (!fy_is_mapping(tasks) ||
		    fleet_tasks_publish(ctx, tasks, ctx->cfg->durable))
			break;
		fleet_test_lose_root();
		rc = fyai_fleet_task_dispatch(ctx, fy_value(tgb, id), pick);
		/* Drop unstartable task so the dequeue loop makes progress. */
		if (rc) {
			mark = fy_assoc(gb, pick, "state", fy_value(gb, "dropped"));
			tasks = fy_assoc(gb, tasks, fy_value(gb, id), mark);
			if (!fy_is_mapping(tasks) ||
			    fleet_tasks_publish(ctx, tasks, ctx->cfg->durable))
				break;
		}
		if (rc) {
			cause = fyai_diag_string(fyai_ctx_diag(ctx));
			fyai_diag_tracef(fyai_ctx_diag(ctx),
					"fleet", "'%s' did not start from the queue: %s",
					 name, cause && *cause ? cause : "no cause");
			free(cause);
			fyai_diag_reset(fyai_ctx_diag(ctx));
			fyai_fleet_notice(ctx, name, FYAI_FLEET_DROPPED_QUEUE);
			continue;
		}
		if (fyai_fleet_watch_add(ctx, name))
			fyai_warning(ctx, "fleet: '%s' runs, but this session does not "
				     "hear of it", name);
		fyai_fleet_notice(ctx, name, FYAI_FLEET_STARTED_FROM_QUEUE);
		started++;
	}
	return started;
}

int fyai_fleet_task_mark(struct fyai_ctx *ctx, const char *id, const char *state,
			 bool publish)
{
	struct fy_generic_builder *gb = ctx->arena->gb;
	fy_generic tasks, task;

	fyai_error_check(ctx, fleet_arena_open(ctx), err,
			 "fleet: a task changes in the root session that keeps it");
	fyai_error_check(ctx, !strcmp(state, "open") || !strcmp(state, "done") ||
			 !strcmp(state, "dropped"), err,
			 "fleet: a task is open, done or dropped, not '%s'", state);
	tasks = fleet_tasks_of(ctx);
	task = fy_get(tasks, id, fy_invalid);
	fyai_error_check(ctx, fy_is_mapping(task), err,
			 "fleet: this session has no task %s", id);
	tasks = fy_assoc(gb, tasks, fy_value(gb, id),
			 fy_assoc(gb, task, "state", fy_value(gb, state)));
	fyai_error_check(ctx, fy_is_mapping(tasks), err, "fleet: cannot keep the task");
	return fleet_tasks_publish(ctx, tasks, publish);
err:
	return -1;
}

bool fyai_fleet_has_room(struct fyai_ctx *ctx)
{
	long long max = fy_get(fy_get(ctx->cfg->config_doc, "fleet", fy_invalid),
			       "max_live", (long long)FYAI_FLEET_MAX_LIVE);

	return max <= 0 || (long long)fyai_fleet_watch_live(ctx) < max;
}

bool fyai_fleet_is_root(struct fyai_ctx *ctx)
{
	struct fyai_cfg *cfg = ctx->cfg;
	fy_generic fleet;
	char *cwd, *project = NULL, *root = NULL;

	if (cfg->fleet_tool)
		return cfg->fleet_tool > 0;
	cfg->fleet_tool = -1;
	fleet = fy_get(cfg->config_doc, "fleet", fy_invalid);
	if (!fy_get(fleet, "root", false))
		return false;
	cwd = getcwd(NULL, 0);
	if (cwd) {
		project = fyai_fleet_project_of(cwd);
		root = fyai_fleet_root_of(cwd);
	}
	if (project && root && !strcmp(project, root))
		cfg->fleet_tool = 1;
	free(root);
	free(project);
	free(cwd);
	return cfg->fleet_tool > 0;
}

fy_generic fyai_fleet_tasks_open(struct fyai_ctx *ctx)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	fy_generic key, task, out = fy_map_empty;

	fy_foreach_key_value(key, task, fleet_tasks_of(ctx))
		if (fy_equal(fy_get(task, "state", fy_invalid), "open"))
			out = fy_assoc(gb, out, key, task);
	return out;
}

int fyai_fleet_revive(struct fyai_ctx *ctx, const char *name)
{
	const char *branch;
	char *dir = NULL;
	int rc;

	if (fleet_name(ctx, name, &dir, &branch))
		return -1;
	fyai_error_check(ctx, dir, err, "fleet: '%s' is not PROJECT:BRANCH", name);
	rc = fyai_remote_serve_ensure(ctx, dir) ? -1 :
	     fyai_remote_start(ctx, dir, branch, NULL, fy_invalid);
	free(dir);
	return rc;
err:
	return -1;
}

const char *fyai_fleet_name_full(struct fyai_ctx *ctx, struct fy_generic_builder *gb,
				 const char *name)
{
	const char *branch, *full = NULL;
	char *dir = NULL, *cwd = NULL, *root = NULL, *project = NULL;

	if (fleet_name(ctx, name, &dir, &branch))
		return NULL;
	cwd = getcwd(NULL, 0);
	fyai_error_check(ctx, cwd, out, "cannot read the current directory");
	root = fyai_fleet_root_of(cwd);
	project = fyai_fleet_project_of(dir ? dir : cwd);
	fyai_error_check(ctx, root && project, out, "fleet: no project holds '%s'",
			 dir ? dir : cwd);
	full = fy_gb_intern_string(gb, fy_sprintfa("%s:%s", strcmp(project, root) ?
						   project + strlen(root) + 1 : ".",
						   branch));
out:
	free(project);
	free(root);
	free(cwd);
	free(dir);
	return full;
}

/* Find the row matching PROJECT:BRANCH @full in @rows, or return fy_invalid. */
static fy_generic fleet_row_find(fy_generic rows, const char *full)
{
	fy_generic row;

	fy_foreach(row, rows)
		if (!strcmp(fy_sprintfa("%s:%s", fy_get(row, "project", "."),
					fy_get(row, "branch", "")), full))
			return row;
	return fy_invalid;
}

/*
 * Pick jump target for @project: `main` if present, else its first session,
 * or NULL if @project has no rows. Returns interned string in @gb.
 */
static const char *fleet_project_session(struct fy_generic_builder *gb,
					 fy_generic rows, const char *project)
{
	const char *branch = NULL;
	fy_generic row;

	fy_foreach(row, rows) {
		if (strcmp(fy_get(row, "project", "."), project))
			continue;
		if (!branch)
			branch = fy_get(row, "branch", "");
		if (fy_equal(fy_get(row, "branch"), "main")) {
			branch = "main";
			break;
		}
	}
	if (!branch)
		return NULL;
	return fy_gb_intern_string(gb, fy_sprintfa("%s:%s", project, branch));
}

const char *fyai_fleet_jump_name(struct fyai_ctx *ctx,
				 struct fy_generic_builder *gb, const char *name)
{
	const char *full, *project;
	fy_generic rows;

	full = fyai_fleet_name_full(ctx, gb, name);
	if (!full || strchr(name, ':') || fyai_fleet_rows_list(ctx, gb, &rows))
		return full;
	if (fy_is_valid(fleet_row_find(rows, full)))
		return full;
	project = fleet_project_session(gb, rows, name);
	return project ? project : full;
}

int fyai_fleet_tile(struct fyai_ctx *ctx, const char *args, const char *title,
		    bool still, bool focus, const char **namep)
{
	struct fyai_buf line = { 0 };
	char exe[PATH_MAX];
	ssize_t n;
	int rc = -1;

	n = fyai_host_executable_path(exe, sizeof(exe) - 1);
	fyai_error_check(ctx, n > 0, out, "fleet: cannot find the program of fyai");
	exe[n] = '\0';
	/* Pass theme variant so the nested client skips terminal probing. */
	rc = fyai_buf_append(&line, ctx->cfg->theme_variant &&
			     !strcmp(ctx->cfg->theme_variant, "light") ?
			     "FYAI_TERMINAL_VARIANT=light " :
			     "FYAI_TERMINAL_VARIANT=dark ") ||
	     fyai_shell_quote(&line, exe) ||
	     fyai_buf_append(&line, " ") || fyai_buf_append(&line, args);
	fyai_error_check(ctx, !rc, out, "fleet: cannot make the command of a tile");
	rc = fyai_tools_split_tile(ctx, line.data, title, still, focus, namep);
out:
	free(line.data);
	return rc ? -1 : 0;
}

/* The views of a pane of `fleet pane`. */
static bool fleet_pane_view_valid(const char *view)
{
	return view && (!strcmp(view, "full") || !strcmp(view, "compact") ||
			!strcmp(view, "question"));
}

fy_generic fyai_fleet_tile_request(struct fyai_ctx *ctx,
				   struct fy_generic_builder *gb,
				   fy_generic request, const char **errp)
{
	const char *action = fy_get(request, "action", "");
	const char *name = fy_get(request, "name", "");
	const char *view = fy_get(request, "view", "full");
	const char *tile = fy_get(request, "tile", "");
	struct fyai_buf args = { 0 };
	const char *title, *started = NULL;
	int rc;

	*errp = NULL;
	if (!strcmp(action, "list"))
		return fy_mapping(gb, "tiles", fyai_tools_split_names(ctx, gb));
	if (!strcmp(action, "close") || !strcmp(action, "focus")) {
		rc = !strcmp(action, "close") ? fyai_tools_split_close(ctx, tile) :
		     fyai_tools_split_focus(ctx, tile);
		if (rc)
			*errp = "no live tile has that name";
		return fy_mapping(gb, "tile", tile);
	}
	if (strcmp(action, "open")) {
		*errp = "the action of a tile is open, close, focus or list";
		return fy_invalid;
	}
	if (fy_str_empty(name) || strlen(name) > 2 * FYAI_BRANCH_NAME_MAX + 1) {
		*errp = "a tile of the fleet needs the name of a session";
		return fy_invalid;
	}
	if (!fleet_pane_view_valid(view)) {
		*errp = "the view of a pane is full, compact or question";
		return fy_invalid;
	}
	if (!ctx->turn->background) {
		*errp = "this session does not run at a worker";
		return fy_invalid;
	}
	title = fy_gb_intern_string(gb, fy_sprintfa("%s%s",
					FYAI_FLEET_TILE_PREFIX, name));
	/* The worker makes the command: the request names only a session
	 * and a view, never a program. */
	rc = !title || fyai_buf_append(&args, "fleet pane --view ") ||
	     fyai_buf_append(&args, view) || fyai_buf_append(&args, " -- ") ||
	     fyai_shell_quote(&args, name);
	/* A pane does not take the keys: `fleet top` moves them on a key. */
	if (!rc)
		rc = fyai_fleet_tile(ctx, args.data, title, false, false, &started);
	free(args.data);
	if (rc || !started) {
		fyai_diag_reset(fyai_ctx_diag(ctx));
		*errp = "the tile could not start";
		return fy_invalid;
	}
	return fy_mapping(gb, "tile", fy_value(gb, started));
}

int fyai_fleet_row(struct fyai_ctx *ctx, struct fy_generic_builder *gb,
		   const char *name, fy_generic *rowp)
{
	const char *full;
	fy_generic rows;

	*rowp = fy_invalid;
	full = fyai_fleet_name_full(ctx, gb, name);
	if (!full || fyai_fleet_rows_list(ctx, gb, &rows))
		return -1;
	*rowp = fleet_row_find(rows, full);
	return 0;
}

int fyai_fleet_attach(struct fyai_ctx *ctx, const char *name, const char *ret,
		      bool watch_only, bool *watchp)
{
	struct fyai_cfg *cfg = ctx->cfg;
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	fy_generic rows, row, state;
	const char *full, *branch;
	bool attached;
	char *dir = NULL;
	int rc = -1;

	full = fyai_fleet_jump_name(ctx, gb, name);
	if (!full || fleet_name(ctx, full, &dir, &branch))
		return -1;
	if (fyai_fleet_rows_list(ctx, gb, &rows))
		goto out;
	row = fleet_row_find(rows, full);
	fyai_error_check(ctx, fy_is_valid(row), out, "fleet: no session '%s'", full);
	state = fy_get(row, "state", fy_invalid);
	attached = fy_get(row, "attached", false);
	/* A watch looks at a live session; it starts nothing. */
	fyai_error_check(ctx, !watch_only ||
			 fy_any_equal(state, "idle", "running", "waiting"), out,
			 "fleet: '%s' is %s; a watch does not start it", full,
			 fy_castp(&state, "?"));
	/* Start a worker on the project server if the session is not live. */
	if (fy_any_equal(state, "stored", "lost") && fyai_fleet_revive(ctx, full))
		goto out;
	*watchp = watch_only ||
		  (fy_any_equal(state, "idle", "running", "waiting") && attached);
	free(cfg->attach_branch);
	free(cfg->attach_dir);
	free(cfg->attach_return);
	cfg->attach_branch = strdup(branch);
	cfg->attach_dir = dir ? strdup(dir) : NULL;
	cfg->attach_return = ret ? strdup(ret) : NULL;
	cfg->attach_watch = *watchp;
	fyai_error_check(ctx, cfg->attach_branch && (!dir || cfg->attach_dir) &&
			 (!ret || cfg->attach_return), out,
			 "fleet: cannot keep the session to join");
	rc = 0;
out:
	free(dir);
	return rc;
}

/* True if @name exists on disk with no live worker ("stored" or "lost"). */
static bool fleet_session_stored(struct fyai_ctx *ctx, const char *name)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	fy_generic rows, row;
	const char *full;

	full = fyai_fleet_name_full(ctx, gb, name);
	if (!full || fyai_fleet_rows_list(ctx, gb, &rows))
		return false;
	row = fleet_row_find(rows, full);
	return fy_is_valid(row) &&
	       fy_any_equal(fy_get(row, "state", fy_invalid), "stored", "lost");
}

/*
 * Ensure the root session supervises @name after sending @text: watch it if
 * already covered by an open task, otherwise adopt it under a new task.
 */
static int fleet_member_take(struct fyai_ctx *ctx, const char *name, const char *text)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	fy_generic key, task;
	const char *full = fyai_fleet_name_full(ctx, gb, name);

	if (!full)
		return -1;
	fy_foreach_key_value(key, task, fyai_fleet_tasks_open(ctx)) {
		(void)key;
		if (!strcmp(fy_sprintfa("%s:%s", fy_get(task, "project", "."),
					fy_get(task, "branch", "")), full))
			return fyai_fleet_watch_add(ctx, full);
	}
	return fyai_fleet_adopt(ctx, gb, full, text, false, NULL);
}

int fyai_fleet_supervise(struct fyai_ctx *ctx, const char *name,
			 const char *subtype, fy_generic fields)
{
	const char *branch;
	char *dir = NULL;
	bool send, stored, root;
	int rc;

	if (fleet_name(ctx, name, &dir, &branch))
		return -1;
	send = !strcmp(subtype, "fyai_session_send");
	/*
	 * Request `start` so the server spawns a stored session on demand;
	 * start the server first if none is running.
	 */
	if (send)
		fields = fy_assoc(fyai_ctx_transient_gb(ctx), fields, "start",
				  true);
	stored = send && fleet_session_stored(ctx, name);
	root = send && fyai_fleet_is_root(ctx);
	rc = stored ? fyai_remote_serve_ensure(ctx, dir) : 0;
	/*
	 * Attach the root watcher before sending so a fast-replying stored
	 * member cannot publish and complete before the watcher subscribes.
	 */
	if (!rc && stored && root)
		rc = fyai_remote_supervise(ctx, dir, branch, subtype,
			fy_mapping(fyai_ctx_transient_gb(ctx),
				   "start", true, "start_only", true));
	/* Subscribe root supervision to any member it sends a message to. */
	if (!rc && root &&
	    fleet_member_take(ctx, name, fy_get(fields, "text", "")))
		fyai_warning(ctx, "fleet: '%s' will send a message, but this "
			     "session does not hear of it", name);
	if (!rc)
		rc = fyai_remote_supervise(ctx, dir, branch, subtype, fields);
	free(dir);
	return rc;
}

int fyai_fleet_supervise_answer(struct fyai_ctx *ctx, const char *name,
				const char *subtype, fy_generic fields,
				struct fy_generic_builder *gb,
				fy_generic *answerp)
{
	const char *branch;
	char *dir = NULL;
	int rc;

	*answerp = fy_invalid;
	if (fleet_name(ctx, name, &dir, &branch))
		return -1;
	rc = fyai_remote_supervise_answer(ctx, dir, branch, subtype, fields, gb,
					  answerp);
	free(dir);
	return rc;
}

int fyai_fleet_close(struct fyai_ctx *ctx, const char *name, bool force,
		     bool *busyp)
{
	const char *branch;
	char *dir = NULL;
	int rc;

	if (fleet_name(ctx, name, &dir, &branch))
		return -1;
	rc = fyai_remote_session_close(ctx, dir, branch, force, busyp);
	free(dir);
	return rc;
}

int fyai_fleet_kill(struct fyai_ctx *ctx, struct fy_generic_builder *gb,
		    const char *project, bool force, const char *skip,
		    fy_generic *rowsp)
{
	fy_generic rows, row, out = fy_seq_empty;
	const char *name, *why;
	char *cause;
	bool busy;
	int rc;

	if (fyai_fleet_rows_list(ctx, gb, &rows))
		return -1;
	fy_foreach(row, fyai_fleet_rows_in(gb, rows, project)) {
		if (!fy_any_equal(fy_get(row, "state", fy_invalid), "idle", "running",
				  "waiting"))
			continue;
		name = fy_gb_intern_string(gb, fy_sprintfa("%s:%s",
			fy_get(row, "project", "."), fy_get(row, "branch", "")));
		if (skip && !strcmp(name, skip))
			continue;
		busy = false;
		rc = fyai_fleet_close(ctx, name, force, &busy);
		why = "";
		if (rc) {
			cause = fyai_diag_string(fyai_ctx_diag(ctx));
			why = fy_gb_intern_string(gb, cause ? cause : "refused");
			free(cause);
			fyai_diag_reset(fyai_ctx_diag(ctx));
		}
		out = fy_append(gb, out, fy_mapping(gb, "name", name,
			"state", rc ? "refused" : "ended", "busy", busy, "why", why));
	}
	*rowsp = out;
	return 0;
}
