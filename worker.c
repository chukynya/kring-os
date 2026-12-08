#define _POSIX_C_SOURCE 200809L

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#include "scheduler.h"

/* Sleep in small increments so SIGSTOP/SIGCONT pauses and resumes mid-step */
static void simulate_cpu_work(int duration_ms)
{
	struct timespec req;
	int remaining_ms;
	int tick_ms;

	tick_ms = (duration_ms < 50) ? 1 : 5;
	remaining_ms = duration_ms;

	while (remaining_ms > 0) {
		int slice = (remaining_ms < tick_ms) ? remaining_ms : tick_ms;

		req.tv_sec = slice / 1000;
		req.tv_nsec = (long)(slice % 1000) * 1000000L;
		nanosleep(&req, NULL);
		remaining_ms -= slice;
	}
}

static void print_progress_bar(int proc_id, pid_t pid, int step,
			       int total_steps)
{
	char bar[13];
	int bar_width = 12;
	int filled = (step * bar_width) / total_steps;
	int percent = (step * 100) / total_steps;
	int i;

	for (i = 0; i < bar_width; i++)
		bar[i] = (i < filled) ? '#' : '.';
	bar[bar_width] = '\0';

	printf("  [WORKER P%d | PID %d] Step %d/%d [%s] %3d%%\n",
	       proc_id, (int)pid, step, total_steps, bar, percent);
	fflush(stdout);
}

void worker_run(int proc_id, int total_steps, int step_delay_ms)
{
	pid_t my_pid = getpid();
	int step;

	setvbuf(stdout, NULL, _IOLBF, 0);

	/* Wait for parent scheduler to dispatch first slice via SIGCONT */
	raise(SIGSTOP);

	for (step = 1; step <= total_steps; step++) {
		simulate_cpu_work(step_delay_ms);
		print_progress_bar(proc_id, my_pid, step, total_steps);
	}

	printf("  [WORKER P%d | PID %d] Completed %d/%d steps. Exiting.\n",
	       proc_id, (int)my_pid, total_steps, total_steps);
	fflush(stdout);
	exit(EXIT_SUCCESS);
}
