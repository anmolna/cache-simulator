// Cache simulator: feed it a memory trace (or a built-in matmul access pattern) and see hits/misses.
//
// Usage:
//   cachesim --gen naive|reorder|tiled [-n 256] [-b 32]       built-in matrix multiply access pattern
//   cachesim --compare [-n 256] [-b 32]                        run all three patterns and print a table
//   cachesim --trace file.txt                                  read a trace file (formats below)
// Cache options (defaults: 32 KB, 64 B lines, 8-way, LRU):
//   -s size_bytes   -l line_bytes   -a assoc (0 = fully associative)   -p lru|fifo|random
//   --l2 size_bytes --l2a assoc     add an L2 (same line size, LRU)
//   --no3c                          skip miss classification (faster)
//
// Trace formats (one access per line, '#' starts a comment):
//   R 0x1000       W 0x1000       0x1000 (= read)         simple format
//    L 04222ac8,4  S 04222ac8,4   M 04222ac8,4  I ...      Valgrind lackey: valgrind --tool=lackey --trace-mem=yes ./prog 2> trace.txt
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <iostream>
#include <string>

#include "cache.hpp"

using Access = std::function<void(uint64_t, bool)>;

// ---- built-in access patterns: C = A * B, N x N floats (4 bytes), row-major ----
static const uint64_t ELEM = 4;
struct Layout {
    uint64_t A, B, C;
    explicit Layout(int N) : A(0x10000000ull), B(A + (uint64_t)N * N * ELEM), C(B + (uint64_t)N * N * ELEM) {}
};

static void gen_naive(int N, const Access& acc) {  // i-j-k: B is read down a column
    Layout L(N);
    for (int i = 0; i < N; ++i)
        for (int j = 0; j < N; ++j) {
            for (int k = 0; k < N; ++k) {
                acc(L.A + ((uint64_t)i * N + k) * ELEM, false);
                acc(L.B + ((uint64_t)k * N + j) * ELEM, false);
            }
            acc(L.C + ((uint64_t)i * N + j) * ELEM, true);  // sum kept in a register, stored once
        }
}
static void gen_reorder(int N, const Access& acc) {  // i-k-j: everything read row-wise
    Layout L(N);
    for (int i = 0; i < N; ++i)
        for (int k = 0; k < N; ++k) {
            acc(L.A + ((uint64_t)i * N + k) * ELEM, false);
            for (int j = 0; j < N; ++j) {
                acc(L.B + ((uint64_t)k * N + j) * ELEM, false);
                acc(L.C + ((uint64_t)i * N + j) * ELEM, false);
                acc(L.C + ((uint64_t)i * N + j) * ELEM, true);
            }
        }
}
static void gen_tiled(int N, int BS, const Access& acc) {  // same as reorder, but in BS x BS tiles
    Layout L(N);
    for (int ii = 0; ii < N; ii += BS)
        for (int kk = 0; kk < N; kk += BS)
            for (int jj = 0; jj < N; jj += BS)
                for (int i = ii; i < std::min(ii + BS, N); ++i)
                    for (int k = kk; k < std::min(kk + BS, N); ++k) {
                        acc(L.A + ((uint64_t)i * N + k) * ELEM, false);
                        for (int j = jj; j < std::min(jj + BS, N); ++j) {
                            acc(L.B + ((uint64_t)k * N + j) * ELEM, false);
                            acc(L.C + ((uint64_t)i * N + j) * ELEM, false);
                            acc(L.C + ((uint64_t)i * N + j) * ELEM, true);
                        }
                    }
}

// ---- trace file reader ----
static bool read_trace(const std::string& path, const Access& acc, uint64_t& lines) {
    std::ifstream f(path);
    if (!f) return false;
    std::string s;
    lines = 0;
    while (std::getline(f, s)) {
        size_t p = s.find_first_not_of(" \t");
        if (p == std::string::npos || s[p] == '#') continue;
        char t = s[p];
        bool write = false, modify = false;
        if (t == 'R' || t == 'L' || t == 'r' || t == 'l') { ++p; }
        else if (t == 'W' || t == 'S' || t == 'w' || t == 's') { write = true; ++p; }
        else if (t == 'M' || t == 'm') { modify = true; ++p; }
        else if (t == 'I') continue;  // instruction fetch (lackey): data cache only, ignore
        // else: bare address, treated as a read
        const char* q = s.c_str() + p;
        char* end = nullptr;
        uint64_t addr = std::strtoull(q, &end, 16);  // hex, with or without 0x; stops at ',' or end
        if (end == q) continue;
        if (modify) { acc(addr, false); acc(addr, true); }
        else acc(addr, write);
        ++lines;
    }
    return true;
}

// ---- reporting ----
static const char* pol_name(Policy p) { return p == Policy::LRU ? "LRU" : p == Policy::FIFO ? "FIFO" : "Random"; }

