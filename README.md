# scx_interactive — a latency-aware sched_ext scheduler

CSE 506 (Fall 2026) final project, Esha Deo.

`scx_interactive` is a BPF scheduler for Linux `sched_ext`. It sorts tasks
into *interactive* and *batch* classes using sleep/burst EWMAs, serves the
interactive class first from its own global dispatch queue with short slices,
and bounds how long batch work can wait.

## Files

| File | What it is |
|---|---|
| `scx_interactive.bpf.c` | The BPF scheduling policy (my code; skeleton callbacks follow `scx_simple`) |
| `scx_interactive.c` | Userspace loader: command-line tunables, prints counters once a second (adapted from the `scx_simple` loader) |
| `run_one.sh` | Runs one measurement: loads a scheduler, runs the workload, records results |
| `run_suite.sh` | Runs a list of configurations N times each, interleaved |
| `parse.py` | Turns a results directory into `results.csv` and a median/min/max summary |
| `plots.py` | Makes the report's figures from the parsed summaries |

**Borrowed code.** The build system, headers (`scheds/include`) and the
structure of the loader come from the upstream `sched-ext/scx` repository
(GPL-2.0). The classification, two-queue dispatch, age bound, preemption,
CPU-state tracking and statistics in `scx_interactive.bpf.c`, the loader
options and the benchmark scripts are my own work (developed with AI
assistance, as permitted by the course policy).

## Build

Requirements: a kernel with `CONFIG_SCHED_CLASS_EXT=y` and BTF (tested on
Ubuntu kernel 7.0.0-43, x86_64), `clang`, `make`, `libbpf` headers, `bpftool`.

```bash
git clone https://github.com/sched-ext/scx.git    # any recent tree with scheds/c
cp scx_interactive.bpf.c scx_interactive.c scx/scheds/c/
# add scx_interactive to C_SCHEDS in scx/Makefile and scx/scheds/c/Makefile
cd scx && make scx_interactive scx_simple
```

The binary is `build/scheds/c/scx_interactive`.

## Run

```bash
sudo ./build/scheds/c/scx_interactive -i 1000 -b 5000   # slices chosen by the sweep (built-in defaults: 2 ms / 20 ms)
sudo cat /sys/kernel/sched_ext/state              # -> enabled
sudo cat /sys/kernel/sched_ext/root/ops           # -> scx_interactive
# Ctrl-C unloads it and the system returns to EEVDF
```

Options:

```
-i US   interactive slice in microseconds (default 2000)
-b US   batch slice in microseconds (default 20000)
-a N    age bound in batch slices; 0 disables it (default 4)
-C      disable classification (every task is batch)  [ablation]
-p      enable wakeup preemption of batch tasks       [extension]
-m US   minimum batch run time before preemption (default 1000)
```

Every second the loader prints counters: interactive/batch enqueues,
promotions, demotions, age-bound dispatches, and preemption, idle and slice kicks.

## Reproduce the experiments

Needs `schbench`
(`git clone https://git.kernel.org/pub/scm/linux/kernel/git/mason/schbench.git && make`)
and the CPU hog: `gcc -O2 -o hog hog.c`.
Edit the paths at the top of `run_one.sh` (`P=`) if your layout differs.

A config file has one configuration per line: `label scheduler [args]`,
where scheduler is `eevdf`, `simple` or `interactive`. The configs used
in the report are `sweep.cfg`-style slice sweeps, `main_vtx.cfg`
(main comparison + ablations) and `build.cfg`.

```bash
# main comparison + ablations: 4 hogs (one per vCPU), 5 interleaved reps
sudo DUR=20 NSTRESS=4 WARMUP=10 ./run_suite.sh $PWD/results/vtx_main 5 $PWD/main_vtx.cfg
# build workload: 8 x make -j4 of a pristine scx tree, schbench for 15 s alongside
sudo WORKLOAD=build NSTRESS=0 WARMUP=3 ./run_suite.sh $PWD/results/vtx_build2 5 $PWD/build.cfg
python3 parse.py results/vtx_main          # results.csv + summary.json
python3 plots.py results ../report/figs     # needs vtx_main, vtx_sweep_i, vtx_sweep_b
```

Mixed workload per run: `NSTRESS` hog processes (each counts work in a
shared-memory counter, so throughput does not depend on guest CPU-time
accounting) plus `schbench -m 1 -t 2 -F 4 -n 1 -L -s 10000` (wakeup and
request latency).

**VM note.** Run the VM with real hardware virtualization. VirtualBox on
top of Hyper-V (Windows Memory Integrity / VBS on) pauses vCPUs for
seconds and delivers ticks late, which ejects sched_ext schedulers and
makes every measurement meaningless. `run_suite.sh` still sets
`kernel.soft_watchdog=0`, and `run_one.sh` records host pauses
(clocksource "Long readout interval" messages) for each run; every run
in the report had zero.
