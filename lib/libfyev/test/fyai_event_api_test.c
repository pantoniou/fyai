/*
 * fyai_event_api_test.c - the loop component and the edges of the event API
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "libfydiag.h"
#include "fyai_event.h"
/* fyai_event_sigpipe_discard() */
#include "fyai_event_priv.h"
#include "fyai_loop.h"

#include "fyai_test_registry.h"
#include "fyai_test_scratch.h"
#include "fyai_test.h"

FYAI_TEST_ENTRY(evapi, elapsed_format, evapi_elapsed_format)
FYAI_TEST_ENTRY(evapi, loop_component, evapi_loop_component)
FYAI_TEST_ENTRY(evapi, open_signals, evapi_open_signals)
FYAI_TEST_ENTRY(evapi, sigpipe, evapi_sigpipe)
FYAI_TEST_ENTRY(evapi, dump_file, evapi_dump_file)
FYAI_TEST_ENTRY(evapi, child_terminate_group, evapi_child_terminate_group)
FYAI_TEST_ENTRY(evapi, bad_arguments, evapi_bad_arguments)
FYAI_TEST_ENTRY(evapi, fd_modify, evapi_fd_modify)
FYAI_TEST_ENTRY(evapi, nesting_limit, evapi_nesting_limit)
FYAI_TEST_ENTRY(evapi, defer_owned, evapi_defer_owned)

#define BOUND_MS 5000

struct api_test {
	struct fyai_diag *diag;
	struct fyai_loop *loop;
};

struct seen {
	int fired;
	int signo;
	int status;
	int error;
	unsigned int events;
};

static void setup(struct api_test *t)
{
	t->diag = fyai_diag_create();
	FYAI_TCHECK(t->diag);
	t->loop = fyai_loop_create(t->diag);
	FYAI_TCHECK(t->loop);
}

static void cleanup(struct api_test *t)
{
	fyai_diag_drain(t->diag);
	fyai_loop_destroy(t->loop);
	fyai_diag_destroy(t->diag);
}

static enum fyai_event_action cb_seen(const struct fyai_event *ev)
{
	struct seen *s = ev->userdata;

	s->fired++;
	s->signo = ev->signo;
	s->status = ev->status;
	s->error = ev->error;
	s->events = ev->events;
	return FYAIEA_STOP;
}

int evapi_elapsed_format(void)
{
	char buf[32] = "keep";
	fyai_event_ms_t now = fyai_event_now_ms();

	fyai_event_elapsed_format(buf, 0, now);
	FYAI_TCHECK(!strcmp(buf, "keep"));
	fyai_event_elapsed_format(buf, sizeof(buf), 0);
	FYAI_TCHECK(!buf[0]);
	fyai_event_elapsed_format(buf, sizeof(buf), -5);
	FYAI_TCHECK(!buf[0]);
	/* A time in the future reads as no time. */
	fyai_event_elapsed_format(buf, sizeof(buf), now + 100000);
	FYAI_TCHECK(!strcmp(buf, " 0s"));
	/*
	 * Seconds are whole, so allow the one that may pass between the two
	 * reads of the clock.
	 */
	fyai_event_elapsed_format(buf, sizeof(buf),
				  fyai_event_now_ms() - 5000);
	FYAI_TCHECK(!strcmp(buf, " 5s") || !strcmp(buf, " 6s"));
	fyai_event_elapsed_format(buf, sizeof(buf),
				  fyai_event_now_ms() - 187000);
	FYAI_TCHECK(!strcmp(buf, " 3m07s") || !strcmp(buf, " 3m08s"));
	return 0;
}

