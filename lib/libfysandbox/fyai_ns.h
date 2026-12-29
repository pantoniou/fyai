/*
 * fyai_ns.h - namespaces and mounts for the sandbox and the views
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 *
 * Linux has them (fyai_ns_linux.c). Elsewhere (fyai_ns_none.c) the calls that
 * can fail do so with ENOTSUP, and the others do nothing.
 */
#ifndef FYAI_NS_H
#define FYAI_NS_H

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

#include "fyai_sandbox.h"
#include <libfyaml/libfyaml-util.h>

/*
 * Whether this process may hide paths with fyai_ns_hide(): it can make a
 * user, mount and PID namespace. A probe child makes them.
 */
bool fyai_ns_hide_usable(void)
	FY_EXPORT;

/*
 * Run the rest of this process in private user, mount and PID namespaces, with
 * each of the @n paths covered by an empty read-only mount (a directory by an
 * empty one, a file by /dev/null) and a procfs that lists only the processes of
 * the namespace. The capabilities are dropped, so nothing that runs here sees
 * or changes what the paths hold, undoes the cover, or reaches the processes
 * that started it. A path that does not exist is skipped. The
 * @mount_n mounts are made before the capabilities go.
 *
 * The call forks twice. The process that calls it never returns: it waits for
 * the init of the namespace and ends with the status of the program, so the
 * parent sees one child, as before. The init reaps what the program leaves and
 * ends with it, and the kernel then ends the rest of the namespace. Only the
 * program returns. Call it from a process that has one thread, before it
 * confines itself. Returns 0 in the program, or -1 with errno set before any
 * fork.
 */
int fyai_ns_hide(const char *const *paths, size_t n,
		     const struct fyai_sandbox_mount *mount, size_t mount_n,
		     const struct fyai_sandbox_path *tmpfs, size_t tmpfs_n,
		     struct fyai_ns_exit *parent_exit)
	FY_EXPORT;

/* Check that the requested directories are private tmpfs mounts with the requested mode. */
bool fyai_ns_tmpfs_ready(const struct fyai_sandbox_path *tmpfs, size_t tmpfs_n, bool view)
	FY_EXPORT;

/*
 * Make each of the @n mounts whose `late` is @late, in order, in the mount
 * namespace of this process, which must hold the capabilities to mount. A
 * mount that exists is left as it is, so the calls of a scope that share a
 * namespace make it once. Returns 0, or -1 with errno set at the first mount
 * that fails.
 */
int fyai_ns_mounts(const struct fyai_sandbox_mount *mount, size_t n, bool late)
	FY_EXPORT;

/*
 * Start the holder of a scope: user, mount and PID namespaces with each of the
 * @n paths covered as fyai_ns_hide() covers them, and an init that stays
 * until @hold, the read end of a pipe, reads end of file. @owner is the write
 * end, which the holder closes: only this process may keep it. The init then
 * sends SIGTERM to every process of the namespace, waits @grace_ms, and ends
 * them with SIGKILL. The holder has a group of its own and ends if this process
 * does. On success *@waiter is the child that this process must reap, and
 * *@init is the process whose namespaces fyai_cover_join() joins. Returns 0, or
 * -1 with errno set.
 */
int fyai_ns_holder(const char *const *paths, size_t n, int hold,
		       int owner, pid_t *waiter, pid_t *init,
		       const struct fyai_sandbox_path *tmpfs, size_t tmpfs_n,
		       long grace_ms)
	FY_EXPORT;

/* What a process runs outside the namespaces; a zeroed one holds nothing. */
struct fyai_ns_exit {
	void (*fn)(void *arg);
	void *arg;
	pid_t pid;	/* the process that registered @fn */
};

/*
 * Register @fn in @parent_exit, to run with @arg in this process after the program of
 * fyai_ns_hide() or fyai_cover_join() has ended, and before this process
 * ends. Without it, this process joins the namespaces and cannot see the
 * files that they cover or the mounts that they hide. With it, those two calls
 * start with fyai_ns_outer(): this process waits outside the namespaces
 * and runs @fn there.
 */
void fyai_ns_on_parent_exit(struct fyai_ns_exit *parent_exit,
			    void (*fn)(void *arg), void *arg)
	FY_EXPORT;

/*
 * Make the process that registered a function with fyai_ns_on_parent_exit()
 * wait outside the namespaces: it forks, and the child goes on. The parent runs
 * the function when the child ends, and ends with its status. Does nothing
 * for any other process, or when @parent_exit is NULL. Returns 0, or -1 with errno set when the fork failed.
 */
int fyai_ns_outer(struct fyai_ns_exit *parent_exit)
	FY_EXPORT;

/* Drop every capability of this process and lock the securebits, as a view does. */
int fyai_ns_drop_capabilities(void)
	FY_EXPORT;

/* Whether this process can make the namespaces of a view. */
bool fyai_ns_usable(void)
	FY_EXPORT;

#ifdef __linux__
/*
 * The steps that the Linux view takes itself. Make user and mount namespaces,
 * and with @pid_namespace a PID namespace for the next child.
 */
int fyai_ns_unshare(bool pid_namespace)
	FY_EXPORT;
/* Fork the init of the PID namespace; returns as fork() does. */
pid_t fyai_ns_clone_init(void)
	FY_EXPORT;
/*
 * Put a private tmpfs on each of the @n @paths. @scratch names the scratch of
 * a view, which gets the larger default size; NULL keeps the working directory.
 */
int fyai_ns_mount_tmpfs(const struct fyai_sandbox_path *paths, size_t n,
			const char *scratch)
	FY_EXPORT;
#endif

#endif
