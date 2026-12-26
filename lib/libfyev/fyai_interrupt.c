/*
 * fyai_interrupt.c - interrupt, watchdog and terminate state of a loop
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#define FYAI_MODULE FYAIEM_EVENT

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <errno.h>
#include <signal.h>
#include <string.h>
#include <sys/time.h>

#include "fyai_event_priv.h"

/*
 * SIGINT starts the watchdog. SIGALRM restores the default signal actions.
 * A handler has no argument, so the loop that owns the signals is the one
 * mutable variable of the process that they read. The state that they act on
 * is in that loop, and they compose nothing but plain actions on the stack.
 * Loops on other threads claim it, so the changes are atomic.
 */
static struct fyai_loop *volatile fyai_signal_owner;

struct fyai_loop *fyai_event_signal_owner(void)
{
	return __atomic_load_n(&fyai_signal_owner, __ATOMIC_ACQUIRE);
}

int fyai_loop_claim_signals(struct fyai_loop *loop)
{
	if (!loop)
		return -1;
	fyai_loop_error_check(loop,
			      __sync_bool_compare_and_swap(&fyai_signal_owner,
							   NULL, loop) ||
			      fyai_event_signal_owner() == loop, err_out,
			      "another event loop owns the signals");
	return 0;

err_out:
	return -1;
}

void fyai_event_signal_owner_drop(struct fyai_loop *loop)
{
	(void)__sync_bool_compare_and_swap(&fyai_signal_owner, loop, NULL);
}

static void fyai_interrupt_handler(int signo)
{
	struct fyai_loop *loop = fyai_event_signal_owner();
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
	struct fyai_loop *loop = fyai_event_signal_owner();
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
	fyai_loop_error_check(loop, fyai_event_signal_owner() == loop, err_out,
			      "the interrupt handler needs a claim of the signals");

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
	return -1;
}

/* Restore interrupt handlers before their loop component is destroyed. */
void fyai_event_interrupt_close(struct fyai_loop *loop)
{
	struct itimerval off;

	/* The handlers are the ones of the loop that installed them. */
	if (!loop || !loop->interrupt_installed ||
	    fyai_event_signal_owner() != loop)
		return;
	memset(&off, 0, sizeof(off));
	(void)setitimer(ITIMER_REAL, &off, NULL);
	(void)sigaction(SIGINT, &loop->interrupt_prev_int, NULL);
	(void)sigaction(SIGALRM, &loop->interrupt_prev_alrm, NULL);
	loop->interrupt_installed = false;
	loop->interrupt_escalated = 0;
}

/* Return true after the watchdog restores the default signal actions. */
bool fyai_event_interrupt_escalated(void)
{
	struct fyai_loop *loop = fyai_event_signal_owner();

	return loop && loop->interrupt_escalated != 0;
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
