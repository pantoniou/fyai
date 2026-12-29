/*
 * fyai_orphan_linux_test.c - the processes that a tool leaves running
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */
#include <signal.h>

#include <libfyaml.h>
#include <libfyaml/libfyaml-generic.h>

#include "fyai_event.h"
#include "fyai_loop.h"
#include "fyai_orphan.h"
#include "fysandbox_test.h"
#include "libfydiag.h"

FYAI_TEST_ENTRY(orphan, track_and_stop, orphan_track_and_stop)
FYAI_TEST_ENTRY(orphan, sweep_kills_what_stays, orphan_sweep_kills)
FYAI_TEST_ENTRY(orphan, release_takes_the_tree, orphan_release_tree)
FYAI_TEST_ENTRY(orphan, abandon_and_namespace, orphan_abandon)
FYAI_TEST_ENTRY(orphan, stop_members_and_pending, orphan_stop_members)

struct orphan_box {
	struct fyai_diag *diag;
	struct fyai_loop *loop;
	struct fyai_orphans *set;
	struct fy_generic_builder *gb;
};

static void orphan_open(struct orphan_box *b)
{
	const struct fy_generic_builder_cfg cfg = {
		.flags = FYGBCF_SCOPE_LEADER,
	};

	b->diag = fyai_diag_create();
	b->loop = fyai_loop_create(b->diag);
	b->gb = fy_generic_builder_create(&cfg);
	FYAI_TCHECK(b->diag && b->loop && b->gb);
	b->set = fyai_orphans_create(b->loop, b->diag);
	FYAI_TCHECK(b->set);
	fyai_orphan_subreaper();
}

static void orphan_close(struct orphan_box *b)
{
	fyai_orphans_destroy(b->set);
	fy_generic_builder_destroy(b->gb);
	fyai_loop_destroy(b->loop);
	fyai_diag_destroy(b->diag);
}

/*
 * Leave a shell that runs @script behind, as a tool does: a child starts it and
 * ends, so it becomes ours. Return when it runs.
 */
static pid_t leave(const char *label, const char *script)
{
	int report[2], ran[2], null, status;
	pid_t child, pid;
	char byte;

	FYAI_TCHECK(!pipe2(report, O_CLOEXEC));
	FYAI_TCHECK(!pipe2(ran, O_CLOEXEC));
	child = fork();
	FYAI_TCHECK(child >= 0);
	if (!child) {
		pid = fork();
		if (!pid) {
			null = open("/dev/null", O_RDWR);
			dup2(null, 0);
			dup2(null, 1);
			dup2(null, 2);
			setenv("FYAI_DAEMON", label, 1);
			execl("/bin/sh", "sh", "-c", script, (char *)NULL);
			_exit(127);
		}
		_exit(write(report[1], &pid, sizeof(pid)) == sizeof(pid) ?
		      0 : 1);
	}
	close(report[1]);
	close(ran[1]);
	FYAI_TCHECK(read(report[0], &pid, sizeof(pid)) == sizeof(pid));
	FYAI_TCHECK(waitpid(child, &status, 0) == child);
	/* The exec of the shell closes the last copy of the other pipe. */
	FYAI_TCHECK(read(ran[0], &byte, 1) == 0);
	close(report[0]);
	close(ran[0]);
	return pid;
}

/* Wait for the shell @pid to become the program @want. */
static void wait_name(pid_t pid, const char *want)
{
	char name[32];
	int tries;

	for (tries = 0; tries < 500; tries++) {
		fyai_orphan_name(pid, name, sizeof(name));
		if (!strcmp(name, want))
			return;
		usleep(10000);
	}
	FYAI_TCHECK(!strcmp(name, want));
}

/* The signal that ended @pid; it is our child. */
static int ended_by(pid_t pid)
{
	int status;

	FYAI_TCHECK(waitpid(pid, &status, 0) == pid);
	return WIFSIGNALED(status) ? WTERMSIG(status) : 0;
}

static void run_loop(struct orphan_box *b, int ms)
{
	FYAI_TCHECK(fyai_event_loop_run_until(fyai_loop_get(b->loop), NULL,
					      ms) >= 0);
}

