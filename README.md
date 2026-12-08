# UNIX Time-Sharing Scheduler & `/proc` Kernel Module

An Operating Systems assignment implementing a Round-Robin (RR) time-sharing scheduler simulator in C on Linux, integrated with a loadable kernel module (`kmod/timeshare_kmod.c`) that exposes `/proc/timeshare` for logging scheduler events in kernel space.

## 1. How It Works

### User-Space Round-Robin Scheduler (`timeshare_sim`)
1. **Process Initialization**: `scheduler_init()` spawns `N` worker processes (`1..10`) via `fork()`. Each worker immediately calls `raise(SIGSTOP)` so all children start in the `READY` state before any workload runs.
2. **Time Slice & Preemption**: `scheduler_run()` selects the next `READY` or `STOPPED` process in circular Round-Robin order, arms a real-time interval timer via `setitimer(ITIMER_REAL)` for the configured time quantum (`10..10000 ms`), and dispatches the worker with `SIGCONT` (`RUNNING`).
3. **Context Switching**:
   - If the time quantum expires first, `SIGALRM` wakes the scheduler, which preempts the active child using `SIGSTOP` (`STOPPED`) and moves to the next runnable process.
   - If the child finishes all workload steps before the quantum expires, `SIGCHLD` wakes the scheduler early and `waitpid()` reaps the process (`TERMINATED`).
4. **Execution Summary**: Once all children finish, `scheduler_print_summary()` prints a table showing each process's PID, final state, completed steps, slices used, total timer interrupts, and context switches.

### Kernel-Space `/proc/timeshare` Module (`timeshare_kmod.ko`)
- Registers `/proc/timeshare` using `proc_create()` and `struct proc_ops`.
- **Write handler (`timeshare_proc_write`)**: Receives transition strings (`INIT`, `DISPATCH`, `PREEMPT`, `TERMINATE`) written by `scheduler.c`, copies user memory safely via `copy_from_user()`, updates mutex-protected counters, and logs each event to the kernel ring buffer (`dmesg`) via `pr_info()`.
- **Read handler (`timeshare_proc_show`)**: Formats the active module status, total logged events, and most recent transition via `seq_printf()` when reading `/proc/timeshare`.
- If the kernel module is not loaded, `/proc/timeshare` is absent and `timeshare_sim` runs normally in user space without root access.

## 2. Repository Layout

| File | Description |
| :--- | :--- |
| `main.c` | CLI argument and interactive prompt parsing with bounds checking. |
| `scheduler.h` | Process states, Process Control Block (`struct proc_control_block`), and scheduler context definitions. |
| `scheduler.c` | Round-Robin scheduling loop, signal/timer handlers, and `/proc/timeshare` writer. |
| `worker.c` | Child worker workload loop and progress output. |
| `kmod/timeshare_kmod.c` | Loadable Linux kernel module providing `/proc/timeshare`. |
| `Makefile` / `kmod/Makefile` | Build targets for user space, automated tests, and kernel module compilation. |

## 3. Environment & Software Requirements

This project requires Linux for POSIX signal/timer scheduling and Linux kernel headers for building the `.ko` module.

### Running on Windows (via Linux VM)
- **Required Host Software**:
  - **VirtualBox** or **VMware Workstation**
  - **Guest OS ISO**: Debian 12/13 (`netinst`, amd64) or Ubuntu LTS (amd64)
  - *(WSL2 supports compiling and running `./timeshare_sim`, but a full Linux VM is required to load `timeshare_kmod.ko` with `insmod`.)*
- **Recommended VM Resources**: 1-2 vCPUs, 1-2 GB RAM, 10-20 GB disk.
- **Required Packages (inside the Debian/Ubuntu VM)**:
  ```bash
  sudo apt update
  sudo apt install -y build-essential linux-headers-$(uname -r) git
  ```

