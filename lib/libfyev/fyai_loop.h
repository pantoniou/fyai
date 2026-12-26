/*
 * fyai_loop.h - the event loop component
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_LOOP_H
#define FYAI_LOOP_H

#include <stdbool.h>
#include <stddef.h>

struct fyai_diag;
enum fyai_event_action;
struct fyai_event;
struct fyai_event_loop;

/*
 * The event loop and everything that stands on it: its timers and sources,
 * the signals of the invocation and the interrupt state. It is opaque: make
 * it with fyai_loop_create() and release it with fyai_loop_destroy().
 */
struct fyai_loop;

/* A new loop component that reports into @diag. NULL: no memory. */
struct fyai_loop *fyai_loop_create(struct fyai_diag *diag);
/* Release everything with fyai_loop_cleanup() and free @loop. NULL is permitted. */
void fyai_loop_destroy(struct fyai_loop *loop);

/* Make the component. @diag is the sink that it reports into. */
void fyai_loop_init(struct fyai_loop *loop, struct fyai_diag *diag);

/*
 * Recycle destroyed loops and sources, or free them. The default is to
 * recycle, but not in a build with the address sanitizer.
 */
void fyai_loop_set_pool(struct fyai_loop *loop, bool on);

/*
 * Release what stands on the loop: the interrupt handlers, the application
 * loop, the pools and the dump handler, and drop the hook. The dump output
 * stays open, because a crash report and a late dump still write to it.
 * Call it when every borrower has dropped its sources.
 */
void fyai_loop_release(struct fyai_loop *loop);

/*
 * Release everything, the dump output included. The owner calls it last.
 * Safe to call again, and after fyai_loop_release().
 */
void fyai_loop_cleanup(struct fyai_loop *loop);

/* The one application loop, made on first use and owned by @loop. */
struct fyai_event_loop *fyai_loop_get(struct fyai_loop *loop);

/*
 * Forget what a forked child inherited and does not own: the application
 * loop, which is not destroyed, the sources of the signals of the parent, its
 * copy of the dump output and the dump handler. The child builds its own loop
 * on first use. Safe to call again.
 */
void fyai_loop_abandon(struct fyai_loop *loop);

/* Clear the interrupt state and the terminate request, as a new turn starts. */
void fyai_loop_reset_interrupt(struct fyai_loop *loop);

/* Put back the signal mask that the invocation started with, if it was kept. */
void fyai_loop_restore_signal_mask(const struct fyai_loop *loop);

/* The application loop when one was made, else NULL. */
struct fyai_event_loop *fyai_loop_peek(const struct fyai_loop *loop);

/*
 * Call @fn on the loop when an interrupt is pending, so that a wait that
 * stands on the loop looks at it. NULL: nothing to tell.
 */
void fyai_loop_set_interrupt_hook(struct fyai_loop *loop,
				  void (*fn)(void *data), void *data);

/* The pending interrupt, which a signal or the application sets. */
bool fyai_loop_interrupted(const struct fyai_loop *loop);
void fyai_loop_set_interrupted(struct fyai_loop *loop, bool on);
/* Take one SIGINT that was not handled yet. False: there is none. */
bool fyai_loop_take_interrupt_edge(struct fyai_loop *loop);
/* Whether a SIGINT waits for fyai_loop_take_interrupt_edge(). */
bool fyai_loop_interrupt_edge_waiting(const struct fyai_loop *loop);

/* A request that ends the invocation. */
bool fyai_loop_terminating(const struct fyai_loop *loop);
void fyai_loop_set_terminating(struct fyai_loop *loop, bool on);
/* Interrupt and terminate for the signal @signo, or zero for none. */
void fyai_loop_terminate(struct fyai_loop *loop, int signo);
int fyai_loop_terminate_signo(const struct fyai_loop *loop);

/*
 * Keep the signal mask of the invocation and deliver each of the @count
 * signals to @cb on the application loop. Returns 0 or -1.
 */
int fyai_loop_open_signals(struct fyai_loop *loop, const int *signals,
			   size_t count,
			   enum fyai_event_action (*cb)(const struct fyai_event *),
			   void *userdata);

/* Where the loop dump goes. The loop copies the names; NULL: no file. */
void fyai_loop_set_dump_path(struct fyai_loop *loop, const char *dir,
			     const char *file);
/* The descriptor that takes the dump without a file. The loop owns it. */
void fyai_loop_set_dump_fd(struct fyai_loop *loop, int fd);
int fyai_loop_dump_fd(const struct fyai_loop *loop);

#endif
