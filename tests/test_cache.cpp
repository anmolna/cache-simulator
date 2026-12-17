// Small self-checking tests with hand-computable answers. Run: make test
#include <cstdio>
#include "../src/cache.hpp"

static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { std::printf("FAIL: %s\n", msg); ++failures; } else std::printf("ok:   %s\n", msg); } while (0)

int main() {
    {  // 1. sequential 4-byte reads: one miss per 64-byte line -> 1/16 miss rate
        Cache c({32 * 1024, 64, 8, Policy::LRU});
        for (uint64_t a = 0; a < 1 << 20; a += 4) c.access(a, false);
        CHECK(c.stats().misses() == (1 << 20) / 64, "sequential scan: one miss per line");
    }
    {  // 2. direct-mapped ping-pong: two blocks mapping to the same set, alternating
        CacheConfig dm{1024, 64, 1, Policy::LRU};  // 16 sets, addresses 1024 apart collide
        Cache d(dm);
        for (int i = 0; i < 100; ++i) { d.access(0, false); d.access(1024, false); }
        CHECK(d.stats().misses() == 200, "direct-mapped: conflicting blocks miss every time");
        CacheConfig tw{1024, 64, 2, Policy::LRU};
        Cache t(tw);
        for (int i = 0; i < 100; ++i) { t.access(0, false); t.access(512, false); }  // same set in a 2-way (8 sets)
        CHECK(t.stats().misses() == 2, "2-way: same pattern only has the 2 compulsory misses");
    }
    {  // 3. LRU vs FIFO on one 2-way set: A B A C A   (all four addresses map to set 0)
        const uint64_t A = 0, B = 1024, Cc = 2048;
        Cache lru({2048, 64, 2, Policy::LRU}), fifo({2048, 64, 2, Policy::FIFO});  // 16 sets, stride 1024 = same set
        for (Cache* c : {&lru, &fifo}) { c->access(A, false); c->access(B, false); c->access(A, false); c->access(Cc, false); c->access(A, false); }
        CHECK(lru.stats().hits() == 2, "LRU keeps A (recently used): 2 hits");
        CHECK(fifo.stats().hits() == 1, "FIFO evicts A (oldest inserted): 1 hit");
    }
    {  // 4. working set that fits: only compulsory misses
        Cache c({32 * 1024, 64, 8, Policy::LRU});
        for (int rep = 0; rep < 10; ++rep) for (uint64_t a = 0; a < 16 * 1024; a += 64) c.access(a, false);
        CHECK(c.stats().misses() == 16 * 1024 / 64, "16 KB working set in 32 KB cache: compulsory misses only");
    }
    {  // 5. write-back: a dirty line evicted -> exactly one write-back
        Cache c({1024, 64, 1, Policy::LRU});
        c.access(0, true);       // write miss, line becomes dirty
        c.access(1024, false);   // evicts it
        CHECK(c.stats().writebacks == 1, "dirty eviction counts one write-back");
        c.access(0, false);      // evicts clean line
        CHECK(c.stats().writebacks == 1, "clean eviction does not write back");
    }
    {  // 6. miss classification on the ping-pong: all non-compulsory misses are conflict misses
        Hierarchy h({1024, 64, 1, Policy::LRU}, nullptr, true);
        for (int i = 0; i < 50; ++i) { h.access(0, false); h.access(1024, false); }
        CHECK(h.compulsory() == 2 && h.capacity() == 0 && h.conflict() == 98, "ping-pong: 2 compulsory, 98 conflict, 0 capacity");
    }
    {  // 7. cyclic scan larger than the cache: capacity misses
        Hierarchy h({1024, 64, 0, Policy::LRU}, nullptr, true);  // fully associative, 16 lines
        for (int rep = 0; rep < 3; ++rep) for (uint64_t a = 0; a < 17 * 64; a += 64) h.access(a, false);
        CHECK(h.conflict() == 0 && h.capacity() == 34, "scan of 17 lines in 16-line LRU cache: all later misses are capacity");
    }
    std::printf(failures ? "\n%d test(s) FAILED\n" : "\nall tests passed\n", failures);
    return failures ? 1 : 0;
}
