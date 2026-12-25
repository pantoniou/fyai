/*
 * fyai_event.c - portable event-poll abstraction, backend-independent core
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#define FYAI_MODULE FYAIEM_EVENT

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <libfyaml/libfyaml-util.h>

#include "fyai_event_priv.h"
#include "fyai_loop.h"
#include "fyai.h"
#include "fyai_loop_priv.h"

/* Events dispatched per wait; a full batch simply means another pass. */
#define FYAI_EVENT_BATCH 32

/* One queued deferred callback. */
fyai_event_ms_t fyai_event_now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (fyai_event_ms_t)ts.tv_sec * 1000 +
	       (fyai_event_ms_t)(ts.tv_nsec / 1000000);
}

void fyai_event_elapsed_format(char *buf, size_t size, fyai_event_ms_t since_ms)
{
	long long secs;

	if (!size)
		return;
	buf[0] = '\0';
	if (since_ms <= 0)
		return;
	secs = (long long)(fyai_event_now_ms() - since_ms) / 1000;
	if (secs < 0)
		secs = 0;
	if (secs < 60)
		snprintf(buf, size, " %llds", secs);
	else
		snprintf(buf, size, " %lldm%02llds", secs / 60, secs % 60);
}

/* Recycling hides use-after-free from the sanitizers. */
#if defined(__SANITIZE_ADDRESS__)
#define FYAI_EVENT_POOL_OFF_DEFAULT 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define FYAI_EVENT_POOL_OFF_DEFAULT 1
#endif
#endif
#ifndef FYAI_EVENT_POOL_OFF_DEFAULT
#define FYAI_EVENT_POOL_OFF_DEFAULT 0
#endif

static bool fyai_event_pool_disabled(const struct fyai_loop *loop)
{
	const char *env;

	(void)loop;
	env = getenv("FYAI_EVENT_NO_POOL");
	if (env)
		return *env && strcmp(env, "0");
	return FYAI_EVENT_POOL_OFF_DEFAULT;
}

bool fyai_event_pool_enabled(const struct fyai_loop *loop)
{
	return !fyai_event_pool_disabled(loop);
}

void fyai_event_pool_drain(struct fyai_loop *loop)
{
	struct fyai_event_loop *el, *el_next;
	struct fyai_event_source *src, *src_next;

	if (!loop)
		return;

	for (el = loop->event_loop_pool; el; el = el_next) {
		el_next = el->pool_next;
		free(el);
	}
	loop->event_loop_pool = NULL;

	for (src = loop->event_source_pool; src; src = src_next) {
		src_next = src->next;
		free(src);
	}
	loop->event_source_pool = NULL;
}

/* Drop queued deferred work and the self-pipe. The defer source is an ordinary
 * FD source freed with the rest; only the pipe fds are ours to close. */
static void fyai_event_defer_clear(struct fyai_event_loop *el)
{
	struct fyai_defer *d;

	while (el->defer_head) {
		d = el->defer_head;
		el->defer_head = d->next;
		if (d->drop)
			d->drop(d->userdata);
		free(d);
	}
	el->defer_tail = &el->defer_head;
	el->defer_src = NULL;
	if (el->defer_pipe[0] >= 0)
		close(el->defer_pipe[0]);
	if (el->defer_pipe[1] >= 0)
		close(el->defer_pipe[1]);
	el->defer_pipe[0] = el->defer_pipe[1] = -1;
}

struct fyai_event_loop *fyai_event_loop_create(struct fyai_loop *loop)
{
	struct fyai_event_loop *el;

	el = fyai_event_pool_disabled(loop) ? NULL : loop->event_loop_pool;
	if (el) {
		loop->event_loop_pool = el->pool_next;
		memset(el, 0, sizeof(*el));
	} else {
		el = calloc(1, sizeof(*el));
		fyai_loop_error_check(loop, el, err_out, "out of memory");
	}

	el->owner = loop;
	el->backend_fd = -1;
	el->defer_pipe[0] = el->defer_pipe[1] = -1;
	el->defer_tail = &el->defer_head;
	el->wake_pipe[0] = el->wake_pipe[1] = -1;
	/* The backend reported the reason; hand the loop back to the pool. */
	if (fyai_event_backend_create(el))
		goto err_pool;

	return el;

err_pool:
	if (fyai_event_pool_disabled(loop)) {
		free(el);
	} else {
		el->pool_next = loop->event_loop_pool;
		loop->event_loop_pool = el;
	}
err_out:
	return NULL;
}

/* Count the event sources of each signal; the counts belong to the loop. */
bool fyai_event_signal_first_ref(struct fyai_loop *loop, int signo)
{
	if (signo <= 0 || signo >= NSIG)
		return false;
	return loop->signal_refs[signo]++ == 0;
}

bool fyai_event_signal_last_unref(struct fyai_loop *loop, int signo)
{
	if (signo <= 0 || signo >= NSIG || !loop->signal_refs[signo])
		return false;
	return --loop->signal_refs[signo] == 0;
}

void fyai_event_signal_forget(struct fyai_loop *loop)
{
	memset(loop->signal_refs, 0, sizeof(loop->signal_refs));
}

/* Open a self-pipe that wakes the event loop. The pipe does not contain state. */
static int fyai_event_wakepipe_open(struct fyai_event_loop *el, int fds[2])
{
	int rc, i;

	rc = pipe(fds);
	fyai_event_error_check(el, !rc, err_out, "pipe: %s", strerror(errno));
	for (i = 0; i < 2; i++) {
		(void)fcntl(fds[i], F_SETFD, FD_CLOEXEC);
		(void)fcntl(fds[i], F_SETFL, O_NONBLOCK);
	}
	return 0;

err_out:
	fds[0] = fds[1] = -1;
	return -1;
}

static void fyai_event_wakepipe_drain(int fd)
{
	char buf[64];
	ssize_t n;

	do {
		n = read(fd, buf, sizeof(buf));
	} while (n > 0 || (n < 0 && errno == EINTR));
}

/* Write one byte to wake the loop. A full pipe is already readable. */
static void fyai_event_wakepipe_poke(int fd)
{
	char b = 0;
	ssize_t n;

	if (fd < 0)
		return;
	do {
		n = write(fd, &b, 1);
	} while (n < 0 && errno == EINTR);
	(void)n;
}

