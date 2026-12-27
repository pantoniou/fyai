/*
 * fyai_interrupt_test.c - interrupt, watchdog and terminate state of a loop
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#include <signal.h>
#include <stdio.h>
#include <sys/time.h>
#include <unistd.h>

#include "libfydiag.h"
#include "fyai_event.h"
#include "fyai_interrupt.h"
#include "fyai_loop.h"

#include "fyai_test_registry.h"
#include "fyai_test.h"

FYAI_TEST_ENTRY(interrupt, state, interrupt_state)
FYAI_TEST_ENTRY(interrupt, edges_and_hook, interrupt_edges_and_hook)
FYAI_TEST_ENTRY(interrupt, ack_after_escalation, interrupt_ack_after_escalation)
FYAI_TEST_ENTRY(interrupt, close_restores, interrupt_close_restores)

#define BOUND_MS 5000

struct interrupt_test {
	struct fyai_diag *diag;
	struct fyai_loop *loop;
};

static void setup(struct interrupt_test *t)
{
	t->diag = fyai_diag_create();
	FYAI_TCHECK(t->diag);
	t->loop = fyai_loop_create(t->diag);
	FYAI_TCHECK(t->loop);
	FYAI_TCHECK(!fyai_loop_claim_signals(t->loop));
}

static void cleanup(struct interrupt_test *t)
{
	fyai_diag_drain(t->diag);
	fyai_loop_destroy(t->loop);
	fyai_diag_destroy(t->diag);
}

int interrupt_state(void)
{
	struct interrupt_test t;

	setup(&t);
	FYAI_TCHECK(!fyai_loop_interrupted(NULL));
	FYAI_TCHECK(!fyai_loop_terminating(NULL));
	FYAI_TCHECK(!fyai_loop_interrupted(t.loop));
	FYAI_TCHECK(!fyai_loop_terminating(t.loop));

	fyai_loop_set_interrupted(t.loop, true);
	FYAI_TCHECK(fyai_loop_interrupted(t.loop));
	FYAI_TCHECK(!fyai_loop_terminating(t.loop));
	/* The application's request is not a signal edge. */
	FYAI_TCHECK(!fyai_loop_interrupt_edge_waiting(t.loop));
	fyai_loop_set_interrupted(t.loop, false);
	FYAI_TCHECK(!fyai_loop_interrupted(t.loop));

	fyai_loop_set_terminating(t.loop, true);
	FYAI_TCHECK(fyai_loop_terminating(t.loop));
	FYAI_TCHECK(!fyai_loop_interrupted(t.loop));
	fyai_loop_set_terminating(t.loop, false);
	FYAI_TCHECK(!fyai_loop_terminating(t.loop));

	fyai_loop_terminate(t.loop, SIGTERM);
	FYAI_TCHECK(fyai_loop_interrupted(t.loop));
	FYAI_TCHECK(fyai_loop_terminating(t.loop));
	FYAI_TCHECK(fyai_loop_terminate_signo(t.loop) == SIGTERM);

	fyai_loop_reset_interrupt(t.loop);
	FYAI_TCHECK(!fyai_loop_interrupted(t.loop));
	FYAI_TCHECK(!fyai_loop_terminating(t.loop));
	FYAI_TCHECK(!fyai_loop_terminate_signo(t.loop));
	fyai_loop_reset_interrupt(NULL);

	FYAI_TCHECK(fyai_loop_claim_signals(NULL) < 0);
	FYAI_TCHECK(fyai_event_interrupt_open(NULL, 0) < 0);
	fyai_event_interrupt_ack(NULL);
	fyai_event_interrupt_close(NULL);
	FYAI_TCHECK(!fyai_event_interrupt_escalated());
	cleanup(&t);
	return 0;
}

struct hook {
	int calls;
};

static void on_interrupt(void *data)
{
	struct hook *h = data;

	h->calls++;
}

