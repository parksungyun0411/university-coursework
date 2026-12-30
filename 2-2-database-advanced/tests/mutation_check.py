"""Checks that the tests notice broken code: puts one defect at a time into a copy of the engine
and runs the test programs until one of them fails or hangs.

usage: python3 tests/mutation_check.py      (takes a few minutes, leaves everything in build/)
"""
import datetime
import os
import pathlib
import re
import shutil
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
WORK = ROOT / "build" / "mutation"
TESTS = ["test_tree", "test_buffer_pool", "test_wal", "test_concurrency"]
HANG_SECONDS = 45

# (defect, file, original code, broken code)
DEFECTS = [
    ("put returns without waiting for fsync", "db.cpp",
     "Lsn end = tree_->put(key, value, OpTag{});\n    if (opt_.sync_commit) wal_->sync_until(end);",
     "tree_->put(key, value, OpTag{});"),
    ("a page is written before its log record", "buffer_pool.cpp",
     "if (wal_ != nullptr && h->lsn != 0) wal_->sync_until(h->lsn);", ""),
    ("recovery does not finish committed batches", "db.cpp",
     "if (kv.second.done[i]) continue;", "continue;"),
    ("recovery trusts log records that were never synced", "wal.cpp",
     "  file_->sync();\n  buf_.clear();", "  if (size > pos) file_->sync();\n  buf_.clear();"),
    ("opening trusts a log name that was never synced", "wal.cpp", "  env_.sync_dir(path_);\n", ""),
    ("a checkpoint drops the log before the pages are synced", "buffer_pool.cpp",
     "  file_.sync();\n", ""),
    ("writes go on after a failed checkpoint", "db.cpp",
     "stopped_ = true;  // a retried", "// a retried"),
    ("writes go on after a batch stopped part way", "db.cpp",
     "stopped_ = true;  // committed", "// committed"),
    ("a reader lets go of the parent before latching the child", "bplus_tree.cpp",
     "    Frame* next = op.latch(child(cur->data, route(cur->data, key)), false);\n"
     "    op.release_before(next);",
     "    PageId id = child(cur->data, route(cur->data, key));\n"
     "    op.release_all();\n    Frame* next = op.latch(id, false);"),
    ("a delete waits for the left sibling's latch", "bplus_tree.cpp",
     "op.try_latch_exclusive(child(cur->data, static_cast<uint16_t>(slot - 1)))",
     "op.latch(child(cur->data, static_cast<uint16_t>(slot - 1)), true)"),
    ("a leaf merge does not fix the leaf chain", "bplus_tree.cpp",
     "      hdr(l)->link = hdr(r)->link;\n", ""),
]


def first_failure(src):
    """Name of the first test program that notices, with its message, or None."""
    env = {**os.environ, "KVDB_TEST_SCALE": "0.5", "TMPDIR": f"{WORK}/"}
    build = ["clang++", "-std=c++17", "-O2", "-w", "-pthread", f"-I{src}", f"-I{ROOT / 'tests'}"]
    subprocess.run([*build, "-c", *map(str, sorted(src.glob("*.cpp")))], cwd=WORK, check=True)
    objects = [str(o) for o in sorted(WORK.glob("*.o"))]
    for test in TESTS:
        exe = WORK / test
        subprocess.run([*build, str(ROOT / "tests" / f"{test}.cpp"), *objects, "-o", str(exe)], check=True)
        try:
            r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=HANG_SECONDS, env=env)
        except subprocess.TimeoutExpired:
            return f"{test}: no progress after {HANG_SECONDS} s (deadlock)"
        if r.returncode != 0:
            lines = r.stderr.strip().splitlines() or ["no message"]
            return f"{test}: {re.sub(r'^.*/', '', lines[-1])}"
    return None


print("command: python3 tests/mutation_check.py")
print(f"date: {datetime.datetime.now().astimezone():%Y-%m-%d %H:%M:%S %z}")
missed = 0
for defect, file, original, broken in DEFECTS:
    shutil.rmtree(WORK, ignore_errors=True)
    shutil.copytree(ROOT / "src", WORK / "src")
    code = (WORK / "src" / file).read_text()
    if code.count(original) != 1:
        sys.exit(f"{defect}: the code to break is not in {file} exactly once")
    (WORK / "src" / file).write_text(code.replace(original, broken))
    found = first_failure(WORK / "src")
    missed += found is None
    print(f"{'MISSED' if found is None else 'caught'}  {defect}\n          {found or ''}", flush=True)
print(f"{len(DEFECTS) - missed} of {len(DEFECTS)} defects caught")
sys.exit(missed != 0)
