#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

#include "scheduler.h"

static volatile sig_atomic_t timer_expired;
static volatile sig_atomic_t child_exited;
static volatile sig_atomic_t stop_requested;

/* Forward transition events to /proc/timeshare when kernel module is loaded */
static void log_kernel_event(const char *fmt, ...)
{
	char buf[128];
	va_list ap;
	ssize_t ret;
	int fd;
	int len;

	fd = open("/proc/timeshare", O_WRONLY);
	if (fd < 0)
		return;

	va_start(ap, fmt);
	len = vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);

	if (len > 0) {
		if ((size_t)len >= sizeof(buf))
			len = (int)(sizeof(buf) - 1);
		ret = write(fd, buf, (size_t)len);
		(void)ret;
	}

	close(fd);
}

static void sigalrm_handler(int sig)
{
	(void)sig;
	timer_expired = 1;
}

static void sigchld_handler(int sig)
{
	(void)sig;
	child_exited = 1;
}

static void sigterm_handler(int sig)
{
	(void)sig;
	stop_requested = 1;
}

const char *proc_state_name(enum proc_state state)
{
	switch (state) {
	case PROC_READY:
		return "READY";
	case PROC_RUNNING:
		return "RUNNING";
	case PROC_STOPPED:
		return "STOPPED";
	case PROC_TERMINATED:
		return "TERMINATED";
	default:
		return "UNKNOWN";
	}
}

static int setup_signal_handlers(void)
{
	struct sigaction sa;

	memset(&sa, 0, sizeof(sa));
	sigemptyset(&sa.sa_mask);

	sa.sa_handler = sigalrm_handler;
	sa.sa_flags = SA_RESTART;
	if (sigaction(SIGALRM, &sa, NULL) < 0) {
		perror("sigaction(SIGALRM)");
		return -1;
	}

	sa.sa_handler = sigchld_handler;
	sa.sa_flags = SA_NOCLDSTOP | SA_RESTART;
	if (sigaction(SIGCHLD, &sa, NULL) < 0) {
		perror("sigaction(SIGCHLD)");
		return -1;
	}

	sa.sa_handler = sigterm_handler;
	sa.sa_flags = 0;
	if (sigaction(SIGINT, &sa, NULL) < 0) {
		perror("sigaction(SIGINT)");
		return -1;
	}
	if (sigaction(SIGTERM, &sa, NULL) < 0) {
		perror("sigaction(SIGTERM)");
		return -1;
	}

	return 0;
}

static int configure_timer(int quantum_ms)
{
	struct itimerval timer;

	timer.it_value.tv_sec = quantum_ms / 1000;
	timer.it_value.tv_usec = (quantum_ms % 1000) * 1000;
	timer.it_interval = timer.it_value;

	if (setitimer(ITIMER_REAL, &timer, NULL) < 0) {
		perror("setitimer");
		return -1;
	}

	return 0;
}

static pid_t wait_for_child_stop(pid_t pid, int *status)
{
	pid_t ret;

	do {
		ret = waitpid(pid, status, WUNTRACED);
	} while (ret < 0 && errno == EINTR);

	return ret;
}

static void cleanup_spawned_procs(struct scheduler_ctx *ctx, int count)
{
	int i;

	for (i = 0; i < count; i++) {
		if (ctx->procs[i].pid > 0 &&
		    ctx->procs[i].state != PROC_TERMINATED) {
			kill(ctx->procs[i].pid, SIGKILL);
			while (waitpid(ctx->procs[i].pid, NULL, 0) < 0 &&
			       errno == EINTR)
				;
			ctx->procs[i].state = PROC_TERMINATED;
		}
	}
}

