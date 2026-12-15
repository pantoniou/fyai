/*
 * fyai_cmdjob.c - a shell command as a child on the event loop
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */
#define FYAI_MODULE FYAIEM_UNKNOWN
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "fyai.h"
#include "fyai_buf.h"
#include "fyai_cmdjob.h"
#include "fyai_event.h"
#include "fyai_shell_capture.h"

struct fyai_cmdjob {
	struct fyai_ctx *ctx;
	fyai_cmdjob_done_fn done;
	void *userdata;
	pid_t pid;
	int in_fd, out_fd;
	const char *in;
	size_t in_len, in_off, out_max;
	struct fyai_buf out;
	bool killed;			/* at its limit, or for its output */
	struct fyai_event_source *in_src, *out_src, *child_src, *timer;
};

static inline struct fyai_ctx *cmdjob_ctx(const struct fyai_cmdjob *job)
{
	return job->ctx;
}

/* In the child: the standard streams, then the shell. Does not return. */
static void cmdjob_exec(struct fyai_ctx *ctx, const char *command, int in_fd,
			int out_fd)
{
	struct fyai_child_spec spec = {};
	int devnull, rc;

	devnull = open("/dev/null", O_RDWR);
	spec.in_fd = in_fd;
	spec.out_fd = out_fd;
	spec.err_fd = devnull;
	spec.ctty_fd = -1;
	spec.status_fd = -1;
	rc = fyai_child_exec_prepare(ctx, &spec);
	if (rc)
		_exit(rc);
	fyai_exec_shell_command(-1, command, NULL, false);
	_exit(FYAI_SHELL_EXIT_EXEC);
}

static void cmdjob_kill(struct fyai_cmdjob *job)
{
	if (job->pid > 0)
		(void)fyai_kill_group(job->pid, SIGKILL);
}

static void cmdjob_close_in(struct fyai_cmdjob *job)
{
	if (job->in_src)
		fyai_event_source_remove(job->in_src);
	job->in_src = NULL;
	if (job->in_fd >= 0)
		close(job->in_fd);
	job->in_fd = -1;
}

static void cmdjob_close_out(struct fyai_cmdjob *job)
{
	if (job->out_src)
		fyai_event_source_remove(job->out_src);
	job->out_src = NULL;
	if (job->out_fd >= 0)
		close(job->out_fd);
	job->out_fd = -1;
}

/* Release all that @job holds, except the child. */
static void cmdjob_free(struct fyai_cmdjob *job)
{
	if (job->timer)
		fyai_event_source_remove(job->timer);
	if (job->child_src)
		fyai_event_source_remove(job->child_src);
	cmdjob_close_in(job);
	cmdjob_close_out(job);
	fyai_buf_free(&job->out);
	free(job);
}

void fyai_cmdjob_cancel(struct fyai_cmdjob *job)
{
	int status;

	if (!job)
		return;
	if (job->child_src)
		fyai_event_source_remove(job->child_src);
	job->child_src = NULL;
	if (job->pid > 0) {
		cmdjob_kill(job);
		/* Nobody else reaps it now. */
		while (waitpid(job->pid, &status, 0) < 0 && errno == EINTR)
			;
	}
	cmdjob_free(job);
}

/* Take what the pipe holds now. False at its end or on an error. */
static bool cmdjob_read(struct fyai_cmdjob *job)
{
	char buf[16384];
	ssize_t n;

	for (;;) {
		n = read(job->out_fd, buf, sizeof(buf));
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0)
			return errno == EAGAIN || errno == EWOULDBLOCK;
		if (!n)
			return false;
		if (job->out.len + (size_t)n > job->out_max ||
		    fyai_buf_append_data(&job->out, buf, (size_t)n)) {
			job->killed = true;
			cmdjob_kill(job);
			return false;
		}
	}
}

static enum fyai_event_action cmdjob_readable(const struct fyai_event *ev)
{
	struct fyai_cmdjob *job = ev->userdata;

	if (!cmdjob_read(job)) {
		fyai_event_source_remove(job->out_src);
		job->out_src = NULL;
	}
	return FYAIEA_CONTINUE;
}

static enum fyai_event_action cmdjob_writable(const struct fyai_event *ev)
{
	struct fyai_cmdjob *job = ev->userdata;
	ssize_t n;

