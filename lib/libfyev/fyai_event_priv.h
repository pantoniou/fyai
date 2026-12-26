/*
 * fyai_event_priv.h - internals shared by the event core and its backends
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 *
 * Not a public interface: only fyai_event.c and the per-platform backends
 * (fyai_event_linux.c, fyai_event_mac.c) include this.
 *
 * The split is deliberate. Everything that can be written once - the source
 * list, deadline arithmetic, deferred destruction, the nested-run guard -
 * lives in the core, and a backend supplies only the syscall-shaped parts
 * behind the five hooks below. Duplicating bookkeeping across two backends is
 * how portability layers drift apart.
 */

#ifndef FYAI_EVENT_PRIV_H
#define FYAI_EVENT_PRIV_H

#include <signal.h>

#include "libfydiag.h"
#include "fyai_event.h"
#include "fyai_interrupt.h"
#include "fyai_loop_priv.h"

/* One queued deferred callback. Shared with the dump, which reports the queue
 * depth from a signal handler. */
struct fyai_defer {
	struct fyai_defer *next;
	fyai_event_defer_cb cb;
	void *userdata;
	fyai_event_defer_cb drop;	/* gets @userdata if @cb never runs */
};

/*
 * Escalating child shutdown, carried inline in the source that owns it.
 * @stage counts from 0 (grace) through 1 (after SIGTERM) to 2 (after SIGKILL)
 * and only increases; the timeout callback and the stage entry write it, and
 * both run on the loop. @active is set one time when the ladder is armed and
 * is not read. @timer is non-NULL from arming until the child exits.
 */
struct fyai_event_term {
	struct fyai_event_source *timer;
	fyai_event_ms_t stage_ms[2];	/* grace, post-SIGTERM */
	unsigned int stage;
	fyai_event_cb cb;
	void *userdata;
	bool active;
	bool group;			/* signal the child's process group */
};

struct fyai_event_source {
	struct fyai_event_source *next;
	struct fyai_event_loop *loop;
	enum fyai_event_kind kind;
	fyai_event_cb cb;
	void *userdata;
	unsigned int events;		/* requested interest (FD sources) */
	/*
	 * Lifecycle bits. @removed is set by fyai_event_source_remove() during a
	 * dispatch, or by the dispatch of a CHILD source before its callback; the
	 * source is already disarmed in the backend and is freed when the
	 * outermost dispatch returns. A removed source never fires again.
	 * @oneshot is set with the interval of a timer (none means one shot)
	 * and always for a CHILD.
	 * @armed is owned by the backend: the source is registered with the
	 * kernel. @reaped is owned by fyai_event_child_try_reap() and is set one
	 * time, for a CHILD only.
	 */
	bool removed;			/* pending deferred destroy */
	bool oneshot;			/* disarm rather than repeat */
	bool armed;
	bool reaped;			/* CHILD: status already collected */
	int fd;				/* FD: watched fd. Linux: also the
					   timerfd/signalfd/pidfd. -1 if none */
	int signo;
	pid_t pid;
	int status;			/* CHILD: raw waitpid status */
	fyai_event_ms_t interval_ms;
	fyai_event_ms_t deadline_ms;	/* TIMER: next expiry, monotonic */
	/* Bumped on every (re)arm. */
	unsigned int arm_gen;
	/* SIGNAL: saved disposition, or the mask state used by signalfd. */
	struct sigaction saved_sa;
	bool saved_valid;
	bool signal_blocked;

	/* CHILD: the shutdown ladder, when one was armed. */
	struct fyai_event_term term;
};

enum fyai_event_track_type {
	FYAIET_EVENT,
	FYAIET_DEFER,
};

struct fyai_event_track {
	enum fyai_event_track_type type;
	const struct fyai_event_source *src;
	uintptr_t cb;
	void *userdata;
	enum fyai_event_kind kind;
	unsigned int events;
	int fd;
	pid_t pid;
	fyai_event_ms_t started_ms;
	fyai_event_ms_t elapsed_ms;
};