/* Drain the wake pipe. The loop component contains the interrupt state. */
static enum fyai_event_action fyai_event_wake_dispatch(const struct fyai_event *ev)
{
	fyai_event_wakepipe_drain(ev->loop->wake_pipe[0]);
	/* A wait in the loop sees an interrupt only when it looks. */
	if (ev->loop->owner->interrupt_pending && ev->loop->owner->on_interrupt)
		ev->loop->owner->on_interrupt(ev->loop->owner->on_interrupt_data);
	return FYAIEA_CONTINUE;
}

/* Register the wake source for the life of the loop. */
static int fyai_event_wake_open(struct fyai_event_loop *el)
{
	int rc;

	if (!el)
		return -1;
	if (el->wake_src) {
		el->owner->interrupt_wake_fd = el->wake_pipe[1];
		return 0;
	}

	rc = fyai_event_wakepipe_open(el, el->wake_pipe);
	if (rc)
		return -1;
	rc = fyai_event_add_fd(el, el->wake_pipe[0], FYAIEV_READ,
			       fyai_event_wake_dispatch, NULL, &el->wake_src);
	if (rc) {
		close(el->wake_pipe[0]);
		close(el->wake_pipe[1]);
		el->wake_pipe[0] = el->wake_pipe[1] = -1;
		return -1;
	}
	el->owner->interrupt_wake_fd = el->wake_pipe[1];
	return 0;
}

/* Clear the handler descriptor before the loop closes it. */
static void fyai_event_wake_clear(struct fyai_event_loop *el)
{
	if (!el)
		return;
	if (el->wake_pipe[1] >= 0 &&
	    el->owner->interrupt_wake_fd == el->wake_pipe[1])
		el->owner->interrupt_wake_fd = -1;
	el->wake_src = NULL;
	if (el->wake_pipe[0] >= 0)
		close(el->wake_pipe[0]);
	if (el->wake_pipe[1] >= 0)
		close(el->wake_pipe[1]);
	el->wake_pipe[0] = el->wake_pipe[1] = -1;
}

/*
 * SIGINT starts the watchdog. SIGALRM restores the default signal actions.
 * A handler has no argument, so the loop that owns the handlers is the one
 * mutable variable of the process that they read. The state that they act on
 * is in that loop, and they compose nothing but plain actions on the stack.
 */
static struct fyai_loop *volatile fyai_signal_owner;

struct fyai_loop *fyai_event_signal_owner(void)
{
	return fyai_signal_owner;
}

void fyai_event_signal_owner_set(struct fyai_loop *loop)
{
	fyai_signal_owner = loop;
}

void fyai_event_signal_owner_release(struct fyai_loop *loop)
{
	if (fyai_signal_owner == loop && !loop->interrupt_installed &&
	    !loop->dump_armed)
		fyai_signal_owner = NULL;
}

static void fyai_interrupt_handler(int signo)
{
	struct fyai_loop *loop = fyai_signal_owner;
	int saved_errno = errno;

	(void)signo;
	if (loop) {
		loop->interrupt_pending = 1;
		loop->interrupt_seq++;
		/* Wake a blocked loop through its readable descriptor. */
		fyai_event_wakepipe_poke((int)loop->interrupt_wake_fd);
		(void)setitimer(ITIMER_REAL, &loop->interrupt_arm, NULL);
	}
	errno = saved_errno;
}

static void fyai_interrupt_watchdog(int signo)
{
	struct fyai_loop *loop = fyai_signal_owner;
	struct sigaction dfl = { .sa_handler = SIG_DFL };
	sigset_t terminating;
	int saved_errno = errno;

	(void)signo;
	if (loop) {
		loop->interrupt_escalated = 1;
		(void)sigaction(SIGINT, &dfl, NULL);
		(void)sigaction(SIGTERM, &dfl, NULL);
		(void)sigemptyset(&terminating);
		(void)sigaddset(&terminating, SIGINT);
		(void)sigaddset(&terminating, SIGTERM);
		(void)sigprocmask(SIG_UNBLOCK, &terminating, NULL);
	}
	errno = saved_errno;
}

/* Stop the watchdog and restore graceful SIGINT handling. */
void fyai_event_interrupt_ack(struct fyai_loop *loop)
{
	struct sigaction sa = { .sa_handler = fyai_interrupt_handler,
				.sa_flags = SA_RESTART };
	struct itimerval off;
	sigset_t mask;

	if (!loop)
		return;
	memset(&off, 0, sizeof(off));
	(void)setitimer(ITIMER_REAL, &off, NULL);
	if (!loop->interrupt_escalated)
		return;
	loop->interrupt_escalated = 0;

	/* SIGTERM remains blocked for its signalfd source. */
	(void)sigemptyset(&sa.sa_mask);
	(void)sigaction(SIGINT, &sa, NULL);
	sigemptyset(&mask);
	sigaddset(&mask, SIGTERM);
	(void)sigprocmask(SIG_BLOCK, &mask, NULL);
}

int fyai_event_interrupt_open(struct fyai_loop *loop, unsigned int watchdog_ms)
{
	struct sigaction sa, alarm_sa;
	sigset_t sigint_only;
	int rc;

	if (!loop)
		return -1;

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = fyai_interrupt_handler;
	sigemptyset(&sa.sa_mask);
	/* The wake descriptor, not EINTR, ends the wait. */
	sa.sa_flags = SA_RESTART;

	memset(&alarm_sa, 0, sizeof(alarm_sa));
	alarm_sa.sa_handler = fyai_interrupt_watchdog;
	sigemptyset(&alarm_sa.sa_mask);
	alarm_sa.sa_flags = SA_RESTART;

	memset(&loop->interrupt_arm, 0, sizeof(loop->interrupt_arm));
	loop->interrupt_arm.it_value.tv_usec = (suseconds_t)watchdog_ms * 1000;

	rc = fyai_event_wake_open(fyai_loop_get(loop));
	if (rc)
		return -1;

	fyai_signal_owner = loop;
	loop->interrupt_escalated = 0;

	rc = sigaction(SIGINT, &sa, &loop->interrupt_prev_int);
	fyai_loop_error_check(loop, !rc, err_out,
			      "could not install the interrupt handler");
	rc = sigaction(SIGALRM, &alarm_sa, &loop->interrupt_prev_alrm);
	fyai_loop_error_check(loop, !rc, err_restore_int,
			      "could not install the interrupt watchdog handler");
	loop->interrupt_installed = true;

	/* SIGINT must stay unblocked, or the handler never runs. */
	sigemptyset(&sigint_only);
	sigaddset(&sigint_only, SIGINT);
	return sigprocmask(SIG_UNBLOCK, &sigint_only, NULL);

err_restore_int:
	(void)sigaction(SIGINT, &loop->interrupt_prev_int, NULL);
err_out:
	fyai_event_signal_owner_release(loop);
	return -1;
}

