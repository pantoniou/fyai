/*
 * fyai_interrupt.h - interrupt, watchdog and terminate state of a loop
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_INTERRUPT_H
#define FYAI_INTERRUPT_H

#include <stdbool.h>
#include <libfyaml/libfyaml-util.h>

struct fyai_loop;

/*
 * Handle SIGINT on behalf of @loop, and escalate to the default actions when
 * the interrupt is not acknowledged within @watchdog_ms. Returns 0 or -1.
 */
int fyai_event_interrupt_open(struct fyai_loop *loop, unsigned int watchdog_ms)
	FY_EXPORT;
/* Stop the watchdog and restore graceful SIGINT handling. */
void fyai_event_interrupt_ack(struct fyai_loop *loop)
	FY_EXPORT;
/* Restore the handlers that fyai_event_interrupt_open() replaced. */
void fyai_event_interrupt_close(struct fyai_loop *loop)
	FY_EXPORT;
/* True after the watchdog restored the default signal actions. */
bool fyai_event_interrupt_escalated(void)
	FY_EXPORT;

/* Clear the interrupt state and the terminate request, as a new turn starts. */
void fyai_loop_reset_interrupt(struct fyai_loop *loop)
	FY_EXPORT;

/*
 * Call @fn on the loop when an interrupt is pending, so that a wait that
 * stands on the loop looks at it. NULL: nothing to tell.
 */
void fyai_loop_set_interrupt_hook(struct fyai_loop *loop,
				  void (*fn)(void *data), void *data)
	FY_EXPORT;

/* The pending interrupt, which a signal or the application sets. */
bool fyai_loop_interrupted(const struct fyai_loop *loop)
	FY_EXPORT;
void fyai_loop_set_interrupted(struct fyai_loop *loop, bool on)
	FY_EXPORT;
/* Take one SIGINT that was not handled yet. False: there is none. */
bool fyai_loop_take_interrupt_edge(struct fyai_loop *loop)
	FY_EXPORT;
/* Whether a SIGINT waits for fyai_loop_take_interrupt_edge(). */
bool fyai_loop_interrupt_edge_waiting(const struct fyai_loop *loop)
	FY_EXPORT;

/* A request that ends the invocation. */
bool fyai_loop_terminating(const struct fyai_loop *loop)
	FY_EXPORT;
void fyai_loop_set_terminating(struct fyai_loop *loop, bool on)
	FY_EXPORT;
/* Interrupt and terminate for the signal @signo, or zero for none. */
void fyai_loop_terminate(struct fyai_loop *loop, int signo)
	FY_EXPORT;
int fyai_loop_terminate_signo(const struct fyai_loop *loop)
	FY_EXPORT;

#endif