int orphan_track_and_stop(void)
{
	struct orphan_box b;
	fy_generic list, note, rows, row;
	const char *text;
	char name[32], label[32], pad[8192];
	pid_t pid;

	orphan_open(&b);
	/* The label follows a large environment. */
	memset(pad, 'x', sizeof(pad) - 1);
	pad[sizeof(pad) - 1] = '\0';
	unsetenv("FYAI_DAEMON");
	FYAI_TCHECK(!setenv("FYAI_TEST_PAD", pad, 1));
	FYAI_TCHECK(!fy_len(fyai_orphan_children(b.set, b.gb)));
	FYAI_TCHECK(fy_is_invalid(fyai_orphan_note(b.gb, "until later")));
	pid = leave("web", "exec sleep 60");
	wait_name(pid, "sleep");

	list = fyai_orphan_children(b.set, b.gb);
	FYAI_TCHECK(fy_len(list) == 1);
	FYAI_TCHECK(fy_get(fy_get_at(list, 0), "pid", 0LL) == pid);
	note = fyai_orphan_note(b.gb, "until later");
	text = fy_castp(&note, "");
	FYAI_TCHECK(strstr(text, "1 daemon still running: sleep."));
	FYAI_TCHECK(strstr(text, "until later"));
	fyai_orphan_name(pid, name, sizeof(name));
	fyai_orphan_label(pid, label, sizeof(label));
	FYAI_TCHECK(!strcmp(name, "sleep") && !strcmp(label, "web"));

	/* A process is kept once, and another with its pid is not. */
	fyai_orphans_track(b.set, fy_sequence(b.gb,
		fy_mapping(b.gb, "pid", (long long)pid, "start", 1LL)));
	FYAI_TCHECK(!fyai_orphans_count(b.set));
	fyai_orphans_track(b.set, list);
	fyai_orphans_track(b.set, list);
	FYAI_TCHECK(fyai_orphans_count(b.set) == 1);
	rows = fyai_orphans_rows(b.set, b.gb);
	row = fy_get_at(rows, 0);
	FYAI_TCHECK(fy_get(row, "pid", 0LL) == pid);
	FYAI_TCHECK(!strcmp(fy_get(row, "name", ""), "sleep"));
	FYAI_TCHECK(!strcmp(fy_get(row, "label", ""), "web"));

	FYAI_TCHECK(!fyai_orphans_stop(b.set, "nosuch", NULL, 0, 100));
	FYAI_TCHECK(fyai_orphans_stop(b.set, "web", NULL, 0, 100) == 1);
	FYAI_TCHECK(ended_by(pid) == SIGTERM);
	run_loop(&b, 300);
	orphan_close(&b);
	return 0;
}

int orphan_stop_members(void)
{
	struct orphan_box b;
	pid_t pid, member, kept;
	char num[24], name[32] = "x", label[32] = "x";

	orphan_open(&b);
	/* A process that is not there has no name and no label. */
	fyai_orphan_name(0, name, sizeof(name));
	fyai_orphan_label(0, label, sizeof(label));
	FYAI_TCHECK(!*name && !*label);
	/* What is no sequence, and what is no pid, is not tracked. */
	fyai_orphans_track(b.set, fy_invalid);
	fyai_orphans_track(b.set, fy_sequence(b.gb,
		fy_mapping(b.gb, "pid", 1LL, "start", 1LL),
		fy_mapping(b.gb, "pid", 4000000LL, "start", 1LL),
		fy_mapping(b.gb, "pid", (long long)getpid(), "start", 0LL)));
	FYAI_TCHECK(!fyai_orphans_count(b.set));
	/* An empty set has nothing to sweep or release. */
	fyai_orphans_sweep(b.set, 100);
	fyai_orphans_release(b.set, 100);

	/* A member of a scope that the set does not track, named by its pid. */
	member = leave("member", "trap '' TERM; exec sleep 60");
	wait_name(member, "sleep");
	fyai_test_path(num, sizeof(num), "%d", (int)member);
	FYAI_TCHECK(fyai_orphans_stop(b.set, num, &member, 1, 100) == 1);
	FYAI_TCHECK(!waitpid(member, NULL, WNOHANG));
	/* The grace time over, the loop kills it. */
	run_loop(&b, 500);
	FYAI_TCHECK(ended_by(member) == SIGKILL);

	/* A release ends what a stop and a sweep still wait for. */
	pid = leave("slow", "trap '' TERM; exec sleep 60");
	kept = leave("other", "trap '' TERM; exec sleep 60");
	wait_name(pid, "sleep");
	wait_name(kept, "sleep");
	fyai_orphans_track(b.set, fyai_orphan_children(b.set, b.gb));
	FYAI_TCHECK(fyai_orphans_count(b.set) == 2);
	FYAI_TCHECK(fyai_orphans_stop(b.set, "slow", &member, 0, 60000) == 1);
	fyai_orphans_sweep(b.set, 60000);
	/* A second sweep leaves them their time. */
	fyai_orphans_sweep(b.set, 0);
	run_loop(&b, 100);
	FYAI_TCHECK(fyai_orphans_count(b.set) == 2);
	FYAI_TCHECK(!waitpid(kept, NULL, WNOHANG));
	fyai_orphans_release(b.set, 100);
	FYAI_TCHECK(ended_by(pid) == SIGKILL);
	FYAI_TCHECK(ended_by(kept) == SIGKILL);
	FYAI_TCHECK(!fyai_orphans_count(b.set));

	/* A release with a timer pending removes it. */
	pid = leave("pending", "trap '' TERM; exec sleep 60");
	fyai_orphans_destroy(b.set);
	b.set = fyai_orphans_create(b.loop, b.diag);
	wait_name(pid, "sleep");
	fyai_orphans_track(b.set, fyai_orphan_children(b.set, b.gb));
	fyai_orphans_sweep(b.set, 60000);
	FYAI_TCHECK(fyai_orphans_count(b.set) == 1);
	fyai_orphans_release(b.set, 100);
	FYAI_TCHECK(!fyai_orphans_count(b.set));
	FYAI_TCHECK(ended_by(pid) == SIGKILL);

	/* Destroy signals nothing. */
	pid = leave("left", "exec sleep 60");
	fyai_orphans_track(b.set, fyai_orphan_children(b.set, b.gb));
	orphan_close(&b);
	FYAI_TCHECK(!waitpid(pid, NULL, WNOHANG));
	FYAI_TCHECK(!kill(pid, SIGKILL));
	FYAI_TCHECK(ended_by(pid) == SIGKILL);
	return 0;
}