int scheduler_init(struct scheduler_ctx *ctx, int nr_procs, int quantum_ms)
{
	int step_delay_ms;
	int i;

	if (!ctx || nr_procs < 1 || nr_procs > MAX_PROCS)
		return -1;
	if (quantum_ms < MIN_QUANTUM_MS || quantum_ms > MAX_QUANTUM_MS)
		return -1;

	memset(ctx, 0, sizeof(*ctx));
	ctx->nr_procs = nr_procs;
	ctx->active_procs = nr_procs;
	ctx->curr_idx = -1;
	ctx->quantum_ms = quantum_ms;

	/* Set per-step work to 60% of quantum so processes span multiple slices */
	step_delay_ms = (quantum_ms * 3) / 5;
	if (step_delay_ms < 1)
		step_delay_ms = 1;

	printf("\n=== Process Table Init (%d processes, %d ms quantum) ===\n",
	       nr_procs, quantum_ms);

	for (i = 0; i < nr_procs; i++) {
		int steps = BASE_WORK_STEPS + (i % 3);
		int status = 0;
		pid_t pid;

		fflush(NULL);
		pid = fork();

		if (pid < 0) {
			perror("fork");
			cleanup_spawned_procs(ctx, i);
			return -1;
		}

		if (pid == 0)
			worker_run(i + 1, steps, step_delay_ms);

		ctx->procs[i].id = i + 1;
		ctx->procs[i].pid = pid;
		ctx->procs[i].total_steps = steps;
		ctx->procs[i].slices_used = 0;
		ctx->procs[i].state = PROC_READY;

		if (wait_for_child_stop(pid, &status) < 0 ||
		    !WIFSTOPPED(status)) {
			perror("waitpid");
			cleanup_spawned_procs(ctx, i + 1);
			return -1;
		}

		printf("[INIT] P%d (PID %d) | State: %-6s | Steps: %d\n",
		       ctx->procs[i].id, (int)pid,
		       proc_state_name(ctx->procs[i].state), steps);
		log_kernel_event("INIT P%d pid=%d state=READY steps=%d\n",
				 ctx->procs[i].id, (int)pid, steps);
	}

	return 0;
}

static int find_next_runnable(const struct scheduler_ctx *ctx)
{
	int i;

	for (i = 1; i <= ctx->nr_procs; i++) {
		int idx = (ctx->curr_idx + i) % ctx->nr_procs;
		enum proc_state st = ctx->procs[idx].state;

		if (st == PROC_READY || st == PROC_STOPPED)
			return idx;
	}

	return -1;
}

static int check_child_terminated(struct scheduler_ctx *ctx,
				  struct proc_control_block *proc)
{
	int status = 0;
	pid_t ret;

	do {
		ret = waitpid(proc->pid, &status, WNOHANG);
	} while (ret < 0 && errno == EINTR);

	if (ret == proc->pid && (WIFEXITED(status) || WIFSIGNALED(status))) {
		configure_timer(0);
		proc->state = PROC_TERMINATED;
		ctx->active_procs--;
		printf("[SCHEDULER] P%d (PID %d) finished -> TERMINATED (%d left)\n",
		       proc->id, (int)proc->pid, ctx->active_procs);
		log_kernel_event("TERMINATE P%d pid=%d state=TERMINATED left=%d\n",
				 proc->id, (int)proc->pid, ctx->active_procs);
		return 1;
	}

	return 0;
}

static int preempt_running_proc(struct scheduler_ctx *ctx,
				struct proc_control_block *proc)
{
	int status = 0;

	if (kill(proc->pid, SIGSTOP) < 0 && errno != ESRCH) {
		perror("kill(SIGSTOP)");
		return -1;
	}

	if (wait_for_child_stop(proc->pid, &status) < 0) {
		perror("waitpid");
		return -1;
	}

	ctx->total_ticks++;
	printf("[TIMER] Tick #%d (%d ms quantum expired) -> SIGALRM received\n",
	       ctx->total_ticks, ctx->quantum_ms);