int interrupt_edges_and_hook(void)
{
	struct interrupt_test t;
	struct fyai_event_loop *el;
	struct itimerval armed;
	struct hook h = { 0 };

	setup(&t);
	el = fyai_loop_get(t.loop);
	FYAI_TCHECK(el);
	/* A budget of zero arms no watchdog. */
	FYAI_TCHECK(!fyai_event_interrupt_open(t.loop, 0));
	fyai_loop_set_interrupt_hook(t.loop, on_interrupt, &h);

	FYAI_TCHECK(!fyai_loop_take_interrupt_edge(t.loop));
	FYAI_TCHECK(!raise(SIGINT));
	FYAI_TCHECK(!getitimer(ITIMER_REAL, &armed));
	FYAI_TCHECK(!armed.it_value.tv_sec && !armed.it_value.tv_usec);
	FYAI_TCHECK(fyai_loop_interrupted(t.loop));
	FYAI_TCHECK(fyai_loop_interrupt_edge_waiting(t.loop));
	FYAI_TCHECK(fyai_event_loop_step(el, BOUND_MS) == 1);
	FYAI_TCHECK(h.calls == 1);
	FYAI_TCHECK(fyai_loop_take_interrupt_edge(t.loop));
	FYAI_TCHECK(!fyai_loop_take_interrupt_edge(t.loop));
	FYAI_TCHECK(!fyai_loop_interrupt_edge_waiting(t.loop));

	/* A second edge is seen while the first is still pending. */
	FYAI_TCHECK(!raise(SIGINT));
	FYAI_TCHECK(fyai_loop_take_interrupt_edge(t.loop));

	/* A wake without a pending interrupt does not call the hook. */
	fyai_loop_set_interrupted(t.loop, false);
	FYAI_TCHECK(fyai_event_loop_step(el, BOUND_MS) == 1);
	FYAI_TCHECK(h.calls == 1);

	/* Opening again reuses the wake source. */
	FYAI_TCHECK(!fyai_event_interrupt_open(t.loop, 0));
	FYAI_TCHECK(fyai_event_loop_source_count(el) == 1);

	/* A release drops the hook and the loop. */
	fyai_loop_release(t.loop);
	FYAI_TCHECK(!fyai_loop_peek(t.loop));
	cleanup(&t);
	return 0;
}

int interrupt_ack_after_escalation(void)
{
	struct interrupt_test t;
	struct sigaction sa;
	sigset_t mask;
	int i;

	setup(&t);
	FYAI_TCHECK(!fyai_event_interrupt_open(t.loop, 20));
	FYAI_TCHECK(!raise(SIGINT));
	for (i = 0; i < BOUND_MS && !fyai_event_interrupt_escalated(); i++)
		usleep(1000);
	FYAI_TCHECK(fyai_event_interrupt_escalated());
	FYAI_TCHECK(!sigaction(SIGINT, NULL, &sa));
	FYAI_TCHECK(sa.sa_handler == SIG_DFL);
	FYAI_TCHECK(!sigaction(SIGTERM, NULL, &sa));
	FYAI_TCHECK(sa.sa_handler == SIG_DFL);

	fyai_event_interrupt_ack(t.loop);
	FYAI_TCHECK(!fyai_event_interrupt_escalated());
	FYAI_TCHECK(!sigaction(SIGINT, NULL, &sa));
	FYAI_TCHECK(sa.sa_handler != SIG_DFL);
	FYAI_TCHECK(!sigprocmask(SIG_SETMASK, NULL, &mask));
	FYAI_TCHECK(sigismember(&mask, SIGTERM) == 1);

	/* The restored handler takes the next interrupt. */
	fyai_loop_reset_interrupt(t.loop);
	FYAI_TCHECK(!raise(SIGINT));
	FYAI_TCHECK(fyai_loop_interrupted(t.loop));
	fyai_event_interrupt_ack(t.loop);
	cleanup(&t);
	return 0;
}

int interrupt_close_restores(void)
{
	struct sigaction ign = { .sa_handler = SIG_IGN }, sa;
	struct interrupt_test t;
	struct itimerval armed;
	struct fyai_loop *other;

	setup(&t);
	sigemptyset(&ign.sa_mask);
	FYAI_TCHECK(!sigaction(SIGINT, &ign, NULL));
	FYAI_TCHECK(!sigaction(SIGALRM, &ign, NULL));

	/* Nothing is installed yet: close changes nothing. */
	fyai_event_interrupt_close(t.loop);
	FYAI_TCHECK(!sigaction(SIGINT, NULL, &sa) && sa.sa_handler == SIG_IGN);

	FYAI_TCHECK(!fyai_event_interrupt_open(t.loop, 500));
	FYAI_TCHECK(!raise(SIGINT));
	FYAI_TCHECK(!getitimer(ITIMER_REAL, &armed));
	FYAI_TCHECK(armed.it_value.tv_usec > 0);

	/* A loop that does not own the handlers cannot remove them. */
	other = fyai_loop_create(t.diag);
	FYAI_TCHECK(other);
	fyai_event_interrupt_close(other);
	fyai_loop_destroy(other);
	FYAI_TCHECK(!sigaction(SIGINT, NULL, &sa) && sa.sa_handler != SIG_IGN);

	fyai_event_interrupt_close(t.loop);
	FYAI_TCHECK(!getitimer(ITIMER_REAL, &armed));
	FYAI_TCHECK(!armed.it_value.tv_sec && !armed.it_value.tv_usec);
	FYAI_TCHECK(!sigaction(SIGINT, NULL, &sa) && sa.sa_handler == SIG_IGN);
	FYAI_TCHECK(!sigaction(SIGALRM, NULL, &sa) && sa.sa_handler == SIG_IGN);
	cleanup(&t);
	return 0;
}