/* Restore interrupt handlers before their loop component is destroyed. */
void fyai_event_interrupt_close(struct fyai_loop *loop)
{
	struct itimerval off;

	/* The handlers are the ones of the loop that installed them. */
	if (!loop || !loop->interrupt_installed || fyai_signal_owner != loop)
		return;
	memset(&off, 0, sizeof(off));
	(void)setitimer(ITIMER_REAL, &off, NULL);
	(void)sigaction(SIGINT, &loop->interrupt_prev_int, NULL);
	(void)sigaction(SIGALRM, &loop->interrupt_prev_alrm, NULL);
	loop->interrupt_installed = false;
	loop->interrupt_escalated = 0;
	fyai_event_signal_owner_release(loop);
}

/* Return true after the watchdog restores the default signal actions. */
bool fyai_event_interrupt_escalated(void)
{
	struct fyai_loop *loop = fyai_signal_owner;

	return loop && loop->interrupt_escalated != 0;
}

/* The one application loop, created on demand and owned by @loop. */
struct fyai_event_loop *fyai_loop_get(struct fyai_loop *loop)
{
	if (!loop)
		return NULL;
	if (!loop->el)
		loop->el = fyai_event_loop_create(loop);
	return loop->el;
}

/* Abandon the inherited loop in a freshly forked child. */
void fyai_loop_abandon(struct fyai_loop *loop)
{
	struct fyai_event_loop *el;
	struct fyai_event_source *src, *next;
	size_t i;

	if (!loop)
		return;
	/* The child has no handler for the dump of the loop of its parent. */
	fyai_event_dump_close(loop);
	for (i = 0; i < ARRAY_SIZE(loop->signal_src); i++)
		loop->signal_src[i] = NULL;
	/* The parent closes its diagnostic copy. */
	loop->dump_fd = -1;
	if (!loop->el)
		return;

	el = loop->el;
	loop->el = NULL;

	fyai_event_defer_clear(el);
	fyai_event_wake_clear(el);
	for (src = el->sources; src; src = next) {
		next = src->next;
		/* Helper descriptors (timerfd/signalfd/pidfd) are ours; a
		 * watched fd belongs to the caller and is left alone. */
		if (src->kind != FYAIEK_FD && src->fd >= 0)
			close(src->fd);
		/* Restore signal actions before the child calls exec. */
		if (src->kind == FYAIEK_SIGNAL && src->saved_valid)
			(void)sigaction(src->signo, &src->saved_sa, NULL);
		free(src);
	}
	/* signalfd requires blocked signals. They are application-loop state,
	 * not part of the execution environment inherited by a tool child. */
	fyai_loop_restore_signal_mask(loop);
	fyai_event_signal_forget(loop);
	fyai_event_backend_abandon(el);
	free(el);
}

/*
 * A write that fails with EPIPE while SIGPIPE is blocked leaves SIGPIPE
 * pending. The writer handled the failure, but the default action of the
 * pending signal ends the process when the signal is unblocked. A pending
 * SIGPIPE is blocked, thus sigwait() returns at once.
 */
void fyai_event_sigpipe_discard(void)
{
	sigset_t pipe_set, pending;
	int signo;

	if (sigpending(&pending) || !sigismember(&pending, SIGPIPE))
		return;
	sigemptyset(&pipe_set);
	sigaddset(&pipe_set, SIGPIPE);
	(void)sigwait(&pipe_set, &signo);
}

void fyai_loop_restore_signal_mask(const struct fyai_loop *loop)
{
	if (!loop || !loop->signal_mask_valid)
		return;
	if (!sigismember(&loop->signal_mask, SIGPIPE))
		fyai_event_sigpipe_discard();
	(void)sigprocmask(SIG_SETMASK, &loop->signal_mask, NULL);
}

void fyai_loop_init(struct fyai_loop *loop, struct fyai_diag *diag)
{
	memset(loop, 0, sizeof(*loop));
	loop->diag = diag;
	loop->dump_fd = -1;
	loop->interrupt_wake_fd = -1;
	loop->dump_out_fd = -1;
}

void fyai_loop_release(struct fyai_loop *loop)
{
	if (!loop)
		return;
	fyai_event_interrupt_close(loop);
	/* Destroy the loop after every borrower has dropped its sources. */
	if (loop->el) {
		fyai_event_loop_destroy(loop->el);
		loop->el = NULL;
	}
	fyai_event_pool_drain(loop);
	/* A signal after this point must not walk what was just freed. */
	fyai_event_dump_close(loop);
	loop->on_interrupt = NULL;
	loop->on_interrupt_data = NULL;
}

void fyai_loop_cleanup(struct fyai_loop *loop)
{
	if (!loop)
		return;
	fyai_loop_release(loop);
	if (loop->dump_fd >= 0) {
		close(loop->dump_fd);
		loop->dump_fd = -1;
	}
	free(loop->dump_dir);
	free(loop->dump_file);
	loop->dump_dir = loop->dump_file = NULL;
}

void fyai_loop_reset_interrupt(struct fyai_loop *loop)
{
	if (!loop)
		return;
	loop->interrupt_pending = 0;
	loop->interrupt_seq = 0;
	loop->interrupt_seen = 0;
	loop->terminate_pending = false;
	loop->terminate_signo = 0;
}