	if (WIFEXITED(status) || WIFSIGNALED(status)) {
		proc->state = PROC_TERMINATED;
		ctx->active_procs--;
		printf("[SCHEDULER] P%d (PID %d) exited -> TERMINATED (%d left)\n",
		       proc->id, (int)proc->pid, ctx->active_procs);
		log_kernel_event("TERMINATE P%d pid=%d state=TERMINATED left=%d\n",
				 proc->id, (int)proc->pid, ctx->active_procs);
	} else if (WIFSTOPPED(status)) {
		proc->state = PROC_STOPPED;
		printf("[SCHEDULER] Preempted P%d (PID %d) SIGSTOP -> STOPPED\n",
		       proc->id, (int)proc->pid);
		log_kernel_event("PREEMPT P%d pid=%d tick=%d state=STOPPED\n",
				 proc->id, (int)proc->pid, ctx->total_ticks);
	}

	return 0;
}

int scheduler_run(struct scheduler_ctx *ctx)
{
	if (!ctx)
		return -1;

	timer_expired = 0;
	child_exited = 0;
	stop_requested = 0;

	if (setup_signal_handlers() < 0) {
		cleanup_spawned_procs(ctx, ctx->nr_procs);
		return -1;
	}

	printf("\n=== Starting Round-Robin Time-Sharing Scheduler ===\n");

	while (ctx->active_procs > 0) {
		struct proc_control_block *proc;
		int next_idx = find_next_runnable(ctx);

		if (next_idx < 0)
			break;

		ctx->curr_idx = next_idx;
		proc = &ctx->procs[next_idx];
		proc->state = PROC_RUNNING;
		proc->slices_used++;
		ctx->context_switches++;

		printf("\n[SCHEDULER] Dispatch P%d (PID %d) | Slice #%d -> SIGCONT\n",
		       proc->id, (int)proc->pid, proc->slices_used);
		log_kernel_event("DISPATCH P%d pid=%d slice=%d state=RUNNING\n",
				 proc->id, (int)proc->pid, proc->slices_used);

		timer_expired = 0;
		child_exited = 0;

		if (configure_timer(ctx->quantum_ms) < 0) {
			cleanup_spawned_procs(ctx, ctx->nr_procs);
			return -1;
		}

		if (kill(proc->pid, SIGCONT) < 0) {
			perror("kill(SIGCONT)");
			configure_timer(0);
			cleanup_spawned_procs(ctx, ctx->nr_procs);
			return -1;
		}

		while (!timer_expired && !stop_requested) {
			child_exited = 0;
			if (check_child_terminated(ctx, proc))
				break;
			if (timer_expired || child_exited || stop_requested)
				continue;
			pause();
		}

		configure_timer(0);

		if (stop_requested) {
			printf("\n[SCHEDULER] Signal received, cleaning up...\n");
			cleanup_spawned_procs(ctx, ctx->nr_procs);
			return -1;
		}

		if (proc->state == PROC_RUNNING &&
		    preempt_running_proc(ctx, proc) < 0) {
			cleanup_spawned_procs(ctx, ctx->nr_procs);
			return -1;
		}
	}

	configure_timer(0);
	printf("\n=== All Worker Processes Completed ===\n");
	return 0;
}

void scheduler_print_summary(const struct scheduler_ctx *ctx)
{
	int i;

	if (!ctx)
		return;

	printf("\n+-------------------------------------------------------+\n");
	printf("|             TIME-SHARING SIMULATION SUMMARY           |\n");
	printf("+---------+----------+--------------+--------+----------+\n");
	printf("| Process |   PID    | Final State  | Steps  |  Slices  |\n");
	printf("+---------+----------+--------------+--------+----------+\n");

	for (i = 0; i < ctx->nr_procs; i++) {
		const struct proc_control_block *p = &ctx->procs[i];

		printf("|   P%-4d | %-8d | %-12s | %-6d | %-8d |\n",
		       p->id, (int)p->pid, proc_state_name(p->state),
		       p->total_steps, p->slices_used);
	}

	printf("+---------+----------+--------------+--------+----------+\n");
	printf("| Time Quantum     : %-6d ms                          |\n",
	       ctx->quantum_ms);
	printf("| Timer Interrupts : %-6d (SIGALRM ticks)             |\n",
	       ctx->total_ticks);
	printf("| Context Switches : %-6d (SIGCONT dispatches)        |\n",
	       ctx->context_switches);
	printf("+-------------------------------------------------------+\n");
}
