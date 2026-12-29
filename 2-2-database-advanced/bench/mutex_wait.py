"""Adds up the mutex waits in the output of macOS `sample`, grouped by the caller in the engine."""
import collections
import re
import sys

waits = collections.Counter()
threads = 0
stack = []
in_graph = False
for line in open(sys.argv[1]):
    if line.startswith("Call graph"):
        in_graph = True
    elif line.startswith("Total number"):
        break
    elif in_graph:
        m = re.match(r"^([ +!:|]*)(\d+) (.+?)(?:  \(in |$)", line)
        if not m:
            continue
        depth, count, name = len(m[1]), int(m[2]), m[3]
        while stack and stack[-1][0] >= depth:
            stack.pop()
        if name.startswith("Thread_") and "main-thread" not in name:
            threads += count
        if "__psynch_mutexwait" in name:
            callers = [n for _, n in stack if "kvdb::" in n or "shared_mutex" in n]
            waits[re.sub(r"\(.*", "", callers[-1])] += count
        stack.append((depth, name))

total = sum(waits.values())
print(f"samples of worker threads: {threads}, waiting for a mutex: {total} ({100 * total / threads:.0f}%)")
for name, count in waits.most_common():
    print(f"  {count:6d}  {100 * count / total:5.1f}% of waits  {name}")
