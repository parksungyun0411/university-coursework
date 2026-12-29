#!/bin/sh
# What it costs to take the log buffer lock a second time in every write.
#
# Wal::bytes_since_reset() runs after each write to decide whether a checkpoint is due. It used to
# take the lock that appends take; now it reads an atomic. This builds both versions ("before" is
# the current source with the lock put back), runs the write workload with 8 threads in turns, and
# then samples each version once and counts which callers the threads wait for a mutex in.
#
# usage: bench/log_lock.sh DIR [REPS]    DIR should be on a RAM disk, or the disk is the limit
set -eu
cd "$(dirname "$0")/.."
dir=$1
reps=${2:-9}
out=build/log_lock
rm -rf "$out"
for v in before after; do
  mkdir -p "$out/$v"
  cp -R src "$out/$v/src"
done
locked='__attribute__((noinline)) uint64_t bytes_since_reset() const { std::lock_guard<std::mutex> lk(buf_mu_); return next_ - base_; }'
sed -i '' "s/uint64_t bytes_since_reset() const {.*}/$locked/" "$out/before/src/wal.hpp"
if cmp -s src/wal.hpp "$out/before/src/wal.hpp"; then echo "could not put the lock back" >&2; exit 1; fi
for v in before after; do
  clang++ -std=c++17 -O2 -DNDEBUG -pthread "-I$out/$v/src" bench/bench_throughput.cpp "$out/$v"/src/*.cpp -o "$out/$v/bench"
done

args="--threads 8 --reps 1 --read-ops 8 --mixed-ops 8 --sync-ops 8"

echo "command: bench/log_lock.sh $dir $reps"
"$out/after/bench" $args --write-ops 8 --dir "$dir" | sed -n '2,4p'
echo
echo "write workload, 8 threads, 2000000 operations per run, ops/s"
i=1
while [ "$i" -le "$reps" ]; do
  for v in before after; do
    n=$("$out/$v/bench" $args --write-ops 2000000 --dir "$dir" | sed -n 's/^  write 8 threads: *\([0-9]*\) ops.*/\1/p')
    echo "$n" >> "$out/$v.txt"
    echo "rep $i $v $n"
  done
  i=$((i + 1))
done
for v in before after; do
  sort -n "$out/$v.txt" | awk -v v="$v" '{a[NR]=$1} END {print v ": median " a[int((NR+1)/2)] ", min " a[1] ", max " a[NR]}'
done
for v in before after; do
  echo
  echo "$v: where threads wait for a mutex (sample, 4 s, 8 threads)"
  "$out/$v/bench" $args --write-ops 5000000 --dir "$dir" > /dev/null &
  sleep 2
  sample $! 4 -file "$out/$v.sample" > /dev/null 2>&1
  wait
  python3 bench/mutex_wait.py "$out/$v.sample"
done