### Running on Linux (Native or VM)
You can run directly on a Linux host or inside an isolated VM (**Virt-Manager / QEMU-KVM** or **VirtualBox**). Install `gcc`, `make`, `git`, and matching kernel headers:

- **Debian / Ubuntu**:
  ```bash
  sudo apt update
  sudo apt install -y build-essential linux-headers-$(uname -r) git
  ```
- **Fedora / RHEL**:
  ```bash
  sudo dnf install -y gcc make kernel-devel-$(uname -r) git
  ```
- **Arch Linux**:
  ```bash
  sudo pacman -S --needed base-devel linux-headers git
  ```

## 4. Build, Run & Verification Guide

### A. User-Space Simulator (No Root Needed)
```bash
# Clone repository (if not already downloaded)
git clone https://github.com/chukynya/kring-os.git
cd kring-os

# Compile timeshare_sim
make

# Run interactively (prompts for process count and quantum in ms)
./timeshare_sim

# Or run directly with CLI arguments: ./timeshare_sim <num_processes> <quantum_ms>
./timeshare_sim 3 50

# Run automated validation tests
make test
```

### B. Kernel Module Integration (`root` / `sudo` Required)
```bash
# 1. Build kmod/timeshare_kmod.ko against the running kernel
make kmod

# 2. Load the module and verify /proc/timeshare
sudo insmod kmod/timeshare_kmod.ko
lsmod | grep timeshare
cat /proc/timeshare

# 3. Run the scheduler so state transitions are written to /proc/timeshare
./timeshare_sim 3 50

# 4. Inspect logged telemetry and kernel logs
cat /proc/timeshare
sudo dmesg | tail -n 20

# 5. Unload the module cleanly
sudo rmmod timeshare_kmod
```

### C. Clean Build Files
```bash
make clean
make kmod-clean
```

## 5. Example Output

### `./timeshare_sim 3 50`
```text
=== Process Table Init (3 processes, 50 ms quantum) ===
[INIT] P1 (PID 219) | State: READY  | Steps: 3
[INIT] P2 (PID 220) | State: READY  | Steps: 4
[INIT] P3 (PID 221) | State: READY  | Steps: 5

=== Starting Round-Robin Time-Sharing Scheduler ===

[SCHEDULER] Dispatch P1 (PID 219) | Slice #1 -> SIGCONT
  [WORKER P1 | PID 219] Step 1/3 [####........]  33%
[TIMER] Tick #1 (50 ms quantum expired) -> SIGALRM received
[SCHEDULER] Preempted P1 (PID 219) SIGSTOP -> STOPPED
...
+-------------------------------------------------------+
|             TIME-SHARING SIMULATION SUMMARY           |
+---------+----------+--------------+--------+----------+
| Process |   PID    | Final State  | Steps  |  Slices  |
+---------+----------+--------------+--------+----------+
|   P1    | 219      | TERMINATED   | 3      | 2        |
|   P2    | 220      | TERMINATED   | 4      | 3        |
|   P3    | 221      | TERMINATED   | 5      | 4        |
+---------+----------+--------------+--------+----------+
| Time Quantum     : 50     ms                          |
| Timer Interrupts : 6      (SIGALRM ticks)             |
| Context Switches : 9      (SIGCONT dispatches)        |
+-------------------------------------------------------+
```

### `cat /proc/timeshare` & `dmesg`
```text
$ cat /proc/timeshare
Kernel Module : timeshare_kmod (ACTIVE)
Events Logged : 21
Last Event    : TERMINATE P3 pid=221 state=TERMINATED left=0

$ sudo dmesg | tail -n 4
[  142.185204] timeshare_kmod: event #19: PREEMPT P3 pid=221 tick=6 state=STOPPED
[  142.185340] timeshare_kmod: event #20: DISPATCH P3 pid=221 slice=4 state=RUNNING
[  142.215610] timeshare_kmod: event #21: TERMINATE P3 pid=221 state=TERMINATED left=0
```