int evapi_loop_component(void)
{
	struct fyai_event_loop *el, *e1, *e2;
	struct api_test t;
	int p[2];

	setup(&t);
	FYAI_TCHECK(!fyai_loop_get(NULL));
	FYAI_TCHECK(!fyai_loop_peek(NULL));
	FYAI_TCHECK(!fyai_loop_peek(t.loop));
	el = fyai_loop_get(t.loop);
	FYAI_TCHECK(el);
	FYAI_TCHECK(fyai_loop_get(t.loop) == el);
	FYAI_TCHECK(fyai_loop_peek(t.loop) == el);

	fyai_loop_set_pool(t.loop, true);
	FYAI_TCHECK(fyai_event_pool_enabled(t.loop));
	e1 = fyai_event_loop_create(t.loop);
	FYAI_TCHECK(e1);
	fyai_event_loop_destroy(e1);
	e2 = fyai_event_loop_create(t.loop);
	FYAI_TCHECK(e2 == e1);
	fyai_event_loop_destroy(e2);
	fyai_event_pool_drain(t.loop);
	fyai_loop_set_pool(t.loop, false);
	FYAI_TCHECK(!fyai_event_pool_enabled(t.loop));

	/* The dump descriptor outlives a release and goes with the cleanup. */
	FYAI_TCHECK(fyai_loop_dump_fd(t.loop) == -1);
	FYAI_TCHECK(!pipe(p));
	fyai_loop_set_dump_fd(t.loop, p[1]);
	FYAI_TCHECK(fyai_loop_dump_fd(t.loop) == p[1]);
	fyai_loop_release(t.loop);
	FYAI_TCHECK(!fyai_loop_peek(t.loop));
	FYAI_TCHECK(fcntl(p[1], F_GETFD) >= 0);
	fyai_loop_cleanup(t.loop);
	FYAI_TCHECK(fyai_loop_dump_fd(t.loop) == -1);
	FYAI_TCHECK(fcntl(p[1], F_GETFD) < 0 && errno == EBADF);
	fyai_loop_cleanup(t.loop);
	close(p[0]);

	fyai_loop_release(NULL);
	fyai_loop_cleanup(NULL);
	fyai_loop_destroy(NULL);
	fyai_loop_abandon(NULL);
	fyai_loop_restore_signal_mask(NULL);
	fyai_event_pool_drain(NULL);
	fyai_event_loop_destroy(NULL);
	cleanup(&t);
	return 0;
}

int evapi_open_signals(void)
{
	static const int signals[] = { SIGUSR1, SIGUSR2 };
	static const int many[] = {
		SIGUSR1, SIGUSR2, SIGHUP, SIGWINCH, SIGTERM
	};
	struct seen s = { 0 };
	struct api_test t;
	sigset_t before, now, block;

	setup(&t);
	FYAI_TCHECK(!sigprocmask(SIG_SETMASK, NULL, &before));
	/* No claim of the signals: refused. */
	FYAI_TCHECK(fyai_loop_open_signals(t.loop, signals, 2, cb_seen, &s) < 0);
	FYAI_TCHECK(!fyai_loop_claim_signals(t.loop));
	FYAI_TCHECK(fyai_loop_open_signals(t.loop, many, 5, cb_seen, &s) < 0);
	FYAI_TCHECK(!fyai_loop_open_signals(t.loop, signals, 2, cb_seen, &s));
	FYAI_TCHECK(fyai_event_loop_source_count(fyai_loop_peek(t.loop)) == 2);

	FYAI_TCHECK(!kill(getpid(), SIGUSR2));
	FYAI_TCHECK(!fyai_event_loop_run_until(fyai_loop_peek(t.loop), NULL,
					       BOUND_MS));
	FYAI_TCHECK(s.fired == 1 && s.signo == SIGUSR2);
	FYAI_TCHECK(s.events == FYAIEV_SIGNAL);

	/* The kept mask comes back over a later change. */
	sigemptyset(&block);
	sigaddset(&block, SIGHUP);
	FYAI_TCHECK(!sigprocmask(SIG_BLOCK, &block, NULL));
	fyai_loop_restore_signal_mask(t.loop);
	FYAI_TCHECK(!sigprocmask(SIG_SETMASK, NULL, &now));
	FYAI_TCHECK(sigismember(&now, SIGHUP) == sigismember(&before, SIGHUP));
	FYAI_TCHECK(sigismember(&now, SIGUSR1) ==
		    sigismember(&before, SIGUSR1));
	cleanup(&t);
	return 0;
}

static bool sigpipe_pending(void)
{
	sigset_t pending;

	FYAI_TCHECK(!sigpending(&pending));
	return sigismember(&pending, SIGPIPE) == 1;
}

