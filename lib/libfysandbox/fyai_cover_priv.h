/*
 * fyai_cover_priv.h - the layout of a cover
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_COVER_PRIV_H
#define FYAI_COVER_PRIV_H

#include "fyai_cover.h"

/*
 * Most holders that wait to be reaped. A holder ends after its grace time, so a
 * holder retires at most once for each exchange; a full list makes the next one
 * wait for the oldest.
 */
#define FYAI_COVER_RETIRED_MAX 8

/*
 * The state of a cover (fyai_cover.h).
 */
struct fyai_cover {
	struct fyai_cover_vars names;	/* NULL members: nothing is carried */
	pid_t holder;		/* the holder in use, 0 when none */
	bool owner;		/* this process started it and keeps @hold_fd */
	char *tmpfs;		/* the holder's required tmpfs paths, one per line */
	int hold_fd;		/* the write end of the pipe of the holder */
	char *paths;		/* the paths that it covers, one for each line */
	int userns;		/* a user namespace of the process: -1 unknown, 0 no, 1 yes */
	bool bwrap_failed;	/* a holder could not be made or joined: do not try again */
	bool userns_failed;	/* an init holder could not be made or joined */
	pid_t waiter;		/* the child that runs the holder: reaped after it ends */
	long grace_ms;		/* what a holder gives its processes after SIGTERM */
	pid_t retired[FYAI_COVER_RETIRED_MAX];	/* holders that ended and are not reaped yet */
};

#endif
