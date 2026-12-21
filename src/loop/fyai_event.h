/*
 * fyai_event.h - portable event-poll abstraction
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_EVENT_H
#define FYAI_EVENT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

struct fyai_ctx;
struct fyai_loop;
struct fyai_event_loop;
struct fyai_event_source;

enum fyai_event_kind {
	FYAIEK_FD,			/* readable/writable descriptor */
	FYAIEK_TIMER,			/* one-shot or repeating deadline */
	FYAIEK_SIGNAL,			/* a signal, delivered synchronously */
	FYAIEK_CHILD,			/* child process exit */
	FYAIEK_COUNT,
};

#define FYAIEV_READ	(1u << 0)	/* readable, or acceptable */
#define FYAIEV_WRITE	(1u << 1)	/* writable */
#define FYAIEV_EOF	(1u << 2)	/* peer hung up / read side at EOF */
#define FYAIEV_ERROR	(1u << 3)	/* descriptor error; see ev->error */
#define FYAIEV_TIMER	(1u << 4)	/* deadline reached */
#define FYAIEV_SIGNAL	(1u << 5)	/* signal delivered */
#define FYAIEV_CHILD	(1u << 6)	/* child exited; see ev->status */

enum fyai_event_action {
	FYAIEA_CONTINUE = 0,		/* keep going */
	FYAIEA_STOP,			/* unwind the innermost run, rc 0 */
	FYAIEA_ABORT,			/* unwind the innermost run, rc -1 */
};

struct fyai_event {
	struct fyai_event_loop *loop;
	struct fyai_event_source *src;
	void *userdata;
	unsigned int events;		/* FYAIEV_* bitmask */
	enum fyai_event_kind kind;
	int fd;				/* FYAIEK_FD: watched fd, else -1 */
	int error;			/* FYAIEV_ERROR: errno, else 0 */
	int signo;			/* FYAIEK_SIGNAL: the signal */
	unsigned int count;		/* coalesced count, always >= 1 */
	pid_t pid;			/* FYAIEK_CHILD: the child */
	int status;			/* FYAIEK_CHILD: raw waitpid status */
};

typedef enum fyai_event_action (*fyai_event_cb)(const struct fyai_event *ev);

typedef int64_t fyai_event_ms_t;

fyai_event_ms_t fyai_event_now_ms(void);

/*
 * Format the time since @since_ms as " 42s" or " 3m07s". Write an empty
 * string when @since_ms is not positive.
 */
void fyai_event_elapsed_format(char *buf, size_t size, fyai_event_ms_t since_ms);

/* @loop, the component that owns the loops, must outlive the loop. */
struct fyai_event_loop *fyai_event_loop_create(struct fyai_loop *loop);

/*
 * The one application loop of the context, made on first use. The context
 * reaches its loop component through @ctx->loop; a function that is given
 * the component calls fyai_loop_get().
 */
struct fyai_event_loop *fyai_ctx_loop(struct fyai_ctx *ctx);

/* Drop the inherited loop in a freshly forked child, so it builds its own. */
void fyai_ctx_loop_abandon(struct fyai_ctx *ctx);
void fyai_event_loop_destroy(struct fyai_event_loop *el);

void fyai_event_pool_drain(struct fyai_loop *loop);

bool fyai_event_pool_enabled(const struct fyai_loop *loop);

#define FYAI_EVENT_MAX_DEPTH 8

/* Run until *@done goes true, @timeout_ms elapses, a callback returns STOP or
 * ABORT, or no sources remain. */
int fyai_event_loop_run_until(struct fyai_event_loop *el,
			      const volatile bool *done,
			      fyai_event_ms_t timeout_ms);

/* Dispatch once, waiting at most @timeout_ms; return the event count or -1. */
int fyai_event_loop_step(struct fyai_event_loop *el, fyai_event_ms_t timeout_ms);

unsigned int fyai_event_loop_source_count(const struct fyai_event_loop *el);

int fyai_event_add_fd(struct fyai_event_loop *el, int fd, unsigned int events,
		      fyai_event_cb cb, void *userdata,
		      struct fyai_event_source **srcp);

int fyai_event_fd_modify(struct fyai_event_source *src, unsigned int events);

