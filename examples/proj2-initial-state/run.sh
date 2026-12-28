#!/usr/bin/env bash
# Run work.xml at time 0 on an array that has already executed proj_2.
#   PROJ2_TRACE=/path/to/proj_2.trace ./run.sh [other-work.xml]
# The proj_2 warm-up runs once; its final state is reused until warmup/ or the trace size changes.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
work=$(realpath "${1:-$here/work.xml}")
trace=$(realpath "${PROJ2_TRACE:?Set PROJ2_TRACE to the proj_2 trace (time, device, LBA, sectors, type)}")
root=${MQSIM_ROOT:-$HOME/mqsim-proj2-initial-state}
mkdir -p "$root/build"

tar -C "$here/../.." --exclude=.git -cf - Makefile src | tar -x -C "$root/build"
make -C "$root/build" -j"${JOBS:-8}" CC_FLAGS='-std=c++11 -O3 -MMD -MP' >"$root/build/make.log" 2>&1 || { tail -30 "$root/build/make.log"; exit 1; }

simulate() { # device.xml work.xml; runs in the current directory
	cp "$1" device.xml
	cp "$2" work.xml
	ln -s "$trace" proj_2.trace
	time "$root/build/MQSim" -i device.xml -w work.xml </dev/null 2>&1 | tee run.log
}

key=$({ cat "$here/warmup/device.xml" "$here/warmup/work.xml"; stat -Lc %s "$trace"; } | sha256sum | cut -c1-12)
state="$root/proj2-$key.state"
if [ ! -f "$state" ]; then
	warm=$(mktemp -d "$root/warmup-XXXXXX")
	echo "Warm-up: $warm"
	(cd "$warm" && simulate "$here/warmup/device.xml" "$here/warmup/work.xml")
	mv "$warm/final.state" "$state"
fi

run=$(mktemp -d "$root/run-XXXXXX")
cd "$run"
ln -s "$state" initial.state
echo "Results: $run"
simulate "$here/device.xml" "$work"
