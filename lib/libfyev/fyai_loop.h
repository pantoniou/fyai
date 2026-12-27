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
#include <libfyaml/libfyaml-util.h>

struct fyai_diag;
enum fyai_event_action;
struct fyai_event;
struct fyai_event_loop;

/*
 * The event loop and everything that stands on it: its timers and sources,
 * the signals of the invocation and the interrupt state (fyai_interrupt.h).
 * It is opaque: make it with fyai_loop_create() and release it with
 * fyai_loop_destroy().
 */
struct fyai_loop;

/* A new loop component that reports into @diag. NULL: no memory. */
struct fyai_loop *fyai_loop_create(struct fyai_diag *diag)
	FY_EXPORT;
/* Release everything with fyai_loop_cleanup() and free @loop. NULL is permitted. */
void fyai_loop_destroy(struct fyai_loop *loop)
	FY_EXPORT;

/* Make the component. @diag is the sink that it reports into. */
void fyai_loop_init(struct fyai_loop *loop, struct fyai_diag *diag)
	FY_EXPORT;

/*
 * Recycle destroyed loops and sources, or free them. The default is to
 * recycle, but not in a build with the address sanitizer.
 */
void fyai_loop_set_pool(struct fyai_loop *loop, bool on)
	FY_EXPORT;

/*
 * Take the signals of the process. One loop component owns them: only its
 * loops take signal sources, and only it installs the interrupt and dump
 * handlers. The application chooses it. Returns 0, also when @loop owns them
 * already, or -1 when another component owns them.
 *
 * fyai_loop_release() and fyai_loop_abandon() give the signals up.
 */
int fyai_loop_claim_signals(struct fyai_loop *loop)
	FY_EXPORT;

/*
 * Release what stands on the loop: the interrupt handlers, the application
 * loop, the pools, the dump handler and the claim of the signals, and drop
 * the hook. The dump output stays open, because a crash report and a late
 * dump still write to it.
 * Call it when every borrower has dropped its sources.
 */
void fyai_loop_release(struct fyai_loop *loop)
	FY_EXPORT;

/*
 * Release everything, the dump output included. The owner calls it last.
 * Safe to call again, and after fyai_loop_release().
 */
void fyai_loop_cleanup(struct fyai_loop *loop)
	FY_EXPORT;

/* The one application loop, made on first use and owned by @loop. */
struct fyai_event_loop *fyai_loop_get(struct fyai_loop *loop)
	FY_EXPORT;

/*
 * Forget what a forked child inherited and does not own: the application
 * loop, which is not destroyed, the sources of the signals of the parent, its
 * copy of the dump output, the dump handler and the claim of the signals. The
 * child builds its own loop on first use. A child that uses signals claims
 * them again; the interrupt handlers that it inherited do nothing until then.
 * Safe to call again.
 */
void fyai_loop_abandon(struct fyai_loop *loop)
	FY_EXPORT;

/* Put back the signal mask that the invocation started with, if it was kept. */
void fyai_loop_restore_signal_mask(const struct fyai_loop *loop)
	FY_EXPORT;

/* The application loop when one was made, else NULL. */
struct fyai_event_loop *fyai_loop_peek(const struct fyai_loop *loop)
	FY_EXPORT;

/*
 * Keep the signal mask of the invocation and deliver each of the @count
 * signals to @cb on the application loop. Returns 0 or -1.
 */
int fyai_loop_open_signals(struct fyai_loop *loop, const int *signals,
			   size_t count,
			   enum fyai_event_action (*cb)(const struct fyai_event *),
			   void *userdata)
	FY_EXPORT;

/* Where the loop dump goes. The loop copies the names; NULL: no file. */
void fyai_loop_set_dump_path(struct fyai_loop *loop, const char *dir,
			     const char *file)
	FY_EXPORT;
/* The descriptor that takes the dump without a file. The loop owns it. */
void fyai_loop_set_dump_fd(struct fyai_loop *loop, int fd)
	FY_EXPORT;
int fyai_loop_dump_fd(const struct fyai_loop *loop)
	FY_EXPORT;

#endif