	while (job->in_off < job->in_len) {
		n = write(job->in_fd, job->in + job->in_off,
			  job->in_len - job->in_off);
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
			return FYAIEA_CONTINUE;
		if (n <= 0)
			break;	/* the command stopped reading: that is its say */
		job->in_off += (size_t)n;
	}
	cmdjob_close_in(job);
	return FYAIEA_CONTINUE;
}

static enum fyai_event_action cmdjob_expired(const struct fyai_event *ev)
{
	struct fyai_cmdjob *job = ev->userdata;

	job->timer = NULL;		/* a one-shot timer retires itself */
	job->killed = true;
	cmdjob_kill(job);
	return FYAIEA_CONTINUE;
}

/* The shell ended: what its pipeline wrote is all in the pipe. */
static enum fyai_event_action cmdjob_exited(const struct fyai_event *ev)
{
	struct fyai_cmdjob *job = ev->userdata;
	int status;

	job->child_src = NULL;		/* a child source retires itself */
	if (job->out_fd >= 0)
		(void)cmdjob_read(job);
	/* Stop what it left behind; the loop reaped the shell. */
	cmdjob_kill(job);
	status = !job->killed && WIFEXITED(ev->status) ?
		 WEXITSTATUS(ev->status) : -1;
	job->done(job->userdata, status, job->out.data ? job->out.data : "",
		  job->out.len);
	cmdjob_free(job);
	return FYAIEA_CONTINUE;
}

/* Watch the pipes, the child and the clock; 0, or -1 on failure. */
static int cmdjob_watch(struct fyai_cmdjob *job, long long timeout_ms)
{
	struct fyai_event_loop *el = fyai_ctx_loop(cmdjob_ctx(job));

	if (!el)
		return -1;
	if (job->in_len &&
	    fyai_event_add_fd(el, job->in_fd, FYAIEV_WRITE, cmdjob_writable,
			      job, &job->in_src))
		return -1;
	if (fyai_event_add_fd(el, job->out_fd, FYAIEV_READ, cmdjob_readable,
			      job, &job->out_src) ||
	    fyai_event_add_child(el, job->pid, cmdjob_exited, job,
				 &job->child_src))
		return -1;
	if (timeout_ms > 0 &&
	    fyai_event_add_timer(el, timeout_ms, 0, cmdjob_expired, job,
				 &job->timer))
		return -1;
	return 0;
}

struct fyai_cmdjob *fyai_cmdjob_start(struct fyai_ctx *ctx,
				      const char *command, const void *in,
				      size_t in_len, size_t out_max,
				      long long timeout_ms,
				      fyai_cmdjob_done_fn done, void *userdata)
{
	struct fyai_cmdjob *job;
	int ifd[2] = { -1, -1 }, ofd[2] = { -1, -1 };
	int i;

	if (!ctx || !command || !done || !fyai_ctx_loop(ctx))
		return NULL;
	job = calloc(1, sizeof(*job));
	if (!job)
		return NULL;
	job->ctx = ctx;
	job->done = done;
	job->userdata = userdata;
	job->out_max = out_max;
	job->pid = -1;
	job->in_fd = job->out_fd = -1;
	job->in = in;
	job->in_len = in_len;
	if (pipe(ifd) || pipe(ofd))
		goto err;
	job->pid = fork();
	if (!job->pid) {
		close(ifd[1]);
		close(ofd[0]);
		cmdjob_exec(ctx, command, ifd[0], ofd[1]);
	}
	close(ifd[0]);
	close(ofd[1]);
	job->in_fd = ifd[1];
	job->out_fd = ofd[0];
	ifd[0] = ifd[1] = ofd[0] = ofd[1] = -1;
	if (job->pid < 0)
		goto err;
	(void)setpgid(job->pid, job->pid);
	(void)fcntl(job->in_fd, F_SETFD, FD_CLOEXEC);
	(void)fcntl(job->in_fd, F_SETFL, O_NONBLOCK);
	(void)fcntl(job->out_fd, F_SETFD, FD_CLOEXEC);
	(void)fcntl(job->out_fd, F_SETFL, O_NONBLOCK);
	if (!job->in_len)
		cmdjob_close_in(job);
	if (cmdjob_watch(job, timeout_ms))
		goto err;
	return job;
err:
	for (i = 0; i < 2; i++) {
		if (ifd[i] >= 0)
			close(ifd[i]);
		if (ofd[i] >= 0)
			close(ofd[i]);
	}
	fyai_cmdjob_cancel(job);
	return NULL;
}