int evapi_sigpipe(void)
{
	struct api_test t;
	sigset_t block, now;

	setup(&t);
	sigemptyset(&block);
	sigaddset(&block, SIGPIPE);
	FYAI_TCHECK(!sigprocmask(SIG_UNBLOCK, &block, NULL));
	/* Nothing pending: returns at once. */
	fyai_event_sigpipe_discard();

	FYAI_TCHECK(!sigprocmask(SIG_BLOCK, &block, NULL));
	FYAI_TCHECK(!raise(SIGPIPE));
	FYAI_TCHECK(sigpipe_pending());
	fyai_event_sigpipe_discard();
	FYAI_TCHECK(!sigpipe_pending());

	/*
	 * A mask that leaves SIGPIPE unblocked is kept. Restoring it must not
	 * deliver the pending signal, which would end this process.
	 */
	FYAI_TCHECK(!sigprocmask(SIG_UNBLOCK, &block, NULL));
	FYAI_TCHECK(!fyai_loop_open_signals(t.loop, NULL, 0, cb_seen, NULL));
	FYAI_TCHECK(!sigprocmask(SIG_BLOCK, &block, NULL));
	FYAI_TCHECK(!raise(SIGPIPE));
	fyai_loop_restore_signal_mask(t.loop);
	FYAI_TCHECK(!sigprocmask(SIG_SETMASK, NULL, &now));
	FYAI_TCHECK(!sigismember(&now, SIGPIPE));
	cleanup(&t);
	return 0;
}

static size_t read_file(const char *path, char *buf, size_t size)
{
	ssize_t n;
	int fd;

	fd = open(path, O_RDONLY);
	if (fd < 0)
		return 0;
	n = read(fd, buf, size - 1);
	close(fd);
	if (n < 0)
		n = 0;
	buf[n] = '\0';
	return (size_t)n;
}

int evapi_dump_file(void)
{
	char dir[512], file[600], buf[4096];
	struct api_test t;
	struct stat st;
	ssize_t n;
	int p[2];

	setup(&t);
	FYAI_TCHECK(!fyai_loop_claim_signals(t.loop));
	snprintf(dir, sizeof(dir), "%s/dumps",
		 fyai_test_scratch_dir("evdump"));
	snprintf(file, sizeof(file), "%s/loop.txt", dir);
	FYAI_TCHECK(!fyai_test_scratch_add(dir));
	FYAI_TCHECK(!fyai_test_scratch_add(file));
	FYAI_TCHECK(!pipe(p));
	FYAI_TCHECK(!fcntl(p[0], F_SETFL, O_NONBLOCK));

	FYAI_TCHECK(fyai_event_dump_open(NULL, SIGUSR2, p[1]) < 0);
	FYAI_TCHECK(fyai_event_dump_open(t.loop, 0, p[1]) < 0);
	FYAI_TCHECK(fyai_event_dump_open(t.loop, SIGUSR2, -1) < 0);

	fyai_loop_set_dump_path(t.loop, dir, file);
	FYAI_TCHECK(!fyai_event_dump_open(t.loop, SIGUSR2, p[1]));
	/* A run that never dumps adds nothing. */
	FYAI_TCHECK(stat(dir, &st) < 0 && errno == ENOENT);

	FYAI_TCHECK(!raise(SIGUSR2));
	FYAI_TCHECK(read_file(file, buf, sizeof(buf)) > 0);
	FYAI_TCHECK(strstr(buf, "fyai event loop dump"));
	FYAI_TCHECK(strstr(buf, "no event loop"));
	FYAI_TCHECK(read(p[0], buf, sizeof(buf)) < 0 && errno == EAGAIN);

	/* A file that cannot be opened sends the dump to the descriptor. */
	fyai_loop_set_dump_path(t.loop, "/dev/null/no", "/dev/null/no/file");
	FYAI_TCHECK(!raise(SIGUSR2));
	n = read(p[0], buf, sizeof(buf) - 1);
	FYAI_TCHECK(n > 0);
	buf[n] = '\0';
	FYAI_TCHECK(strstr(buf, "--- end ---"));

	/* A closed dump writes nothing. */
	fyai_event_dump_close(t.loop);
	fyai_event_dump_close(NULL);
	FYAI_TCHECK(!raise(SIGUSR2));
	FYAI_TCHECK(read(p[0], buf, sizeof(buf)) < 0 && errno == EAGAIN);

	signal(SIGUSR2, SIG_DFL);
	fyai_loop_set_dump_path(t.loop, NULL, NULL);
	close(p[0]);
	close(p[1]);
	cleanup(&t);
	return 0;
}

