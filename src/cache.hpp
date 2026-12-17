// Set-associative cache model (header only).
//   - configurable size, line size, associativity (assoc = 0 means fully associative)
//   - replacement policies: LRU, FIFO, Random
//   - write-back + write-allocate
// Also: FullyAssocLRU (a shadow cache used to classify misses as compulsory / capacity / conflict).
#pragma once
#include <cstdint>
#include <list>
#include <memory>
#include <random>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <vector>

enum class Policy { LRU, FIFO, RANDOM };

struct CacheConfig {
    uint64_t size = 32 * 1024;  // total bytes
    uint32_t line = 64;         // bytes per line (power of two)
    uint32_t assoc = 8;         // ways per set; 0 = fully associative
    Policy policy = Policy::LRU;
};

struct CacheStats {
    uint64_t reads = 0, writes = 0, readMisses = 0, writeMisses = 0, evictions = 0, writebacks = 0;
    uint64_t accesses() const { return reads + writes; }
    uint64_t misses() const { return readMisses + writeMisses; }
    uint64_t hits() const { return accesses() - misses(); }
    double missRate() const { return accesses() ? 100.0 * misses() / accesses() : 0.0; }
};

inline bool isPow2(uint64_t x) { return x && !(x & (x - 1)); }
inline uint32_t log2u(uint64_t x) { uint32_t r = 0; while (x >>= 1) ++r; return r; }

class Cache {
public:
    explicit Cache(CacheConfig c) : cfg_(c), rng_(12345) {
        if (!isPow2(cfg_.line)) throw std::invalid_argument("line size must be a power of two");
        if (cfg_.size < cfg_.line || cfg_.size % cfg_.line) throw std::invalid_argument("size must be a multiple of line size");
        uint64_t numLines = cfg_.size / cfg_.line;
        if (cfg_.assoc == 0 || cfg_.assoc > numLines) cfg_.assoc = (uint32_t)numLines;  // fully associative
        if (numLines % cfg_.assoc) throw std::invalid_argument("lines must be divisible by associativity");
        sets_ = numLines / cfg_.assoc;
        if (!isPow2(sets_)) throw std::invalid_argument("number of sets must be a power of two");
        lineBits_ = log2u(cfg_.line);
        setBits_ = log2u(sets_);
        lines_.assign(numLines, Line{});
    }

    // Returns true on hit. If a dirty line is evicted, *dirtyEvict = true and *evictAddr = its address.
    bool access(uint64_t addr, bool isWrite, bool* dirtyEvict = nullptr, uint64_t* evictAddr = nullptr) {
        if (dirtyEvict) *dirtyEvict = false;
        (isWrite ? stats_.writes : stats_.reads)++;
        uint64_t blk = addr >> lineBits_;
        uint64_t set = blk & (sets_ - 1);
        uint64_t tag = blk >> setBits_;
        Line* base = &lines_[set * cfg_.assoc];
        ++tick_;

        for (uint32_t w = 0; w < cfg_.assoc; ++w) {
            Line& l = base[w];
            if (l.valid && l.tag == tag) {  // hit
                if (cfg_.policy == Policy::LRU) l.stamp = tick_;  // FIFO keeps insertion time
                if (isWrite) l.dirty = true;
                return true;
            }
        }
        (isWrite ? stats_.writeMisses : stats_.readMisses)++;  // miss: pick a victim

        uint32_t victim = cfg_.assoc;
        for (uint32_t w = 0; w < cfg_.assoc; ++w) if (!base[w].valid) { victim = w; break; }
        if (victim == cfg_.assoc) {
            if (cfg_.policy == Policy::RANDOM) victim = (uint32_t)(rng_() % cfg_.assoc);
            else {  // LRU and FIFO both evict the smallest stamp (last use vs insertion time)
                victim = 0;
                for (uint32_t w = 1; w < cfg_.assoc; ++w) if (base[w].stamp < base[victim].stamp) victim = w;
            }
            stats_.evictions++;
            if (base[victim].dirty) {
                stats_.writebacks++;
                if (dirtyEvict) *dirtyEvict = true;
                if (evictAddr) *evictAddr = ((base[victim].tag << setBits_) | set) << lineBits_;
            }
        }
        base[victim] = Line{tag, true, isWrite, tick_};  // write-allocate: a write miss also fills the line
        return false;
    }

    const CacheStats& stats() const { return stats_; }
    const CacheConfig& config() const { return cfg_; }
    uint64_t numSets() const { return sets_; }
    uint32_t lineBits() const { return lineBits_; }

private:
    struct Line { uint64_t tag = 0; bool valid = false, dirty = false; uint64_t stamp = 0; };
    CacheConfig cfg_;
    uint64_t sets_ = 0, tick_ = 0;
    uint32_t lineBits_ = 0, setBits_ = 0;
    std::vector<Line> lines_;
    CacheStats stats_;
    std::mt19937_64 rng_;
};

// Fully associative LRU cache of `capacity` lines, used as a yardstick for miss classification.
class FullyAssocLRU {
public:
    explicit FullyAssocLRU(uint64_t capacity) : cap_(capacity) {}
    bool access(uint64_t blk) {
        auto it = map_.find(blk);
        if (it != map_.end()) { order_.splice(order_.begin(), order_, it->second); return true; }
        order_.push_front(blk);
        map_[blk] = order_.begin();
        if (order_.size() > cap_) { map_.erase(order_.back()); order_.pop_back(); }
        return false;
    }
private:
    uint64_t cap_;
    std::list<uint64_t> order_;
    std::unordered_map<uint64_t, std::list<uint64_t>::iterator> map_;
};

// L1 (+ optional L2) with optional 3C miss classification of L1 misses:
//   compulsory : first ever access to that line
//   capacity   : would also miss in a fully associative LRU cache of the same size
//   conflict   : hits in the fully associative cache, misses only because of limited associativity
class Hierarchy {
public:
    Hierarchy(CacheConfig l1, const CacheConfig* l2, bool classify)
        : l1_(l1), classify_(classify), shadow_(l1.size / l1.line) {
        if (l2) l2_ = std::make_unique<Cache>(*l2);
    }
    void access(uint64_t addr, bool isWrite) {
        bool dirty = false;
        uint64_t evictAddr = 0;
        bool hit = l1_.access(addr, isWrite, &dirty, &evictAddr);
        if (classify_) {
            uint64_t blk = addr >> l1_.lineBits();
            bool faHit = shadow_.access(blk);
            if (!hit) {
                if (!seen_.count(blk)) { ++compulsory_; seen_.insert(blk); }
                else if (!faHit) ++capacity_;
                else ++conflict_;
            }
        }
        if (l2_) {
            if (dirty) l2_->access(evictAddr, true);  // write-back goes to L2
            if (!hit) l2_->access(addr, false);       // line fill comes from L2
        }
    }
    const Cache& l1() const { return l1_; }
    const Cache* l2() const { return l2_.get(); }
    bool classified() const { return classify_; }
    uint64_t compulsory() const { return compulsory_; }
    uint64_t capacity() const { return capacity_; }
    uint64_t conflict() const { return conflict_; }

private:
    Cache l1_;
    std::unique_ptr<Cache> l2_;
    bool classify_;
    FullyAssocLRU shadow_;
    std::unordered_set<uint64_t> seen_;
    uint64_t compulsory_ = 0, capacity_ = 0, conflict_ = 0;
};