void fyai_event_loop_destroy(struct fyai_event_loop *el)
{
	struct fyai_event_source *src, *next;

	if (!el)
		return;

	/* Disarm every surviving source before tearing the backend down. The
	 * defer source is disarmed here, so clear its pipe only afterwards. */
	for (src = el->sources; src; src = next) {
		next = src->next;
		fyai_event_backend_disarm(src);
		if (fyai_event_pool_disabled(el->owner)) {
			free(src);
			continue;
		}
		src->next = el->owner->event_source_pool;
		el->owner->event_source_pool = src;
	}
	el->sources = NULL;
	el->source_count = 0;
	fyai_event_defer_clear(el);
	fyai_event_wake_clear(el);

	fyai_event_backend_destroy(el);

	if (fyai_event_pool_disabled(el->owner)) {
		free(el);
		return;
	}
	el->pool_next = el->owner->event_loop_pool;
	el->owner->event_loop_pool = el;
}

unsigned int fyai_event_loop_source_count(const struct fyai_event_loop *el)
{
	return el ? el->source_count : 0;
}

void fyai_event_prepare(struct fyai_event *ev, struct fyai_event_source *src,
			unsigned int events)
{
	memset(ev, 0, sizeof(*ev));
	ev->loop = src->loop;
	ev->src = src;
	ev->userdata = src->userdata;
	ev->kind = src->kind;
	ev->events = events;
	ev->fd = src->kind == FYAIEK_FD ? src->fd : -1;
	ev->signo = src->signo;
	ev->pid = src->pid;
	ev->status = src->status;
	ev->count = 1;
}

int fyai_event_child_try_reap(struct fyai_event_source *src)
{
	pid_t rc;

	if (src->reaped)
		return 1;

	do {
		rc = waitpid(src->pid, &src->status, WNOHANG);
	} while (rc < 0 && errno == EINTR);

	if (rc == src->pid) {
		src->reaped = true;
		return 1;
	}
	if (!rc)
		return 0;
	/* ECHILD means somebody else already reaped it, or it was never ours. */
	if (errno == ECHILD) {
		src->status = 0;
		src->reaped = true;
		return 1;
	}
	return -1;
}

/* Allocate, link and arm a source. */
static int fyai_event_source_add(struct fyai_event_loop *el,
				 enum fyai_event_kind kind,
				 fyai_event_cb cb, void *userdata,
				 struct fyai_event_source **srcp)
{
	struct fyai_event_source *src;

	if (srcp)
		*srcp = NULL;

	if (!el)
		return -1;
	fyai_event_error_check(el, cb, err_out,
			 "event source needs a callback");

	src = fyai_event_pool_disabled(el->owner) ? NULL :
		el->owner->event_source_pool;
	if (src) {
		el->owner->event_source_pool = src->next;
		memset(src, 0, sizeof(*src));
	} else {
		src = calloc(1, sizeof(*src));
		fyai_event_error_check(el, src, err_out, "out of memory");
	}

	src->loop = el;
	src->kind = kind;
	src->cb = cb;
	src->userdata = userdata;
	src->fd = -1;
	src->signo = -1;
	src->pid = -1;

	src->next = el->sources;
	el->sources = src;
	el->source_count++;

	if (srcp)
		*srcp = src;
	return 0;

err_out:
	return -1;
}

/* Unlink and free @src; the backend must already have been disarmed. */
static void fyai_event_source_unlink(struct fyai_event_source *src)
{
	struct fyai_event_loop *el = src->loop;
	struct fyai_event_source **pp;

	for (pp = &el->sources; *pp; pp = &(*pp)->next) {
		if (*pp == src) {
			*pp = src->next;
			el->source_count--;
			break;
		}
	}
	if (fyai_event_pool_disabled(el->owner)) {
		free(src);
		return;
	}
	src->next = el->owner->event_source_pool;
	el->owner->event_source_pool = src;
}

/* Release a source that failed to arm. */
static void fyai_event_source_drop(struct fyai_event_source *src)
{
	fyai_event_backend_disarm(src);
	fyai_event_source_unlink(src);
}

/* Drop every source flagged during dispatch. */
static void fyai_event_reap_removed(struct fyai_event_loop *el)
{
	struct fyai_event_source *src, *next;

	if (!el->has_removed)
		return;

	for (src = el->sources; src; src = next) {
		next = src->next;
		if (src->removed) {
			fyai_event_backend_disarm(src);
			fyai_event_source_unlink(src);
		}
	}
	el->has_removed = false;
}

void fyai_event_source_remove(struct fyai_event_source *src)
{
	struct fyai_event_source *timer;
	struct fyai_event_loop *el;

	if (!src || src->removed)
		return;

	el = src->loop;

	/* The escalation timer points at its child source. Remove the timer
	 * first, so that it cannot fire into the freed child source. */
	if (src->kind == FYAIEK_CHILD && src->term.active && src->term.timer) {
		timer = src->term.timer;
		src->term.timer = NULL;
		fyai_event_source_remove(timer);
	}

	/* Withdraw from the kernel now, always. */
	fyai_event_backend_disarm(src);

	/* Removing a source from inside its own callback is legitimate and common (a
	 * pipe hits EOF and unregisters itself). */
	if (el->dispatch_depth) {
		src->removed = true;
		el->has_removed = true;
		return;
	}

	fyai_event_source_unlink(src);
}

int fyai_event_add_fd(struct fyai_event_loop *el, int fd, unsigned int events,
		      fyai_event_cb cb, void *userdata,
		      struct fyai_event_source **srcp)
{
	struct fyai_event_source *src;

	if (!el)
		return -1;
	fyai_event_error_check(el, fd >= 0, err_out, "invalid descriptor");
	fyai_event_error_check(el, events & (FYAIEV_READ | FYAIEV_WRITE), err_out,
			 "descriptor source needs READ or WRITE");

	if (fyai_event_source_add(el, FYAIEK_FD, cb, userdata, &src))
		goto err_out;

	src->fd = fd;
	src->events = events;

	/* The backend reported why; undo whatever it managed to acquire. */
	if (fyai_event_backend_arm(src)) {
		fyai_event_source_drop(src);
		goto err_out;
	}
	if (srcp)
		*srcp = src;
	return 0;

err_out:
	return -1;
}