/* @interval_ms <= 0 creates a one-shot timer. */
int fyai_event_add_timer(struct fyai_event_loop *el, fyai_event_ms_t first_ms,
			 fyai_event_ms_t interval_ms, fyai_event_cb cb,
			 void *userdata, struct fyai_event_source **srcp);
int fyai_event_timer_rearm(struct fyai_event_source *src,
			   fyai_event_ms_t first_ms, fyai_event_ms_t interval_ms);
int fyai_event_timer_disarm(struct fyai_event_source *src);

/* Delay @ms while @el services its sources; return at once when *@done goes true. */
int fyai_event_sleep_until(struct fyai_event_loop *el, fyai_event_ms_t ms,
			   const volatile bool *done);

typedef void (*fyai_event_defer_cb)(void *userdata);

/* Run @cb once on the next loop iteration, before the loop blocks again. A
 * repeated (@cb, @userdata) pair already pending is coalesced. All deferred
 * work shares one self-pipe wakeup source. */
int fyai_event_defer(struct fyai_event_loop *el, fyai_event_defer_cb cb,
		     void *userdata);

/*
 * As fyai_event_defer(), for a @userdata that the callback owns: when the loop
 * goes before the callback ran, @drop gets it.
 */
int fyai_event_defer_owned(struct fyai_event_loop *el, fyai_event_defer_cb cb,
			   void *userdata, fyai_event_defer_cb drop);

/* Drop a pending deferred (@cb, @userdata) that has not run yet. Idempotent.
 * An owner cancels its deferred work before it is freed. A callback already
 * dispatching this iteration is past cancellation. */
void fyai_event_defer_cancel(struct fyai_event_loop *el,
			     fyai_event_defer_cb cb, void *userdata);

int fyai_event_add_signal(struct fyai_event_loop *el, int signo,
			  fyai_event_cb cb, void *userdata,
			  struct fyai_event_source **srcp);

int fyai_event_add_child(struct fyai_event_loop *el, pid_t pid,
			 fyai_event_cb cb, void *userdata,
			 struct fyai_event_source **srcp);

/* Send SIGTERM after @grace_ms, then SIGKILL after @term_ms. */
int fyai_event_add_child_terminate_group(struct fyai_event_loop *el, pid_t pid,
					 fyai_event_ms_t grace_ms,
					 fyai_event_ms_t term_ms,
					 fyai_event_cb cb, void *userdata,
					 struct fyai_event_source **srcp);

int fyai_event_add_child_terminate(struct fyai_event_loop *el, pid_t pid,
				   fyai_event_ms_t grace_ms,
				   fyai_event_ms_t term_ms,
				   fyai_event_cb cb, void *userdata,
				   struct fyai_event_source **srcp);

/* Synchronous form of fyai_event_add_child_terminate(). */
int fyai_event_child_terminate(struct fyai_event_loop *el, pid_t pid,
			       fyai_event_ms_t grace_ms, fyai_event_ms_t term_ms,
			       int *statusp);

/* Synchronous form of fyai_event_add_child_terminate_group(). */
int fyai_event_child_terminate_group(struct fyai_event_loop *el, pid_t pid,
				     fyai_event_ms_t grace_ms,
				     fyai_event_ms_t term_ms, int *statusp);

void fyai_event_source_remove(struct fyai_event_source *src);

/*
 * Arm the signal-context dump and probe the terminal mode of @fd. The handler
 * appends the dump to loop->dump_file and creates loop->dump_dir and the file
 * when it runs: a run that never dumps adds none. Without a file, or when it
 * cannot be opened, the dump goes to @fd.
 */
int fyai_event_dump_open(struct fyai_loop *loop, int signo, int fd);
void fyai_event_dump_close(struct fyai_loop *loop);
void fyai_event_dump_to_fd(struct fyai_event_loop *el, struct fyai_loop *loop,
			   int fd);

int fyai_event_interrupt_open(struct fyai_loop *loop, unsigned int watchdog_ms);
void fyai_event_interrupt_ack(struct fyai_loop *loop);
void fyai_event_interrupt_close(struct fyai_loop *loop);
bool fyai_event_interrupt_escalated(void);

#endif