/* A process that does not stop when asked is killed after the grace time. */
int orphan_sweep_kills(void)
{
	struct orphan_box b;
	pid_t pid, later;

	orphan_open(&b);
	pid = leave("stubborn", "trap '' TERM; exec sleep 60");
	/* The trap is set before the exec of sleep. */
	wait_name(pid, "sleep");
	fyai_orphans_track(b.set, fyai_orphan_children(b.set, b.gb));
	fyai_orphans_sweep(b.set, 100);
	run_loop(&b, 500);
	FYAI_TCHECK(!fyai_orphans_count(b.set));
	FYAI_TCHECK(ended_by(pid) == SIGKILL);

	/* A later sweep gives a later process its own grace time. */
	pid = leave("first", "trap '' TERM; exec sleep 60");
	wait_name(pid, "sleep");
	fyai_orphans_track(b.set, fyai_orphan_children(b.set, b.gb));
	fyai_orphans_sweep(b.set, 100);
	later = leave("later", "trap '' TERM; exec sleep 60");
	wait_name(later, "sleep");
	fyai_orphans_track(b.set, fyai_orphan_children(b.set, b.gb));
	fyai_orphans_sweep(b.set, 60000);
	run_loop(&b, 500);
	FYAI_TCHECK(ended_by(pid) == SIGKILL);
	FYAI_TCHECK(!waitpid(later, NULL, WNOHANG));
	FYAI_TCHECK(fyai_orphans_count(b.set) == 1);
	fyai_orphans_release(b.set, 0);
	FYAI_TCHECK(ended_by(later) == SIGKILL);
	orphan_close(&b);
	return 0;
}

/* The release ends what a daemon started too. */
int orphan_release_tree(void)
{
	struct orphan_box b;
	pid_t pid, members[1];
	fy_generic list;
	int tries, status;
	pid_t got;
	int fd;
	char path[64], buf[64];

	orphan_open(&b);
	pid = leave("tree", "sleep 60 & wait");
	list = fyai_orphan_children(b.set, b.gb);
	FYAI_TCHECK(fy_len(list) == 1);
	/* Wait for the shell to start its own child. */
	for (tries = 0; tries < 500; tries++) {
		memset(buf, 0, sizeof(buf));
		fyai_test_path(path, sizeof(path), "/proc/%d/task/%d/children",
			       (int)pid, (int)pid);
		fd = open(path, O_RDONLY);
		FYAI_TCHECK(fd >= 0);
		if (read(fd, buf, sizeof(buf) - 1) > 0) {
			members[0] = (pid_t)atoi(buf);
			close(fd);
			break;
		}
		close(fd);
		usleep(10000);
	}
	FYAI_TCHECK(tries < 500);
	fyai_orphans_track(b.set, list);
	fyai_orphans_release(b.set, 1000);
	FYAI_TCHECK(!fyai_orphans_count(b.set));
	FYAI_TCHECK(ended_by(pid));
	/* The child of the shell became ours when the shell ended. */
	got = waitpid(members[0], &status, 0);
	FYAI_TCHECK(got == members[0] ? WIFSIGNALED(status) : errno == ECHILD);
	orphan_close(&b);
	return 0;
}

int orphan_abandon(void)
{
	struct orphan_box b;
	pid_t pid;

	orphan_open(&b);
	pid = leave("kept", "exec sleep 60");
	fyai_orphans_track(b.set, fyai_orphan_children(b.set, b.gb));
	FYAI_TCHECK(fyai_orphans_count(b.set) == 1);
	/* A forked child forgets them and signals none. */
	fyai_orphans_abandon(b.set);
	FYAI_TCHECK(!fyai_orphans_count(b.set));
	FYAI_TCHECK(!kill(pid, 0));
	/* In a namespace of a scope the pids mean nothing outside. */
	fyai_orphan_namespaced(b.set);
	FYAI_TCHECK(!fy_len(fyai_orphan_children(b.set, b.gb)));
	FYAI_TCHECK(!kill(pid, SIGKILL));
	FYAI_TCHECK(ended_by(pid) == SIGKILL);
	orphan_close(&b);
	return 0;
}