int fyai_event_fd_modify(struct fyai_event_source *src, unsigned int events)
{
	unsigned int prev;

	if (!src || src->kind != FYAIEK_FD)
		return -1;
	fyai_event_error_check(src->loop,
			 events & (FYAIEV_READ | FYAIEV_WRITE), err_out,
			 "descriptor source needs READ or WRITE");

	prev = src->events;
	src->events = events;
	if (fyai_event_backend_arm(src)) {
		src->events = prev;
		goto err_out;
	}
	return 0;

err_out:
	return -1;
}

static struct fyai_event_track *
fyai_event_track_start(struct fyai_event_loop *el,
		       enum fyai_event_track_type type,
		       const struct fyai_event_source *src,
		       uintptr_t cb, void *userdata, unsigned int events)
{
	struct fyai_event_track *track;

	if (el->active_count >= FYAI_EVENT_TRACK_MAX)
		return NULL;

	track = &el->active[el->active_count++];
	memset(track, 0, sizeof(*track));
	track->type = type;
	track->src = src;
	track->cb = cb;
	track->userdata = userdata;
	track->events = events;
	track->fd = -1;
	if (src) {
		track->kind = src->kind;
		track->fd = src->fd;
		track->pid = src->pid;
	}
	track->started_ms = fyai_event_now_ms();
	return track;
}

static void fyai_event_track_finish(struct fyai_event_loop *el,
				    struct fyai_event_track *track)
{
	fyai_event_ms_t now;

	if (!track)
		return;

	now = fyai_event_now_ms();
	track->elapsed_ms = now - track->started_ms;
	if (!el->callback_count ||
	    track->elapsed_ms > el->longest.elapsed_ms)
		el->longest = *track;
	el->callback_count++;
	el->active_count--;
}

static enum fyai_event_action
fyai_event_defer_dispatch(const struct fyai_event *ev)
{
	struct fyai_event_loop *el = ev->loop;
	struct fyai_defer *batch, *d, *next;
	struct fyai_event_track *track;

	fyai_event_wakepipe_drain(el->defer_pipe[0]);

	/* Run the entry batch. Run new deferred work on the next iteration. */
	batch = el->defer_head;
	el->defer_head = NULL;
	el->defer_tail = &el->defer_head;

	for (d = batch; d; d = next) {
		next = d->next;
		track = fyai_event_track_start(el, FYAIET_DEFER, NULL,
					       (uintptr_t)d->cb, d->userdata, 0);
		d->cb(d->userdata);
		fyai_event_track_finish(el, track);
		free(d);
	}

	/* Nothing re-queued: withdraw until the next defer, so an idle loop is
	 * not held awake by this source. */
	if (!el->defer_head && el->defer_src) {
		fyai_event_source_remove(el->defer_src);
		el->defer_src = NULL;
	}
	return FYAIEA_CONTINUE;
}

int fyai_event_defer(struct fyai_event_loop *el, fyai_event_defer_cb cb,
		     void *userdata)
{
	return fyai_event_defer_owned(el, cb, userdata, NULL);
}

int fyai_event_defer_owned(struct fyai_event_loop *el, fyai_event_defer_cb cb,
			   void *userdata, fyai_event_defer_cb drop)
{
	struct fyai_defer *d;
	bool was_empty;
	int rc;

	if (!el)
		return -1;
	fyai_event_error_check(el, cb, err_out, "deferred work needs a callback");

	if (el->defer_pipe[0] < 0 &&
	    fyai_event_wakepipe_open(el, el->defer_pipe))
		goto err_out;

	/* An identical pending item already covers this wakeup. */
	for (d = el->defer_head; d; d = d->next)
		if (d->cb == cb && d->userdata == userdata)
			return 0;

	d = calloc(1, sizeof(*d));
	fyai_event_error_check(el, d, err_out, "out of memory");
	d->cb = cb;
	d->userdata = userdata;
	d->drop = drop;

	was_empty = el->defer_head == NULL;
	*el->defer_tail = d;
	el->defer_tail = &d->next;

	/* Register the wakeup source lazily on the empty -> pending edge. */
	if (was_empty && !el->defer_src) {
		rc = fyai_event_add_fd(el, el->defer_pipe[0], FYAIEV_READ,
				       fyai_event_defer_dispatch, NULL,
				       &el->defer_src);
		fyai_event_error_check(el, !rc, err_dequeue,
				 "could not register the deferred-work source");
	}
	if (was_empty)
		fyai_event_wakepipe_poke(el->defer_pipe[1]);
	return 0;

err_dequeue:
	el->defer_head = NULL;
	el->defer_tail = &el->defer_head;
	free(d);
err_out:
	return -1;
}

void fyai_event_defer_cancel(struct fyai_event_loop *el,
			     fyai_event_defer_cb cb, void *userdata)
{
	struct fyai_defer **pp, *d;

	if (!el)
		return;

	/* Drop every match; coalescing keeps that to at most one. A callback in
	 * flight this iteration was spliced off the queue and is not seen here. */
	pp = &el->defer_head;
	while ((d = *pp)) {
		if (d->cb == cb && d->userdata == userdata) {
			*pp = d->next;
			free(d);
			continue;
		}
		pp = &d->next;
	}
	el->defer_tail = pp;

	/* Withdraw the wakeup source once nothing is pending. */
	if (!el->defer_head && el->defer_src) {
		fyai_event_source_remove(el->defer_src);
		el->defer_src = NULL;
	}
}

int fyai_event_add_timer(struct fyai_event_loop *el, fyai_event_ms_t first_ms,
			 fyai_event_ms_t interval_ms, fyai_event_cb cb,
			 void *userdata, struct fyai_event_source **srcp)
{
	struct fyai_event_source *src;

	if (fyai_event_source_add(el, FYAIEK_TIMER, cb, userdata, &src))
		return -1;

	if (first_ms < 0)
		first_ms = 0;
	src->interval_ms = interval_ms > 0 ? interval_ms : 0;
	src->oneshot = interval_ms <= 0;
	src->deadline_ms = fyai_event_now_ms() + first_ms;
	src->arm_gen++;

	if (fyai_event_backend_arm(src)) {
		fyai_event_source_drop(src);
		return -1;
	}
	if (srcp)
		*srcp = src;
	return 0;
}

