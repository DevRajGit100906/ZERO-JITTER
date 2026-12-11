# The same engine, built for Linux: natively for checking determinism, or on/for the
# board with CXX=riscv64-linux-gnu-g++ for Phase 10's comparison.
CXX ?= g++
B   ?= ../../build/linux
FLAGS := -std=c++20 -O2 -g -Wall -Wextra -I../../engine -pthread $(if $(USE_TIME),-DZJ_USE_TIME)

all: $B/engine $B/test_engine $B/noise
$B/%: %.cpp $(wildcard ../../engine/*.hpp)
	@mkdir -p $(@D)
	$(CXX) $(FLAGS) -o $@ $<
.PHONY: all
