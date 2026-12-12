#!/bin/bash
OUT=$1; REPS=$2; CFG=$3
D=$(dirname "$(readlink -f "$0")")
mkdir -p "$OUT"
sysctl -qw kernel.bpf_stats_enabled=1
sysctl -qw kernel.soft_watchdog=0
mapfile -t CONFIGS < "$CFG"

rm -f /dev/shm/hog*
HOGS=""
for i in $(seq "${NSTRESS:-2}"); do "$D/hog" /dev/shm/hog$i & HOGS="$HOGS $!"; done
echo "$(date +%T) warmup ${WARMUP:-45}s (hogs$HOGS)" >> "$OUT/progress.log"
sleep "${WARMUP:-45}"

for r in $(seq "$REPS"); do
	for line in "${CONFIGS[@]}"; do
		set -- $line
		label=$1; shift
		"$D/run_one.sh" "$OUT" "${label}_r$r" "$@"
	done
done
kill $HOGS
echo "SUITE_DONE" >> "$OUT/progress.log"
chown -R esha:esha "$OUT"; sync