int fyai_event_timer_rearm(struct fyai_event_source *src,
			   fyai_event_ms_t first_ms, fyai_event_ms_t interval_ms)
{
	if (!src || src->kind != FYAIEK_TIMER)
		return -1;

	if (first_ms < 0)
		first_ms = 0;
	src->interval_ms = interval_ms > 0 ? interval_ms : 0;
	src->oneshot = interval_ms <= 0;
	src->deadline_ms = fyai_event_now_ms() + first_ms;
	src->arm_gen++;
	return fyai_event_backend_arm(src);
}

int fyai_event_timer_disarm(struct fyai_event_source *src)
{
	if (!src || src->kind != FYAIEK_TIMER)
		return -1;

	src->deadline_ms = 0;
	return fyai_event_backend_disarm(src);
}

static enum fyai_event_action fyai_event_sleep_cb(const struct fyai_event *ev)
{
	(void)ev;
	return FYAIEA_STOP;
}

int fyai_event_sleep_until(struct fyai_event_loop *el, fyai_event_ms_t ms,
			   const volatile bool *done)
{
	struct fyai_event_source *src = NULL;
	int rc;

	if (!el)
		return -1;
	if (ms <= 0 || (done && *done))
		return 0;

	/* A timer source rather than a bare run_until timeout. */
	rc = fyai_event_add_timer(el, ms, 0, fyai_event_sleep_cb, NULL, &src);
	if (rc)
		return -1;

	rc = fyai_event_loop_run_until(el, done, ms);
	fyai_event_source_remove(src);
	return rc;
}

int fyai_event_add_signal(struct fyai_event_loop *el, int signo,
			  fyai_event_cb cb, void *userdata,
			  struct fyai_event_source **srcp)
{
	struct fyai_event_source *src;

	if (!el)
		return -1;
	fyai_event_error_check(el, signo > 0 && signo < NSIG, err_out,
			 "invalid signal %d", signo);

	if (fyai_event_source_add(el, FYAIEK_SIGNAL, cb, userdata, &src))
		goto err_out;

	src->signo = signo;

	if (fyai_event_backend_arm(src)) {
		fyai_event_source_drop(src);
		goto err_out;
	}
	if (srcp)
		*srcp = src;
	return 0;

err_out:
	return -1;
}

int fyai_event_add_child(struct fyai_event_loop *el, pid_t pid,
			 fyai_event_cb cb, void *userdata,
			 struct fyai_event_source **srcp)
{
	struct fyai_event_source *src;

	if (!el)
		return -1;
	fyai_event_error_check(el, pid > 0, err_out,
			 "invalid pid %ld", (long)pid);

	if (fyai_event_source_add(el, FYAIEK_CHILD, cb, userdata, &src))
		goto err_out;

	src->pid = pid;
	src->oneshot = true;

	if (fyai_event_backend_arm(src)) {
		fyai_event_source_drop(src);
		goto err_out;
	}
	if (srcp)
		*srcp = src;
	return 0;

err_out:
	return -1;
}

/* Escalating child shutdown as loop state rather than a sequence of waits. */
/* Enter @t->stage, skipping any stage whose budget is zero. */
static void fyai_event_term_enter(struct fyai_event_source *child)
{
	static const int stage_sig[] = { 0, SIGTERM, SIGKILL };
	struct fyai_event_term *t = &child->term;

	while (t->stage < ARRAY_SIZE(stage_sig)) {
		if (stage_sig[t->stage]) {
			/* Signal the group, or use the PID before group creation. */
			if (!t->group ||
			    (fyai_kill_group(child->pid, stage_sig[t->stage]) &&
			     errno == ESRCH))
				kill(child->pid, stage_sig[t->stage]);
		}

		if (t->stage >= ARRAY_SIZE(t->stage_ms)) {
			fyai_event_timer_disarm(t->timer);
			return;
		}
		if (t->stage_ms[t->stage] > 0) {
			fyai_event_timer_rearm(t->timer,
					       t->stage_ms[t->stage], 0);
			return;
		}
		t->stage++;
	}
}

static enum fyai_event_action fyai_event_term_timeout(const struct fyai_event *ev)
{
	struct fyai_event_source *child = ev->userdata;

	/* This stage's budget is spent; escalate. */
	child->term.stage++;
	fyai_event_term_enter(child);
	return FYAIEA_CONTINUE;
}

static enum fyai_event_action fyai_event_term_exited(const struct fyai_event *ev)
{
	struct fyai_event_term *t = &ev->src->term;
	struct fyai_event copy = *ev;

	/* Stop all remaining processes in the child group. */
	if (t->group)
		fyai_kill_group(ev->src->pid, SIGKILL);

	/* The ladder is over; retire the timer before the child source goes. */
	fyai_event_source_remove(t->timer);
	t->timer = NULL;

	if (!t->cb)
		return FYAIEA_STOP;

	copy.userdata = t->userdata;
	return t->cb(&copy);
}

static int fyai_event_add_child_terminate_full(struct fyai_event_loop *el,
					      pid_t pid,
					      fyai_event_ms_t grace_ms,
					      fyai_event_ms_t term_ms,
					      fyai_event_cb cb, void *userdata,
					      bool group,
					      struct fyai_event_source **srcp)
{
	struct fyai_event_source *child, *timer;
	struct fyai_event_term *t;

	if (srcp)
		*srcp = NULL;
	if (!el || pid <= 0)
		return -1;

	if (fyai_event_add_child(el, pid, fyai_event_term_exited, NULL, &child))
		return -1;

	t = &child->term;
	t->active = true;
	t->stage_ms[0] = grace_ms > 0 ? grace_ms : 0;
	t->stage_ms[1] = term_ms > 0 ? term_ms : 0;
	t->cb = cb;
	t->userdata = userdata;
	t->group = group;

	/* The timer is created armed; disarm it immediately so entering the first
	 * stage decides the real deadline (or skips the wait entirely). */
	if (fyai_event_add_timer(el, 0, 0, fyai_event_term_timeout, child,
				 &timer)) {
		fyai_event_source_remove(child);
		return -1;
	}
	fyai_event_timer_disarm(timer);
	t->timer = timer;

	fyai_event_term_enter(child);

	if (srcp)
		*srcp = child;
	return 0;
}

int fyai_event_add_child_terminate(struct fyai_event_loop *el, pid_t pid,
				   fyai_event_ms_t grace_ms,
				   fyai_event_ms_t term_ms,
				   fyai_event_cb cb, void *userdata,
				   struct fyai_event_source **srcp)
{
	return fyai_event_add_child_terminate_full(el, pid, grace_ms, term_ms,
						   cb, userdata, false, srcp);
}

