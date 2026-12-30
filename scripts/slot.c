// slot CMD...: run CMD in one of the machine's places for heavy jobs, one per core. Every build, check script and worktree takes its places from the
// same folder, so the load stays at or below the number of cores however many of them run side by side.
//   YMM_SLOTS=N     this job may only take the first N places (background checks leave the rest to builds)
//   YMM_IN_SLOT=1   set for CMD: what it starts runs in its place
// CMD runs at idle priority (processor and disk).
// Under the name of a compiler (a link called c++, g++, ... in front of PATH) it runs that compiler of /usr/bin in a place.
// Build: cc -O1 -o slot scripts/slot.c        The Python scripts take the same places (Slots in scripts/transpile_check.py).
#define _GNU_SOURCE
#include <fcntl.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

// more runnable programs than cores already (some take no place), or little memory left: one job at a time then
static int full(long cores) {
	long run = 0, kb = 1L << 40;
	FILE *f = fopen("/proc/loadavg", "r");
	if (f) { if (fscanf(f, "%*f %*f %*f %ld", &run) != 1) run = 0; fclose(f); }
	if ((f = fopen("/proc/meminfo", "r"))) { if (fscanf(f, "MemTotal: %*d kB MemFree: %*d kB MemAvailable: %ld", &kb) != 1) kb = 1L << 40; fclose(f); }
	return run > cores || kb < 1500000;
}

int main(int argc, char **argv) {
	const char *me = strrchr(argv[0], '/') ? strrchr(argv[0], '/') + 1 : argv[0];
	char real[256];
	if (strcmp(me, "slot")) snprintf(real, sizeof real, "/usr/bin/%s", me), argv[0] = real;
	else if (argc < 2) return fprintf(stderr, "usage: slot command...\n"), 2;
	else argv++;
	if (getenv("YMM_IN_SLOT")) return execvp(argv[0], argv), perror(argv[0]), 127;
	const char *dir = "/tmp/ymm-slots", *lim = getenv("YMM_SLOTS");
	const long cores = sysconf(_SC_NPROCESSORS_ONLN);
	long n = lim && atol(lim) > 0 && atol(lim) < cores ? atol(lim) : cores;
	mkdir(dir, 0777);
	for (int fd = -1; fd < 0;) {
		for (long i = full(cores) ? 1 : n; i > 0 && fd < 0; i--) { // from the top: the places background checks may not take go first
			char p[64];
			snprintf(p, sizeof p, "%s/%ld", dir, i);
			fd = open(p, O_RDWR | O_CREAT | O_CLOEXEC, 0666);
			if (fd < 0) return perror(p), 125;
			if (flock(fd, LOCK_EX | LOCK_NB)) close(fd), fd = -1;
		}
		if (fd < 0) usleep(20000 + rand() % 20000);
	}
	setenv("YMM_IN_SLOT", "1", 1);
	// the person at the machine goes first: CMD gets the processor and the disk only when nothing else wants them
	struct sched_param none = {0};
	sched_setscheduler(0, SCHED_IDLE, &none);
	syscall(SYS_ioprio_set, 1, 0, 3 << 13);
	int lto = 0;
	for (char **a = argv; *a; a++) lto = !strcmp(*a, "-c") ? -1 : lto == 0 && !strncmp(*a, "-flto", 5) ? 1 : lto;
	if (lto > 0) { // a link that optimizes starts one thread per CPU it may use
		cpu_set_t few;
		CPU_ZERO(&few);
		for (int i = 0; i < 4 && i < cores; i++) CPU_SET(i, &few);
		sched_setaffinity(0, sizeof few, &few);
	}
	pid_t c = fork(); // this process keeps the place: CMD does not see an open file it does not expect
	if (!c) {
		prctl(PR_SET_PDEATHSIG, SIGTERM);
		execvp(argv[0], argv);
		perror(argv[0]);
		_exit(127);
	}
	signal(SIGINT, SIG_IGN);
	int st = 0;
	waitpid(c, &st, 0);
	return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
}