/*
 * Fork a child that leads a group, with a grandchild in it. Both hold the write
 * end of a pipe, so end of file on @rfd says that the whole group is gone.
 */
static pid_t spawn_group(int *rfd)
{
	int ready[2], p[2];
	pid_t child;
	char b;

	FYAI_TCHECK(!pipe(p));
	FYAI_TCHECK(!pipe(ready));
	child = fork();
	FYAI_TCHECK(child >= 0);
	if (!child) {
		close(p[0]);
		close(ready[0]);
		(void)setpgid(0, 0);
		if (!fork()) {
			if (write(ready[1], "g", 1) != 1)
				_exit(1);
			for (;;)
				pause();
		}
		for (;;)
			pause();
	}
	close(p[1]);
	close(ready[1]);
	FYAI_TCHECK(read(ready[0], &b, 1) == 1);
	close(ready[0]);
	*rfd = p[0];
	return child;
}

static void expect_group_gone(int rfd)
{
	char b;

	FYAI_TCHECK(read(rfd, &b, 1) == 0);
	close(rfd);
}

int evapi_child_terminate_group(void)
{
	struct fyai_event_source *src = NULL;
	struct fyai_event_loop *el;
	struct seen s = { 0 };
	struct api_test t;
	int status = 0, rfd;
	pid_t pid;

	setup(&t);
	el = fyai_loop_get(t.loop);
	FYAI_TCHECK(el);

	pid = spawn_group(&rfd);
	FYAI_TCHECK(!fyai_event_child_terminate_group(el, pid, 0, BOUND_MS,
						      &status));
	FYAI_TCHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGTERM);
	expect_group_gone(rfd);
	FYAI_TCHECK(!fyai_event_loop_source_count(el));

	pid = spawn_group(&rfd);
	FYAI_TCHECK(!fyai_event_add_child_terminate_group(el, pid, 1, BOUND_MS,
							  cb_seen, &s, &src));
	FYAI_TCHECK(src);
	FYAI_TCHECK(!fyai_event_loop_run_until(el, NULL, BOUND_MS));
	FYAI_TCHECK(s.fired == 1);
	FYAI_TCHECK(WIFSIGNALED(s.status) && WTERMSIG(s.status) == SIGTERM);
	expect_group_gone(rfd);

	/* A child that leads no group yet still gets the signal. */
	pid = fork();
	FYAI_TCHECK(pid >= 0);
	if (!pid) {
		for (;;)
			pause();
	}
	FYAI_TCHECK(!fyai_event_child_terminate_group(el, pid, 0, BOUND_MS,
						      NULL));
	FYAI_TCHECK(waitpid(pid, NULL, 0) < 0 && errno == ECHILD);

	FYAI_TCHECK(fyai_event_child_terminate_group(el, -1, 0, 0, &status) < 0);
	FYAI_TCHECK(fyai_event_child_terminate(NULL, 1234, 0, 0, NULL) < 0);
	src = (void *)&s;
	FYAI_TCHECK(fyai_event_add_child_terminate(el, 0, 0, 0, NULL, NULL,
						   &src) < 0);
	FYAI_TCHECK(!src);
	cleanup(&t);
	return 0;
}

static void dcb_nothing(void *userdata)
{
	(void)userdata;
}

