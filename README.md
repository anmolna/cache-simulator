# Cache Simulator (C++)

A small set-associative cache simulator. Feed it a memory trace (or one of the built-in matrix-multiply
access patterns) and it reports hits, misses, write-backs, and **why** each miss happened
(compulsory / capacity / conflict).

It is the companion to the matrix multiplication optimizer: that project measures speedups on real
hardware, this one explains them by modelling the cache.

## What it models

- Configurable L1: size, line size, associativity (0 = fully associative), policy LRU / FIFO / Random
- Write-back + write-allocate, counts dirty evictions (write-backs)
- Optional L2 (misses and write-backs of L1 go to it)
- **3C miss classification**: a shadow fully-associative LRU cache of the same size tells conflict
  misses apart from capacity misses; the first access to a line is compulsory
- Built-in access patterns for naive (i-j-k), reordered (i-k-j) and tiled matrix multiply
- Trace input: simple `R/W address` text, or **Valgrind lackey** output from any real program

Not modelled (be ready to say so): TLB, prefetching, instruction cache, timing/latency, multiple cores
and coherence, virtual vs physical addressing.

## Build and run

Needs only g++ and make (Linux or WSL).

```bash
make                 # builds build/cachesim
make test            # 10 self-checks with hand-computed answers
make demo            # naive vs reorder vs tiled, N=256, 32 KB 8-way L1 -> results/demo.txt
make assoc           # naive loop on 1/2/8-way and fully associative caches -> results/assoc.txt

./build/cachesim --gen tiled -n 256 -b 16              # one pattern
./build/cachesim --compare -n 256 -s 16384 -a 4        # 16 KB, 4-way
./build/cachesim --gen reorder --l2 262144             # add a 256 KB L2
./build/cachesim --gen naive -p fifo --no3c            # FIFO policy, skip classification (faster)

# real program: trace with Valgrind, then simulate
valgrind --tool=lackey --trace-mem=yes ./your_program 2> trace.txt
./build/cachesim --trace trace.txt
```

Options: `-s` size bytes, `-l` line bytes, `-a` ways, `-p lru|fifo|random`, `--l2 bytes`, `--l2a ways`,
`-n` matrix size, `-b` tile size, `--no3c`.

## Sample results (N=256 floats, L1 32 KB, 64 B line, 8-way LRU)

| Pattern | L1 miss rate | compulsory | capacity | conflict |
|---|---|---|---|---|
| naive i-j-k | 50.3% | 0.1% | 6.2% | 93.8% |
| reorder i-k-j | 2.10% | 1.2% | 98.8% | 0% |
| tiled, block 32 | 1.14% | 2.1% | 9.9% | 88.0% |

**Associativity (naive loop, same trace):** 1-way, 2-way and 8-way all stay near 50% misses, while a fully
associative cache of the same size gets 3.1%. The matrix row stride is 1024 bytes (a power of two), so the
column walk through B keeps hitting the same few sets. More ways barely help; it is a conflict problem.

**Tile size (N=256):** miss rate is 0.27% for block 8 and 16, but 1.14% for 32 and 2.14% for 64, and for 32 and 64
almost all misses are conflict misses. A 32x32 tile of B has a 1024-byte row stride, so its rows land in only a handful of sets.
This is why real GEMM libraries copy ("pack") tiles into a contiguous buffer, and why my matmul project saw tiling
help less than expected at power-of-two sizes. (These are model results, not hardware measurements.)

Run `make demo` and `make assoc` yourself and quote your own output.

## Things worth understanding (interview material)

- **Why does naive i-j-k miss so much?** B is read down a column, so consecutive accesses are N*4 bytes apart:
  one useful element per cache line, and a power-of-two stride piles them into few sets.
- **Capacity vs conflict?** Capacity: the working set is bigger than the cache, so even a fully
  associative cache misses. Conflict: it would fit, but too many lines map to the same set.
- **What does tiling change?** It shrinks the working set until it fits, but a badly chosen tile (see above) can still thrash.
- **LRU vs FIFO vs Random?** See `tests/test_cache.cpp`: A B A C A on a 2-way set gives 2 hits with LRU, 1 with FIFO.
- **Why write-back and write-allocate?** Writes stay in cache until eviction, which saves memory traffic; a write miss
  loads the line first, so later writes to nearby addresses hit.
- **How do the address bits split?** offset = log2(line), set index = next log2(sets) bits, tag = the rest (see `Cache::access`).

## Ideas to extend

1. Add padding to the matrix row stride (e.g. N+16) in the generators and watch the conflict misses vanish.
2. Add a "packed tile" generator that copies the B tile into a contiguous buffer first.
3. Add a simple next-line prefetcher and compare miss rates.
4. Add a TLB model (page size, entries) and show page-level effects of the naive loop.
5. Output CSV so you can chart miss rate against cache size or associativity.
6. Run real traces: Valgrind lackey on your matmul optimizer binary with a small N.

## Layout

```
src/cache.hpp        Cache, FullyAssocLRU, Hierarchy (L1 + optional L2 + 3C classification)
src/main.cpp         command line, access-pattern generators, trace reader, reporting
tests/test_cache.cpp self-checking tests
Makefile             build / test / demo / assoc
results/             sample outputs
```
