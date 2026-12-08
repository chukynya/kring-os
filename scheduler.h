#ifndef SCHEDULER_H
#define SCHEDULER_H

#include <sys/types.h>

#define MAX_PROCS		10
#define MIN_QUANTUM_MS		10
#define MAX_QUANTUM_MS		10000
#define BASE_WORK_STEPS		3

enum proc_state {
	PROC_READY = 0,
	PROC_RUNNING,
	PROC_STOPPED,
	PROC_TERMINATED
};

struct proc_control_block {
	int id;
	pid_t pid;
	int total_steps;
	int slices_used;
	enum proc_state state;
};

struct scheduler_ctx {
	struct proc_control_block procs[MAX_PROCS];
	int nr_procs;
	int active_procs;
	int curr_idx;
	int quantum_ms;
	int total_ticks;
	int context_switches;
};

void worker_run(int proc_id, int total_steps, int step_delay_ms);

int scheduler_init(struct scheduler_ctx *ctx, int nr_procs, int quantum_ms);
int scheduler_run(struct scheduler_ctx *ctx);
void scheduler_print_summary(const struct scheduler_ctx *ctx);
const char *proc_state_name(enum proc_state state);

#endif
