// ARKIS 2 - Lockless shared transposition table (XOR-verified entries, 4-way clusters)
#pragma once
#include <algorithm>
#include <climits>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <malloc.h>
#include <new>
#include "types.h"

namespace arkis {

enum Bound : uint8_t { BOUND_NONE = 0, BOUND_UPPER = 1, BOUND_LOWER = 2, BOUND_EXACT = 3 };

struct TTData {
    Move move = MOVE_NONE;
    int score = VALUE_NONE;
    int eval = VALUE_NONE;
    int depth = -1;
    Bound bound = BOUND_NONE;
    bool was_pv = false;
};

// Mate scores are stored relative to the node, not the root, so they stay valid when the
// same position is reached at a different ply.
inline int score_to_tt(int s, int ply) {
    if (s == VALUE_NONE) return s;
    return s >= VALUE_MATE_IN_MAX ? s + ply : s <= -VALUE_MATE_IN_MAX ? s - ply : s;
}
inline int score_from_tt(int s, int ply, int rule50) {
    if (s == VALUE_NONE) return s;
    if (s >= VALUE_MATE_IN_MAX) {
        // A mate that the 50-move rule could cut off is not trustworthy.
        if (VALUE_MATE - s > 99 - rule50) return VALUE_MATE_IN_MAX - 1;
        return s - ply;
    }
    if (s <= -VALUE_MATE_IN_MAX) {
        if (VALUE_MATE + s > 99 - rule50) return -VALUE_MATE_IN_MAX + 1;
        return s + ply;
    }
    return s;
}

class TranspositionTable {
public:
    // 16-byte entry. `check` = key ^ data so a torn write by another thread is detected
    // on probe instead of returning a mixed entry (the classic lockless-hashing trick).
    struct Entry {
        uint64_t check;
        uint64_t data;
    };
    static constexpr int CLUSTER = 4;  // 4 x 16 B = one 64-byte cache line
    struct alignas(64) Cluster { Entry e[CLUSTER]; };

    ~TranspositionTable() { release(); }

    void resize(size_t mb) {
        release();
        count_ = std::max<size_t>(1, (mb * 1024 * 1024) / sizeof(Cluster));
#ifdef _WIN32
        table_ = static_cast<Cluster*>(_aligned_malloc(count_ * sizeof(Cluster), 64));
#else
        table_ = static_cast<Cluster*>(std::aligned_alloc(64, count_ * sizeof(Cluster)));
#endif
        if (!table_) throw std::bad_alloc();
        clear();
    }
    size_t size_mb() const { return count_ * sizeof(Cluster) / (1024 * 1024); }
    void clear() {
        std::memset(table_, 0, count_ * sizeof(Cluster));
        generation_ = 0;
    }
    void new_search() { generation_ = (generation_ + 1) & 31; }

    bool probe(Key key, TTData& out) const {
        const Cluster& c = table_[index(key)];
        for (const Entry& e : c.e) {
            uint64_t d = e.data;
            if ((e.check ^ d) == key && d != 0) {
                out = unpack(d);
                return true;
            }
        }
        return false;
    }

    void store(Key key, Move move, int score, int eval, int depth, Bound bound, bool pv) {
        Cluster& c = table_[index(key)];
        Entry* replace = &c.e[0];
        int worst = INT32_MAX;
        for (Entry& e : c.e) {
            uint64_t d = e.data;
            if ((e.check ^ d) == key || d == 0) { replace = &e; break; }
            int age = (generation_ - gen_of(d)) & 31;
            int value = depth_of(d) - 8 * age;
            if (value < worst) { worst = value; replace = &e; }
        }
        uint64_t old = replace->data;
        bool same = (replace->check ^ old) == key && old != 0;
        // Keep a known best move when the new store has none.
        if (move == MOVE_NONE && same) move = static_cast<Move>(old & 0xFFFF);
        // Don't let a shallow non-exact result overwrite a deeper one for the same position.
        if (same && bound != BOUND_EXACT && depth + 4 < depth_of(old) && gen_of(old) == generation_) return;
        uint64_t d = pack(move, score, eval, depth, bound, pv);
        replace->data = d;
        replace->check = key ^ d;
    }

    // Permille of the first 1000 clusters' entries written this search (UCI "hashfull").
    int hashfull() const {
        int used = 0, n = static_cast<int>(std::min<size_t>(1000, count_));
        for (int i = 0; i < n; ++i)
            for (const Entry& e : table_[i].e)
                if (e.data != 0 && gen_of(e.data) == generation_) ++used;
        return used * 1000 / (n * CLUSTER);
    }

    void prefetch(Key key) const { __builtin_prefetch(&table_[index(key)]); }

private:
    size_t index(Key key) const {
        return static_cast<size_t>((static_cast<unsigned __int128>(key) * count_) >> 64);
    }
    // data layout: move 16 | score 16 | eval 16 | depth+2 8 | bound 2 | pv 1 | gen 5
    uint64_t pack(Move m, int score, int eval, int depth, Bound b, bool pv) const {
        return uint64_t(m)
             | (uint64_t(uint16_t(int16_t(score))) << 16)
             | (uint64_t(uint16_t(int16_t(eval))) << 32)
             | (uint64_t(uint8_t(std::clamp(depth + 2, 1, 255))) << 48)
             | (uint64_t(b) << 56)
             | (uint64_t(pv) << 58)
             | (uint64_t(generation_) << 59);
    }
    static int depth_of(uint64_t d) { return static_cast<int>((d >> 48) & 0xFF) - 2; }
    static int gen_of(uint64_t d) { return static_cast<int>(d >> 59); }
    static TTData unpack(uint64_t d) {
        TTData t;
        t.move = static_cast<Move>(d & 0xFFFF);
        t.score = static_cast<int16_t>((d >> 16) & 0xFFFF);
        t.eval = static_cast<int16_t>((d >> 32) & 0xFFFF);
        t.depth = depth_of(d);
        t.bound = static_cast<Bound>((d >> 56) & 3);
        t.was_pv = (d >> 58) & 1;
        return t;
    }

    void release() {
#ifdef _WIN32
        _aligned_free(table_);
#else
        std::free(table_);
#endif
        table_ = nullptr;
    }

    Cluster* table_ = nullptr;
    size_t count_ = 0;
    uint8_t generation_ = 0;
};

}  // namespace arkis