int evapi_bad_arguments(void)
{
	struct fyai_event_source *timer, *fdsrc;
	struct fyai_event_loop *el;
	struct api_test t;
	struct seen s = { 0 };
	int p[2];
#ifdef __linux__
	int fd;
#endif

	setup(&t);
	el = fyai_loop_get(t.loop);
	FYAI_TCHECK(el);
	FYAI_TCHECK(!fyai_loop_claim_signals(t.loop));
	FYAI_TCHECK(!pipe(p));

	FYAI_TCHECK(!fyai_event_loop_source_count(NULL));
	FYAI_TCHECK(fyai_event_loop_step(NULL, 0) < 0);
	FYAI_TCHECK(fyai_event_loop_run_until(NULL, NULL, 0) < 0);
	FYAI_TCHECK(fyai_event_add_fd(NULL, p[0], FYAIEV_READ, cb_seen, &s,
				      NULL) < 0);
	FYAI_TCHECK(fyai_event_add_fd(el, -1, FYAIEV_READ, cb_seen, &s,
				      NULL) < 0);
	FYAI_TCHECK(fyai_event_add_fd(el, p[0], 0, cb_seen, &s, NULL) < 0);
	FYAI_TCHECK(fyai_event_add_fd(el, p[0], FYAIEV_READ, NULL, &s,
				      NULL) < 0);
	FYAI_TCHECK(fyai_event_add_timer(NULL, 1, 0, cb_seen, &s, NULL) < 0);
	FYAI_TCHECK(fyai_event_add_signal(NULL, SIGUSR1, cb_seen, &s,
					  NULL) < 0);
	FYAI_TCHECK(fyai_event_add_signal(el, 0, cb_seen, &s, NULL) < 0);
	FYAI_TCHECK(fyai_event_add_child(NULL, 1, cb_seen, &s, NULL) < 0);
	FYAI_TCHECK(fyai_event_add_child(el, 0, cb_seen, &s, NULL) < 0);
	FYAI_TCHECK(fyai_event_defer(NULL, dcb_nothing, NULL) < 0);
	FYAI_TCHECK(fyai_event_defer(el, NULL, NULL) < 0);
	fyai_event_defer_cancel(NULL, dcb_nothing, NULL);
	fyai_event_source_remove(NULL);
	FYAI_TCHECK(!fyai_event_loop_source_count(el));

	FYAI_TCHECK(!fyai_event_add_timer(el, BOUND_MS, 0, cb_seen, &s,
					  &timer));
	FYAI_TCHECK(!fyai_event_add_fd(el, p[0], FYAIEV_READ, cb_seen, &s,
				       &fdsrc));
	FYAI_TCHECK(fyai_event_fd_modify(timer, FYAIEV_READ) < 0);
	FYAI_TCHECK(fyai_event_fd_modify(NULL, FYAIEV_READ) < 0);
	FYAI_TCHECK(fyai_event_fd_modify(fdsrc, 0) < 0);
	FYAI_TCHECK(fyai_event_timer_rearm(fdsrc, 1, 0) < 0);
	FYAI_TCHECK(fyai_event_timer_rearm(NULL, 1, 0) < 0);
	FYAI_TCHECK(fyai_event_timer_disarm(fdsrc) < 0);
	FYAI_TCHECK(fyai_event_timer_disarm(NULL) < 0);

	/* A disarmed timer does not fire; a delay below zero is due now. */
	FYAI_TCHECK(!fyai_event_timer_disarm(timer));
	FYAI_TCHECK(!fyai_event_loop_step(el, 0));
	FYAI_TCHECK(!s.fired);
	FYAI_TCHECK(!fyai_event_timer_rearm(timer, -5, -5));
	FYAI_TCHECK(!fyai_event_loop_run_until(el, NULL, BOUND_MS));
	FYAI_TCHECK(s.fired == 1 && s.events == FYAIEV_TIMER);

	FYAI_TCHECK(fyai_event_sleep_until(NULL, 1, NULL) < 0);
	FYAI_TCHECK(!fyai_event_sleep_until(el, 0, NULL));
	FYAI_TCHECK(!fyai_event_sleep_until(el, -1, NULL));

#ifdef __linux__
	/* epoll refuses a regular file: the source is not kept. kqueue takes it. */
	{
		fd = open(fyai_test_scratch_file("evfile", NULL), O_RDONLY);

		FYAI_TCHECK(fd >= 0);
		FYAI_TCHECK(fyai_event_add_fd(el, fd, FYAIEV_READ, cb_seen, &s,
					      &fdsrc) < 0);
		FYAI_TCHECK(fyai_event_loop_source_count(el) == 2);
		close(fd);
	}
#endif
	close(p[0]);
	close(p[1]);
	cleanup(&t);
	return 0;
}