int fyai_event_add_child_terminate_group(struct fyai_event_loop *el, pid_t pid,
					 fyai_event_ms_t grace_ms,
					 fyai_event_ms_t term_ms,
					 fyai_event_cb cb, void *userdata,
					 struct fyai_event_source **srcp)
{
	return fyai_event_add_child_terminate_full(el, pid, grace_ms, term_ms,
						   cb, userdata, true, srcp);
}

struct fyai_event_child_wait {
	volatile bool exited;
	int status;
};

static enum fyai_event_action fyai_event_child_waited(const struct fyai_event *ev)
{
	struct fyai_event_child_wait *cw = ev->userdata;

	cw->exited = true;
	cw->status = ev->status;
	return FYAIEA_STOP;
}

static int fyai_event_child_terminate_sync(struct fyai_event_loop *el, pid_t pid,
					   fyai_event_ms_t grace_ms,
					   fyai_event_ms_t term_ms,
					   bool group, int *statusp)
{
	struct fyai_event_child_wait cw;
	int rc;

	cw.exited = false;
	cw.status = 0;

	rc = fyai_event_add_child_terminate_full(el, pid, grace_ms, term_ms,
						 fyai_event_child_waited, &cw,
						 group, NULL);
	if (rc)
		return -1;

	/* Unbounded: the ladder ends in SIGKILL, so the child is guaranteed to go. */
	if (fyai_event_loop_run_until(el, &cw.exited, -1) || !cw.exited)
		return -1;

	if (statusp)
		*statusp = cw.status;
	return 0;
}

int fyai_event_child_terminate(struct fyai_event_loop *el, pid_t pid,
			       fyai_event_ms_t grace_ms, fyai_event_ms_t term_ms,
			       int *statusp)
{
	return fyai_event_child_terminate_sync(el, pid, grace_ms, term_ms,
					       false, statusp);
}

int fyai_event_child_terminate_group(struct fyai_event_loop *el, pid_t pid,
				     fyai_event_ms_t grace_ms,
				     fyai_event_ms_t term_ms, int *statusp)
{
	return fyai_event_child_terminate_sync(el, pid, grace_ms, term_ms,
					       true, statusp);
}

/* Return the delay to the next timer, or -1 if no timer is armed. */
static fyai_event_ms_t fyai_event_next_timer_ms(const struct fyai_event_loop *el)
{
	const struct fyai_event_source *src;
	fyai_event_ms_t now, best, rel;

	now = fyai_event_now_ms();
	best = -1;
	for (src = el->sources; src; src = src->next) {
		if (src->kind != FYAIEK_TIMER || src->removed || !src->armed)
			continue;
		rel = src->deadline_ms - now;
		if (rel < 0)
			rel = 0;
		if (best < 0 || rel < best)
			best = rel;
	}
	return best;
}

/* Bound @wait_ms by the earliest armed timer deadline. */
static fyai_event_ms_t fyai_event_wait_bound(const struct fyai_event_loop *el,
					     fyai_event_ms_t wait_ms)
{
	fyai_event_ms_t timer_ms = fyai_event_next_timer_ms(el);

	if (timer_ms < 0)
		return wait_ms;
	if (wait_ms < 0 || timer_ms < wait_ms)
		return timer_ms;
	return wait_ms;
}

/* Rebuild backend registrations for overdue armed timers. */
static void fyai_event_timers_repair(struct fyai_event_loop *el)
{
	struct fyai_event_source *src;
	fyai_event_ms_t now = fyai_event_now_ms();

	for (src = el->sources; src; src = src->next) {
		if (src->kind != FYAIEK_TIMER || src->removed || !src->armed)
			continue;
		if (src->deadline_ms + FYAI_EVENT_TIMER_REPAIR_MS > now)
			continue;
		fyai_event_backend_disarm(src);
		if (fyai_event_backend_arm(src))
			continue;
		fyai_diag_type(el->owner->diag, FYAIET_DEBUG,
			       "repaired a lost timer registration, %lld ms overdue",
			       (long long)(now - src->deadline_ms));
	}
}

/* Dispatch one batch. */
static int fyai_event_dispatch(struct fyai_event_loop *el,
			       struct fyai_event *evs, int n)
{
	enum fyai_event_action action;
	struct fyai_event_source *src;
	struct fyai_event_track *track;
	fyai_event_ms_t now, late;
	unsigned int arm_gen;
	int i, ran;

	el->dispatch_depth++;
	ran = 0;

	for (i = 0; i < n; i++) {
		src = evs[i].src;

		/* Removed earlier in this same pass - do not call into it. */
		if (src->removed)
			continue;

		evs[i].status = src->status;
		arm_gen = src->arm_gen;
		track = fyai_event_track_start(el, FYAIET_EVENT, src,
					       (uintptr_t)src->cb,
					       src->userdata, evs[i].events);
		/* A child status is consumable only once. Withdraw the source before
		 * its callback can enter a nested loop and collect it again. Keep the
		 * allocation until the outermost dispatch returns. */
		if (src->oneshot && src->kind == FYAIEK_CHILD) {
			fyai_event_backend_disarm(src);
			src->removed = true;
			el->has_removed = true;
		}
		action = src->cb(&evs[i]);
		ran++;
		fyai_event_track_finish(el, track);

		/* A one-shot source is spent once it has fired. */
		if (!src->removed && src->oneshot) {
			if (src->kind == FYAIEK_TIMER &&
			    src->arm_gen == arm_gen) {
				/* Preserve a callback's rearm. */
				fyai_event_backend_disarm(src);
			}
		}

		/* Keep the deadline in step with a repeating backend timer. */
		if (!src->removed && !src->oneshot &&
		    src->kind == FYAIEK_TIMER && src->interval_ms > 0 &&
		    src->arm_gen == arm_gen) {
			now = fyai_event_now_ms();
			if (src->deadline_ms <= now) {
				late = now - src->deadline_ms;
				src->deadline_ms += src->interval_ms *
					(late / src->interval_ms + 1);
			}
		}

		/* Dispatch all ready events before the loop stops. */
		if (action == FYAIEA_STOP || action == FYAIEA_ABORT)
			el->stop[el->depth - 1] = true;
		if (action == FYAIEA_ABORT)
			el->abort[el->depth - 1] = true;
	}

