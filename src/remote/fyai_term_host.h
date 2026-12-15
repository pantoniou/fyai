/* SPDX-License-Identifier: MIT */
#ifndef FYAI_TERM_HOST_H
#define FYAI_TERM_HOST_H

#include <stdbool.h>

#include <libfyaml.h>
#include <libfyaml/libfyaml-generic.h>

/*
 * The terminal manager that shows a pane: the fyai tiles of a session, a
 * block of Rex, a pane of tmux, or none (doc/fyai-terminal-host-plan.md).
 * fyai drives an external host through its command line program, and limits
 * each call in time. The id that the host gives a pane names the pane.
 */
enum fyai_term_host {
	FYAI_TERM_HOST_NONE,
	FYAI_TERM_HOST_TILES,
	FYAI_TERM_HOST_REX,
	FYAI_TERM_HOST_TMUX,
};

const char *fyai_term_host_name(enum fyai_term_host host);

/* @name as a host: none, tiles, rex or tmux. -1 for another name. */
int fyai_term_host_parse(const char *name, enum fyai_term_host *hostp);

/*
 * The external host that this process runs in: rex when REX_BLOCK is set and
 * `rex` runs, tmux when TMUX and TMUX_PANE are set and `tmux` runs, else
 * none.
 */
enum fyai_term_host fyai_term_host_detect(void);

static inline bool fyai_term_host_external(enum fyai_term_host host)
{
	return host == FYAI_TERM_HOST_REX || host == FYAI_TERM_HOST_TMUX;
}

/*
 * Open a pane of the external @host that runs @argv (NULL terminated, argv[0]
 * a path) in @cwd, labelled @label. It splits @anchor, a pane id of the host,
 * or the pane of this process when NULL: below it with @below, else to its
 * right. It takes the keys only with @focus. The id of the new pane goes to
 * *@idp; the caller frees it. Returns 0, or -1 when the host failed.
 */
int fyai_term_host_open(enum fyai_term_host host, const char *const *argv,
			const char *label, const char *cwd, const char *anchor,
			bool below, bool focus, char **idp);
int fyai_term_host_close(enum fyai_term_host host, const char *id);
int fyai_term_host_focus(enum fyai_term_host host, const char *id);

/* The ids of the panes of @host that are open now, in @gb. -1 on failure. */
int fyai_term_host_alive(enum fyai_term_host host, struct fy_generic_builder *gb,
			 fy_generic *idsp);

/*
 * Run @argv with no terminal, its standard output in *@outp (the caller frees
 * it) when @outp is not NULL, for a few seconds at most. Returns its exit
 * status, or -1 when it could not run or fyai stopped it.
 */
int fyai_term_host_run(const char *const *argv, char **outp);

#endif