#define FYAI_EVENT_TRACK_MAX 32

/* Ignore normal scheduling delays before a timer repair. */
#define FYAI_EVENT_TIMER_REPAIR_MS 50

struct fyai_event_loop {
	struct fyai_event_loop *pool_next;
	struct fyai_loop *owner;	/* the component; never NULL */
	struct fyai_event_source *sources;
	struct fyai_event_source *free_sources;
	unsigned int source_count;
	unsigned int depth;
	bool stop[FYAI_EVENT_MAX_DEPTH];
	bool abort[FYAI_EVENT_MAX_DEPTH];
	unsigned int dispatch_depth;
	bool has_removed;
	struct fyai_event_track active[FYAI_EVENT_TRACK_MAX];
	struct fyai_event_track longest;
	unsigned int active_count;
	uint64_t callback_count;
	int backend_fd;			/* epoll fd or kqueue fd */
	void *backend;			/* backend-private state, may be NULL */

	/* Deferred work and its temporary wake source. */
	int defer_pipe[2];
	struct fyai_defer *defer_head;
	struct fyai_defer **defer_tail;
	struct fyai_event_source *defer_src;

	/* Permanent wake source for the SIGINT handler. */
	int wake_pipe[2];
	struct fyai_event_source *wake_src;
};

/* fyai_error_check() over the loop component, which reports into its own
 * diagnostics: report and jump to the cleanup label when @_cond does not hold. */
#define fyai_loop_error_check(_loop, _cond, _label, _fmt, ...) \
	do { \
		if (!(_cond)) { \
			fyai_diag_type((_loop)->diag, FYAIET_ERROR, (_fmt) , \
				       ## __VA_ARGS__); \
			goto _label; \
		} \
	} while (0)

/* The same over a loop of events. */
#define fyai_event_error_check(_el, _cond, _label, _fmt, ...) \
	fyai_loop_error_check((_el)->owner, (_cond), _label, (_fmt) , \
			      ## __VA_ARGS__)

/* Backend contract. */
int fyai_event_backend_create(struct fyai_event_loop *el);
void fyai_event_backend_destroy(struct fyai_event_loop *el);
void fyai_event_backend_abandon(struct fyai_event_loop *el);
int fyai_event_backend_arm(struct fyai_event_source *src);
int fyai_event_backend_disarm(struct fyai_event_source *src);
int fyai_event_backend_wait(struct fyai_event_loop *el,
			    fyai_event_ms_t timeout_ms,
			    struct fyai_event *out, unsigned int max);

/* Reap @src's child without blocking. */
int fyai_event_child_try_reap(struct fyai_event_source *src);

/* Make the wake source of @el, which the SIGINT handler writes. */
int fyai_event_wake_open(struct fyai_event_loop *el);
/* Write one byte to a wake pipe. Safe in a signal handler. */
void fyai_event_wakepipe_poke(int fd);

/* Track process signal state across multiple event sources. */
bool fyai_event_signal_first_ref(struct fyai_loop *loop, int signo);
bool fyai_event_signal_last_unref(struct fyai_loop *loop, int signo);

/* Discard a pending SIGPIPE before SIGPIPE is unblocked. */
void fyai_event_sigpipe_discard(void);

/* After fork(): the mask and dispositions are inherited, not owned here. */
void fyai_event_signal_forget(struct fyai_loop *loop);

/* Fill @ev from @src for a dispatch of @events. */
void fyai_event_prepare(struct fyai_event *ev, struct fyai_event_source *src,
			unsigned int events);


/*
 * The loop whose handlers are installed. A signal handler has no argument,
 * so it finds its loop through this one pointer, which is the only mutable
 * state in the process that the handlers read. Everything else they use is in
 * the loop component.
 */
struct fyai_loop *fyai_event_signal_owner(void);
void fyai_event_signal_owner_set(struct fyai_loop *loop);
/* Drop the owner when @loop has no handler installed any more. */
void fyai_event_signal_owner_release(struct fyai_loop *loop);

#endif