static void print_config(const CacheConfig& c, const CacheConfig* l2) {
    Cache tmp(c);
    std::printf("L1: %llu KB, %u B line, %u-way (%llu sets), %s, write-back/write-allocate\n",
                (unsigned long long)(c.size / 1024), c.line, tmp.config().assoc, (unsigned long long)tmp.numSets(), pol_name(c.policy));
    if (l2) {
        Cache t2(*l2);
        std::printf("L2: %llu KB, %u B line, %u-way (%llu sets), LRU\n", (unsigned long long)(l2->size / 1024), l2->line,
                    t2.config().assoc, (unsigned long long)t2.numSets());
    }
}

static void print_result(const char* name, const Hierarchy& h) {
    const CacheStats& s = h.l1().stats();
    std::printf("\n== %s ==\n", name);
    std::printf("L1  accesses %llu | hits %llu | misses %llu | miss rate %.3f%% | writebacks %llu\n",
                (unsigned long long)s.accesses(), (unsigned long long)s.hits(), (unsigned long long)s.misses(), s.missRate(),
                (unsigned long long)s.writebacks);
    if (h.classified() && s.misses()) {
        double m = (double)s.misses();
        std::printf("    misses by type: compulsory %llu (%.1f%%) | capacity %llu (%.1f%%) | conflict %llu (%.1f%%)\n",
                    (unsigned long long)h.compulsory(), 100 * h.compulsory() / m, (unsigned long long)h.capacity(),
                    100 * h.capacity() / m, (unsigned long long)h.conflict(), 100 * h.conflict() / m);
    }
    if (h.l2()) {
        const CacheStats& t = h.l2()->stats();
        std::printf("L2  accesses %llu | misses %llu | miss rate %.3f%%\n", (unsigned long long)t.accesses(),
                    (unsigned long long)t.misses(), t.missRate());
    }
}

int main(int argc, char** argv) {
    CacheConfig l1, l2;
    bool useL2 = false, classify = true, compare = false;
    std::string gen, trace;
    int N = 256, BS = 32;
    l2.size = 256 * 1024; l2.assoc = 8;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto next = [&]() -> const char* { if (i + 1 >= argc) { std::fprintf(stderr, "missing value for %s\n", a.c_str()); std::exit(1); } return argv[++i]; };
        if (a == "-s") l1.size = std::strtoull(next(), nullptr, 10);
        else if (a == "-l") l1.line = (uint32_t)std::atoi(next());
        else if (a == "-a") l1.assoc = (uint32_t)std::atoi(next());
        else if (a == "-p") {
            std::string p = next();
            l1.policy = p == "fifo" ? Policy::FIFO : p == "random" ? Policy::RANDOM : Policy::LRU;
        }
        else if (a == "--l2") { l2.size = std::strtoull(next(), nullptr, 10); useL2 = true; }
        else if (a == "--l2a") { l2.assoc = (uint32_t)std::atoi(next()); useL2 = true; }
        else if (a == "--no3c") classify = false;
        else if (a == "--gen") gen = next();
        else if (a == "--trace") trace = next();
        else if (a == "--compare") compare = true;
        else if (a == "-n") N = std::atoi(next());
        else if (a == "-b") BS = std::atoi(next());
        else { std::fprintf(stderr, "unknown option %s (see top of src/main.cpp)\n", a.c_str()); return 1; }
    }
    l2.line = l1.line;
    if (gen.empty() && trace.empty() && !compare) {
        std::fprintf(stderr, "Usage: %s --compare | --gen naive|reorder|tiled | --trace file  [options]\n", argv[0]);
        return 1;
    }

    try {
        print_config(l1, useL2 ? &l2 : nullptr);
        auto run = [&](const char* name, const std::function<void(const Access&)>& source) {
            Hierarchy h(l1, useL2 ? &l2 : nullptr, classify);
            source([&](uint64_t addr, bool w) { h.access(addr, w); });
            print_result(name, h);
        };
        if (compare || gen == "naive") {
            char nm[64]; std::snprintf(nm, sizeof nm, "naive (i-j-k), N=%d", N);
            run(nm, [&](const Access& a) { gen_naive(N, a); });
        }
        if (compare || gen == "reorder") {
            char nm[64]; std::snprintf(nm, sizeof nm, "reorder (i-k-j), N=%d", N);
            run(nm, [&](const Access& a) { gen_reorder(N, a); });
        }
        if (compare || gen == "tiled") {
            char nm[64]; std::snprintf(nm, sizeof nm, "tiled (block %d), N=%d", BS, N);
            run(nm, [&](const Access& a) { gen_tiled(N, BS, a); });
        }
        if (!trace.empty()) {
            uint64_t n = 0;
            Hierarchy h(l1, useL2 ? &l2 : nullptr, classify);
            if (!read_trace(trace, [&](uint64_t addr, bool w) { h.access(addr, w); }, n)) {
                std::fprintf(stderr, "cannot open trace file %s\n", trace.c_str());
                return 1;
            }
            print_result(trace.c_str(), h);
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
    return 0;
}
