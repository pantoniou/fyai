/* SPDX-License-Identifier: MIT */
/*
 * Program resume reports (OSC 7577). A terminal that offers the feature puts
 * a random token in the environment of its first process. A program that can
 * bring itself back tells the terminal how, in an escape sequence that carries
 * a hash of the token. See doc/terminal-program-resume-sdd.md.
 *
 * The builder is a pure function of its arguments so that the published test
 * vectors can check it. The reporter owns the token and the last report, and
 * writes to the controlling terminal, never to the sink.
 */
#ifndef FYAI_RESUME_REPORT_H
#define FYAI_RESUME_REPORT_H

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>
#include <time.h>

/* The limits every terminal must accept, counting the OSC prefix and ST. */
#define FYAI_RESUME_MAX_BYTES	2048
#define FYAI_RESUME_MAX_ARGV	64

#define FYAI_RESUME_TOKEN_ENV	"OSC7577_TOKEN"

/*
 * Build one complete report into @out of @cap bytes, with a NUL after it.
 * @argv of @argc elements is the resume command; with @argc 0 the report
 * clears the record of @pid. @cwd is an absolute directory or NULL. Returns
 * the length of the sequence, or -1 when the command cannot be reported: a
 * relative or option-like program name, a control character or invalid UTF-8
 * in an element, too many elements, or more than FYAI_RESUME_MAX_BYTES.
 */
int fyai_resume_build(char *out, size_t cap, pid_t pid, time_t now,
		      const char *token, const char *const *argv, size_t argc,
		      const char *cwd);

/* True when @token is 22 to 64 characters of [A-Za-z0-9_-]. */
bool fyai_resume_token_valid(const char *token);

/* Where the record of this process stands at the terminal. */
enum fyai_resume_state {
	FYAI_RESUME_INERT = 0,	/* a token that no frontend enabled */
	FYAI_RESUME_IDLE,	/* enabled; no record at the terminal */
	FYAI_RESUME_REPORTED,	/* a record is live */
	FYAI_RESUME_ENDING,	/* the terminal is going away; keep the record */
};

struct fyai_resume_report;

/*
 * Take the token out of the environment and remove it, so that no child can
 * inherit it. Returns NULL when there is no valid token, which turns the
 * feature off. The token is removed even when it is invalid.
 */
struct fyai_resume_report *fyai_resume_report_open(void);

/*
 * A reporter is inert until the frontend that owns the terminal enables it:
 * it sends nothing and hands nothing to an exec. The core, a worker, a server
 * and a batch run never enable it, so the token they may have been given
 * stays unused. Enabling is for the life of the process.
 */
void fyai_resume_report_enable(struct fyai_resume_report *r);

/*
 * The terminal is ending (SIGHUP, SIGTERM, a lost tty): its record is what
 * brings this program back. From now on set and clear change nothing.
 */
void fyai_resume_report_lost(struct fyai_resume_report *r);
enum fyai_resume_state fyai_resume_report_state(const struct fyai_resume_report *r);

/*
 * Report @argv and @cwd for this process, unless they equal the last report.
 * A command that cannot be reported sends a clear instead, so that the earlier
 * command is not resumed in its place. Never blocks; a write that would block
 * is dropped and the next call sends it again. Returns 0 when nothing is
 * left to send, -1 when the report was dropped or the reporter is not enabled.
 */
int fyai_resume_report_set(struct fyai_resume_report *r,
			   const char *const *argv, size_t argc,
			   const char *cwd);

/* Remove the record of this process. A later set sends it again. */
int fyai_resume_report_clear(struct fyai_resume_report *r);

/*
 * Where the reports go and when. The host that owns the terminal writes
 * them, whole, through @emit (0, or -1 when the terminal cannot be written);
 * a test sets a descriptor instead. With neither, a report is not sent.
 */
typedef int (*fyai_resume_emit_fn)(void *ctx, const char *buf, size_t len);
void fyai_resume_report_set_emit(struct fyai_resume_report *r,
				 fyai_resume_emit_fn emit, void *emit_ctx);
void fyai_resume_report_set_fd(struct fyai_resume_report *r, int fd);
void fyai_resume_report_set_clock(struct fyai_resume_report *r,
				  time_t (*now)(void));

/*
 * Hand the token to the next image of this process. A call that replaces the
 * process with this program again (the transport bootstrap, a reload, an
 * attach) brings the token back into the environment right before it, so that
 * the new image reports as well. Nothing else may be started between the two
 * calls. It does nothing in a process other than the one that took the token,
 * such as a forked child, or when there is no token.
 *
 * The exec returns only on failure; fyai_resume_handoff_end() then takes the
 * token out again, so that no child can inherit it.
 */
void fyai_resume_handoff(void);
void fyai_resume_handoff_end(void);

/* Wipe the token and free @r. Sends nothing. */
void fyai_resume_report_close(struct fyai_resume_report *r);

#endif