	el->dispatch_depth--;
	if (!el->dispatch_depth)
		fyai_event_reap_removed(el);
	return ran;
}

int fyai_event_loop_step(struct fyai_event_loop *el, fyai_event_ms_t timeout_ms)
{
	struct fyai_event evs[FYAI_EVENT_BATCH];
	bool own_depth;
	int n, ran;

	if (!el)
		return -1;
	fyai_event_error_check(el, el->depth < FYAI_EVENT_MAX_DEPTH, err_out,
			 "event loop nested too deeply");

	/* step() may be called directly or from within run_until(). */
	own_depth = !el->dispatch_depth;
	if (own_depth) {
		el->stop[el->depth] = false;
		el->abort[el->depth] = false;
		el->depth++;
	}

	n = fyai_event_backend_wait(el, fyai_event_wait_bound(el, timeout_ms),
				    evs, FYAI_EVENT_BATCH);
	if (n < 0) {
		if (own_depth)
			el->depth--;
		return -1;
	}
	if (!n)
		fyai_event_timers_repair(el);

	ran = n ? fyai_event_dispatch(el, evs, n) : 0;

	if (own_depth)
		el->depth--;
	return ran;

err_out:
	return -1;
}

int fyai_event_loop_run_until(struct fyai_event_loop *el,
			      const volatile bool *done,
			      fyai_event_ms_t timeout_ms)
{
	struct fyai_event evs[FYAI_EVENT_BATCH];
	fyai_event_ms_t deadline, now, wait_ms;
	unsigned int level;
	int n, rc;

	if (!el)
		return -1;
	fyai_event_error_check(el, el->depth < FYAI_EVENT_MAX_DEPTH, err_out,
			 "event loop nested too deeply");

	level = el->depth;
	el->stop[level] = false;
	el->abort[level] = false;
	el->depth++;

	deadline = timeout_ms >= 0 ? fyai_event_now_ms() + timeout_ms : -1;
	rc = 0;

	for (;;) {
		if (done && *done)
			break;
		if (el->stop[level])
			break;
		/* Nothing left to wait on. */
		if (!el->source_count)
			break;

		wait_ms = -1;
		if (deadline >= 0) {
			now = fyai_event_now_ms();
			if (now >= deadline)
				break;
			wait_ms = deadline - now;
		}

		n = fyai_event_backend_wait(el,
					    fyai_event_wait_bound(el, wait_ms),
					    evs, FYAI_EVENT_BATCH);
		if (n < 0) {
			rc = -1;
			break;
		}
		if (!n) {		/* timeout or EINTR: re-check above */
			fyai_event_timers_repair(el);
			continue;
		}

		fyai_event_dispatch(el, evs, n);
	}

	if (el->abort[level])
		rc = -1;

	el->depth--;
	return rc;

err_out:
	return -1;
}

struct fyai_loop *fyai_loop_create(struct fyai_diag *diag)
{
	struct fyai_loop *loop;

	loop = malloc(sizeof(*loop));
	if (!loop)
		return NULL;
	fyai_loop_init(loop, diag);
	return loop;
}

void fyai_loop_destroy(struct fyai_loop *loop)
{
	if (!loop)
		return;
	fyai_loop_cleanup(loop);
	free(loop);
}

struct fyai_event_loop *fyai_loop_peek(const struct fyai_loop *loop)
{
	return loop ? loop->el : NULL;
}

void fyai_loop_set_interrupt_hook(struct fyai_loop *loop,
				  void (*fn)(void *data), void *data)
{
	loop->on_interrupt = fn;
	loop->on_interrupt_data = data;
}

bool fyai_loop_interrupted(const struct fyai_loop *loop)
{
	return loop && loop->interrupt_pending;
}

void fyai_loop_set_interrupted(struct fyai_loop *loop, bool on)
{
	loop->interrupt_pending = on;
}

bool fyai_loop_take_interrupt_edge(struct fyai_loop *loop)
{
	if (loop->interrupt_seq == loop->interrupt_seen)
		return false;
	loop->interrupt_seen = loop->interrupt_seq;
	return true;
}

bool fyai_loop_interrupt_edge_waiting(const struct fyai_loop *loop)
{
	return loop->interrupt_seq != loop->interrupt_seen;
}

bool fyai_loop_terminating(const struct fyai_loop *loop)
{
	return loop && loop->terminate_pending;
}

void fyai_loop_set_terminating(struct fyai_loop *loop, bool on)
{
	loop->terminate_pending = on;
}

void fyai_loop_terminate(struct fyai_loop *loop, int signo)
{
	loop->interrupt_pending = true;
	loop->terminate_pending = true;
	loop->terminate_signo = signo;
}

int fyai_loop_terminate_signo(const struct fyai_loop *loop)
{
	return loop->terminate_signo;
}

int fyai_loop_open_signals(struct fyai_loop *loop, const int *signals,
			   size_t count, fyai_event_cb cb, void *userdata)
{
	struct fyai_event_loop *el = fyai_loop_get(loop);
	size_t i;
	int rc;

	if (!el || count > ARRAY_SIZE(loop->signal_src))
		return -1;
	rc = sigprocmask(SIG_SETMASK, NULL, &loop->signal_mask);
	if (rc)
		return -1;
	loop->signal_mask_valid = true;
	for (i = 0; i < count; i++) {
		rc = fyai_event_add_signal(el, signals[i], cb, userdata,
					   &loop->signal_src[i]);
		if (rc)
			return -1;
	}
	return 0;
}

void fyai_loop_set_dump_path(struct fyai_loop *loop, const char *dir,
			     const char *file)
{
	free(loop->dump_dir);
	free(loop->dump_file);
	loop->dump_dir = dir ? strdup(dir) : NULL;
	loop->dump_file = file ? strdup(file) : NULL;
}

void fyai_loop_set_dump_fd(struct fyai_loop *loop, int fd)
{
	loop->dump_fd = fd;
}

int fyai_loop_dump_fd(const struct fyai_loop *loop)
{
	return loop->dump_fd;
}
