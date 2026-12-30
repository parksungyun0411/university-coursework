# make test   build and run every test (optimised, assertions on)
# make asan   every test under AddressSanitizer + UndefinedBehaviorSanitizer
# make tsan   the concurrency test under ThreadSanitizer
# make bench  throughput measurement, 1/2/4/8 threads (writes tens of GB of log in total;
#             BENCH_ARGS="--dir PATH ..." picks another disk)
# make bench-read  threads reading one database against one database per thread
# make mutants  put eleven defects into the engine, one at a time, and expect the tests to notice
# make check  test + asan + tsan

CXX := clang++
.DEFAULT_GOAL := all
BASE := -std=c++17 -Wall -Wextra -Wpedantic -Wshadow -Isrc -Itests -pthread

rel_FLAGS := -O2 -g
asan_FLAGS := -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer
tsan_FLAGS := -O1 -g -fsanitize=thread
bench_FLAGS := -O2 -DNDEBUG

SRC := $(wildcard src/*.cpp)
HDR := $(wildcard src/*.hpp)
TEST_HDR := $(wildcard tests/*.hpp)
TESTS := test_tree test_buffer_pool test_wal test_concurrency

define variant
$(1)_OBJ := $$(patsubst src/%.cpp,build/$(1)/%.o,$$(SRC))
build/$(1)/%.o: src/%.cpp $$(HDR)
	@mkdir -p build/$(1)
	$$(CXX) $$(BASE) $$($(1)_FLAGS) -c $$< -o $$@
build/$(1)/test_%: tests/test_%.cpp $$($(1)_OBJ) $$(TEST_HDR)
	$$(CXX) $$(BASE) $$($(1)_FLAGS) $$< $$($(1)_OBJ) -o $$@
endef
$(foreach v,rel asan tsan bench,$(eval $(call variant,$(v))))

build/bench/bench_%: bench/bench_%.cpp bench/run_info.hpp $(bench_OBJ)
	$(CXX) $(BASE) $(bench_FLAGS) $< $(bench_OBJ) -o $@

.PHONY: all test asan tsan bench bench-read check mutants clean
.SECONDARY:
all: $(addprefix build/rel/,$(TESTS)) build/bench/bench_throughput build/bench/bench_read_scaling

test: $(addprefix build/rel/,$(TESTS))
	@set -e; for t in $^; do echo "== $$t"; ./$$t; done

asan: $(addprefix build/asan/,$(TESTS))
	@set -e; for t in $^; do echo "== $$t (asan+ubsan)"; \
	  ASAN_OPTIONS=halt_on_error=1:abort_on_error=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
	  KVDB_TEST_SCALE=0.5 ./$$t; done

tsan: build/tsan/test_concurrency
	@echo "== $< (tsan)"
	@TSAN_OPTIONS=halt_on_error=1 KVDB_TEST_SCALE=0.25 ./$<

BENCH_ARGS ?= --threads 1,2,4,8 --reps 5
bench: build/bench/bench_throughput
	./build/bench/bench_throughput $(BENCH_ARGS)
bench-read: build/bench/bench_read_scaling
	./$<

check: test asan tsan

mutants:
	python3 tests/mutation_check.py

clean:
	rm -rf build