int evapi_fd_modify(void)
{
	struct fyai_event_source *src;
	struct fyai_event_loop *el;
	struct seen s = { 0 };
	struct api_test t;
	int sv[2], p[2];

	setup(&t);
	el = fyai_loop_get(t.loop);
	FYAI_TCHECK(el);
	FYAI_TCHECK(!socketpair(AF_UNIX, SOCK_STREAM, 0, sv));
	FYAI_TCHECK(!fyai_event_add_fd(el, sv[0], FYAIEV_READ, cb_seen, &s,
				       &src));
	FYAI_TCHECK(!fyai_event_loop_step(el, 0));
	FYAI_TCHECK(!fyai_event_fd_modify(src, FYAIEV_WRITE));
	FYAI_TCHECK(fyai_event_loop_step(el, BOUND_MS) == 1);
	FYAI_TCHECK(s.events == FYAIEV_WRITE);
	FYAI_TCHECK(!fyai_event_fd_modify(src, FYAIEV_READ));
	FYAI_TCHECK(write(sv[1], "x", 1) == 1);
	FYAI_TCHECK(fyai_event_loop_step(el, BOUND_MS) == 1);
	FYAI_TCHECK(s.events == FYAIEV_READ);
	fyai_event_source_remove(src);

	/* A pipe whose reader left tells the writer: epoll an error, kqueue EOF. */
	signal(SIGPIPE, SIG_IGN);
	FYAI_TCHECK(!pipe(p));
	close(p[0]);
	FYAI_TCHECK(!fyai_event_add_fd(el, p[1], FYAIEV_WRITE, cb_seen, &s,
				       &src));
	FYAI_TCHECK(fyai_event_loop_step(el, BOUND_MS) == 1);
	FYAI_TCHECK(s.events & (FYAIEV_ERROR | FYAIEV_EOF));
	fyai_event_source_remove(src);
	close(p[1]);
	close(sv[0]);
	close(sv[1]);
	cleanup(&t);
	return 0;
}

struct nest {
	struct fyai_event_loop *el;
	volatile bool done[FYAI_EVENT_MAX_DEPTH];
	int depth;
	int refused_run;
};

static void dcb_nest(void *userdata)
{
	struct nest *n = userdata;
	int level = n->depth++;

	/* Let the run that waits for this call return. */
	if (level)
		n->done[level - 1] = true;
	if (n->depth < FYAI_EVENT_MAX_DEPTH) {
		FYAI_TCHECK(!fyai_event_defer(n->el, dcb_nest, n));
		FYAI_TCHECK(!fyai_event_loop_run_until(n->el, &n->done[level],
						       BOUND_MS));
		return;
	}
	/* This is run number MAX_DEPTH + 1. */
	n->refused_run = fyai_event_loop_run_until(n->el, NULL, 0);
}

int evapi_nesting_limit(void)
{
	struct nest n = { 0 };
	struct api_test t;

	setup(&t);
	n.el = fyai_loop_get(t.loop);
	FYAI_TCHECK(n.el);
	FYAI_TCHECK(!fyai_event_defer(n.el, dcb_nest, &n));
	FYAI_TCHECK(!fyai_event_loop_run_until(n.el, NULL, BOUND_MS));
	FYAI_TCHECK(n.depth == FYAI_EVENT_MAX_DEPTH);
	FYAI_TCHECK(n.refused_run == -1);
	/* The loop is usable after the refusal: the depth unwound. */
	FYAI_TCHECK(!fyai_event_loop_run_until(n.el, NULL, 0));
	cleanup(&t);
	return 0;
}

struct owned {
	int ran;
	int dropped;
};

static void dcb_ran(void *userdata)
{
	struct owned *o = userdata;

	o->ran++;
}

static void dcb_drop(void *userdata)
{
	struct owned *o = userdata;

	o->dropped++;
}

int evapi_defer_owned(void)
{
	struct owned ran = { 0 }, lost = { 0 }, cancelled = { 0 };
	struct fyai_event_loop *el;
	struct api_test t;

	setup(&t);
	el = fyai_event_loop_create(t.loop);
	FYAI_TCHECK(el);
	FYAI_TCHECK(!fyai_event_defer_owned(el, dcb_ran, &ran, dcb_drop));
	FYAI_TCHECK(fyai_event_loop_step(el, BOUND_MS) == 1);
	FYAI_TCHECK(ran.ran == 1 && !ran.dropped);

	FYAI_TCHECK(!fyai_event_defer_owned(el, dcb_ran, &lost, dcb_drop));
	FYAI_TCHECK(!fyai_event_defer_owned(el, dcb_ran, &cancelled, dcb_drop));
	fyai_event_defer_cancel(el, dcb_ran, &cancelled);
	fyai_event_loop_destroy(el);
	FYAI_TCHECK(!lost.ran && lost.dropped == 1);
	/* A cancel returns the data to its owner without a call. */
	FYAI_TCHECK(!cancelled.ran && !cancelled.dropped);
	cleanup(&t);
	return 0;
}
