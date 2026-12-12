#!/bin/bash
OUT=$1; LABEL=$2; SCHED=$3; shift 3
DUR=${DUR:-20}; WORKLOAD=${WORKLOAD:-mixed}
SCHARGS=${SCHARGS:--m 1 -t 2 -F 4 -n 1 -L -s 10000}
P=/home/esha/scheduler-project
BIN=$P/scx_interactive/build/scheds/c
SCHB=$P/tools/schbench/schbench
mkdir -p "$OUT"
log() { echo "$(date +%T) $LABEL: $*" >> "$OUT/progress.log"; sync; }
state() { cat /sys/kernel/sched_ext/state; }
hog_work() {
	local t=0 f
	for f in /dev/shm/hog*; do
		t=$((t + $(od -An -t u8 -N8 "$f" | tr -d ' ')))
	done
	echo $t
}
mono() { cut -d' ' -f1 /proc/uptime; }

SPID=""
if [ "$SCHED" != eevdf ]; then
	timeout -s INT $((DUR + 200)) "$BIN/scx_$SCHED" "$@" > "$OUT/$LABEL.sched.log" 2>&1 &
	SPID=$!
	for i in $(seq 50); do [ "$(state)" = enabled ] && break; sleep 0.2; done
	if [ "$(state)" != enabled ]; then log "FAILED to enable"; kill -INT $SPID; exit 1; fi
fi
sleep 2
read -r _ C0 < <(grep '^ctxt' /proc/stat); T0=$(mono); T0S=$(date +%s); H0=$(hog_work)

if [ "$WORKLOAD" = mixed ]; then
	$SCHB $SCHARGS -r "$DUR" > "$OUT/$LABEL.sch.txt" 2>&1
else
	B=$P/reference/scx-c-examples
	make -C "$B" clean > /dev/null 2>&1
	$SCHB $SCHARGS -r 15 > "$OUT/$LABEL.sch.txt" 2>&1 &
	SBP=$!
	BS=$(mono)
	for _k in $(seq ${BUILDN:-8}); do make -C "$B" clean > /dev/null 2>&1; make -C "$B" -j4 all >> "$OUT/$LABEL.build.txt" 2>&1; done
	BE=$(mono)
	wait $SBP
	echo "build_s=$(echo "$BE - $BS" | bc)" > "$OUT/$LABEL.build_time"
fi

read -r _ C1 < <(grep '^ctxt' /proc/stat); T1=$(mono); H1=$(hog_work)
{
	echo "ctxt_per_s=$(echo "($C1 - $C0) / ($T1 - $T0)" | bc)"
	echo "wall_s=$(echo "$T1 - $T0" | bc)"
	echo "hog_work_s=$(echo "scale=1; ($H1 - $H0) / ($T1 - $T0)" | bc)"
	HS=$(journalctl -k --no-pager --since "@$T0S" | grep -o "Long readout interval.*cs_nsec: [0-9]*" | grep -o "[0-9]*$")
	echo "host_stalls=$(echo -n "$HS" | grep -c .)"
	echo "host_stall_max_ms=$(echo "$HS" | sort -n | tail -1 | awk '{printf "%d", $1/1000000}')"
} > "$OUT/$LABEL.ctxt"

if [ -n "$SPID" ]; then
	echo "state_at_end=$(state)" >> "$OUT/$LABEL.ctxt"
	bpftool -j prog show > "$OUT/$LABEL.bpf.json" 2>/dev/null
	kill -INT $SPID; wait $SPID
	for i in $(seq 50); do [ "$(state)" = disabled ] && break; sleep 0.2; done
fi
log "done ($(tr '\n' ' ' < "$OUT/$LABEL.ctxt"))"
sleep 2
