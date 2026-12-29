/* SPDX-License-Identifier: MIT */
#ifndef FYAI_ORPHAN_H
#define FYAI_ORPHAN_H

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>
#include <libfyaml/libfyaml-generic.h>
#include <libfyaml/libfyaml-util.h>

struct fyai_diag;
struct fyai_loop;
struct fy_generic_builder;

/* The processes that a scope keeps. */
struct fyai_orphans;

/*
 * Processes that a tool leaves running after it ends, for a host that has no
 * namespace to hold them (doc/exchange-scope.md).
 *
 * A tool child is a subreaper: a process that a program of the tool detaches
 * becomes its child. When the call ends, the child names them to the
 * invocation, which keeps a pidfd for each. When the scope ends, the invocation
 * sends SIGTERM to each of them and to the processes below them, and SIGKILL
 * after a grace time.
 */

/* Make this process the parent of the processes that its descendants orphan. */
void fyai_orphan_subreaper(void)
	FY_EXPORT;

/*
 * The live children of this process, as a sequence of {pid, start}. Give it to
 * the invocation with the result of the call. Empty when this process is in a
 * PID namespace of a scope: the pids would name other processes outside it. A NULL @set is permitted.
 */
fy_generic fyai_orphan_children(const struct fyai_orphans *set,
				struct fy_generic_builder *gb)
	FY_EXPORT;

/*
 * A line for the model that names the live children of this process, or
 * fy_invalid when there are none: a call that leaves a process running says
 * so. @until says when the scope ends them.
 */
fy_generic fyai_orphan_note(struct fy_generic_builder *gb, const char *until)
	FY_EXPORT;

/*
 * Say that a process of a scope namespace has no pid that the invocation can
 * use. A NULL @set is permitted.
 */
void fyai_orphan_namespaced(struct fyai_orphans *set)
	FY_EXPORT;

/* The name that the kernel keeps for @pid, into @name of @size bytes. */
void fyai_orphan_name(pid_t pid, char *name, size_t size)
	FY_EXPORT;

/*
 * The label that the program carries in FYAI_DAEMON, which a `background` call with a
 * name sets, into @label of @size bytes; empty when there is none.
 */
void fyai_orphan_label(pid_t pid, char *label, size_t size)
	FY_EXPORT;

/* A set with no process, on @loop, that reports into @diag. NULL: no memory. */
struct fyai_orphans *fyai_orphans_create(struct fyai_loop *loop,
					 struct fyai_diag *diag)
	FY_EXPORT;
/* Close what the set holds and free it; no process is signalled. NULL is permitted. */
void fyai_orphans_destroy(struct fyai_orphans *set)
	FY_EXPORT;

/* Keep @detached, the sequence that fyai_orphan_children() made. */
void fyai_orphans_track(struct fyai_orphans *set, fy_generic detached)
	FY_EXPORT;

/* A row {pid, name, kept: "tracked"} for each process that the set keeps. */
fy_generic fyai_orphans_rows(const struct fyai_orphans *set,
			     struct fy_generic_builder *gb)
	FY_EXPORT;

/* The most other processes that fyai_orphans_stop() looks at. */
#define FYAI_ORPHANS_MEMBERS_MAX 64

/*
 * Stop the daemons that @which names, each by its label or its pid: SIGTERM at once,
 * and SIGKILL after @grace_ms for those that are still there. It looks at what
 * the set tracks and at the @n processes of @members. Returns how many
 * processes it signalled.
 */
size_t fyai_orphans_stop(struct fyai_orphans *set, const char *which,
			 const pid_t *members, size_t n, long grace_ms)
	FY_EXPORT;

/* How many processes the set keeps. */
size_t fyai_orphans_count(const struct fyai_orphans *set)
	FY_EXPORT;

/* The scope ends: stop what it keeps, and end what does not stop in @grace_ms. */
void fyai_orphans_sweep(struct fyai_orphans *set, long grace_ms)
	FY_EXPORT;

/* The invocation ends: end every process now. */
void fyai_orphans_release(struct fyai_orphans *set, long grace_ms)
	FY_EXPORT;

/* A forked child does not own the processes of its parent: forget them. */
void fyai_orphans_abandon(struct fyai_orphans *set)
	FY_EXPORT;

#endif
