CXX      ?= g++
CXXFLAGS ?= -O2 -std=c++17 -Wall -Wextra

all: build/cachesim

build:
	mkdir -p build

build/cachesim: build src/main.cpp src/cache.hpp
	$(CXX) $(CXXFLAGS) src/main.cpp -o $@

build/test_cache: build tests/test_cache.cpp src/cache.hpp
	$(CXX) $(CXXFLAGS) tests/test_cache.cpp -o $@

test: build/test_cache
	./build/test_cache

# the three matmul access patterns through a typical L1 (32 KB, 64 B, 8-way)
demo: build/cachesim
	./build/cachesim --compare -n 256 -b 32 | tee results/demo.txt

# the same naive loop on a direct-mapped vs 8-way vs fully associative cache: watch the conflict misses
assoc: build/cachesim
	@for a in 1 2 8 0; do echo; echo "---- associativity $$a (0 = fully associative) ----"; \
	  ./build/cachesim --gen naive -n 256 -a $$a | grep -E "L1:|misses"; done | tee results/assoc.txt

clean:
	rm -rf build

.PHONY: all test demo assoc clean
