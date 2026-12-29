// ARKIS 2 - the live link between the engine and the reasoner: Windows named shared memory
// ("Local\\ArkisTRMBus", 8640 bytes). Nobody ever waits on it.
//
// Two halves, each with one kind of writer and its own "being written" counter (odd = writing):
//   engine half  (seq)     : the position, how it was reached, and what the search says so far
//   reasoner half (trm_seq): its advice, and which position that advice is for (pos_key)
// The flags are one byte each for the same reason. Set ARKIS_TRM_BUS to use another link name
// (e.g. to run two matches at once).
#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <immintrin.h>
#include <string>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace arkis {

inline constexpr const char* ARKIS_SHM_NAME = "Local\\ArkisTRMBus";
inline constexpr size_t ARKIS_SHM_SIZE = 8640;

#pragma pack(push, 1)
struct TRMBusLayout {
    uint64_t seq;                  // Offset 0    (8 B) : engine half's counter
    uint64_t pos_key;              // Offset 8    (8 B) : R  FNV-1a of the first 4 FEN tokens the advice is for
    float    complexity_mult;      // Offset 16   (4 B) : R  soft search time multiplier
    float    trm_win_prob;         // Offset 20   (4 B) : R  side-to-move win prob [0, 1]
    float    trm_sharpness;        // Offset 24   (4 B) : R  sharpness [0, 1]
    uint8_t  trm_online;           // Offset 28   (1 B) : R
    uint8_t  talker_online;        // Offset 29   (1 B) : the app
    uint8_t  unused[2];            // Offset 30   (2 B)
    int32_t  engine_eval_cp;       // Offset 32   (4 B) : E  score, side to move
    int32_t  engine_depth;         // Offset 36   (4 B) : E  0 = no search result for this position yet
    uint64_t engine_nodes;         // Offset 40   (8 B) : E
    uint8_t  last_move[6];         // Offset 48   (6 B) : E  known, from, to, piece, captured (1 = pawn .. 6 = king), its square
    uint16_t trm_loops;            // Offset 54   (2 B) : R  loops of thought behind the advice
    float    trm_certainty;        // Offset 56   (4 B) : R  how sure it is of its move [0, 1]
    uint32_t trm_seq;              // Offset 60   (4 B) : reasoner half's counter
    char     current_fen[128];     // Offset 64   (128 B): E
    char     best_pv[256];         // Offset 192  (256 B): E
    int16_t  move_bonus_cp[4096];  // Offset 448  (8192 B, total = 8640 B) : R  by from * 64 + to
};
#pragma pack(pop)

static_assert(sizeof(TRMBusLayout) == ARKIS_SHM_SIZE, "TRMBusLayout must be exactly 8640 bytes");
static_assert(offsetof(TRMBusLayout, trm_seq) == 60 && offsetof(TRMBusLayout, move_bonus_cp) == 448, "TRMBusLayout moved");

struct TRMPriors {
    uint32_t seq = 0;              // changes whenever the reasoner has thought further
    float    complexity_mult = 1.0f;
    float    trm_win_prob = 0.5f;
    float    trm_sharpness = 0.5f;
    float    certainty = 0.0f;
    int      loops = 0;
    int16_t  move_bonus_cp[4096]{};
};

class SharedMemoryBus {
public:
    SharedMemoryBus() { open(); }
    ~SharedMemoryBus() { close(); }

    SharedMemoryBus(const SharedMemoryBus&) = delete;
    SharedMemoryBus& operator=(const SharedMemoryBus&) = delete;

    bool open() {
        if (view_ != nullptr) return true;
#ifdef _WIN32
        const char* name = std::getenv("ARKIS_TRM_BUS");
        handle_ = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                     static_cast<DWORD>(ARKIS_SHM_SIZE), name && *name ? name : ARKIS_SHM_NAME);
        if (handle_ == nullptr) return false;
        view_ = static_cast<TRMBusLayout*>(MapViewOfFile(handle_, FILE_MAP_ALL_ACCESS, 0, 0, ARKIS_SHM_SIZE));
        if (view_ == nullptr) {
            CloseHandle(handle_);
            handle_ = nullptr;
            return false;
        }
        return true;   // Windows hands out new shared memory zeroed: "nobody online, nothing known"
#else
        return false;
#endif
    }

    void close() {
#ifdef _WIN32
        if (view_ != nullptr) UnmapViewOfFile(view_);
        if (handle_ != nullptr) CloseHandle(handle_);
        handle_ = nullptr;
#endif
        view_ = nullptr;
    }

    bool is_open() const { return view_ != nullptr; }

    // The reasoner's advice, if it is online, meant for this position, and newer than `seen`.
    bool try_read_priors(uint64_t key_legal, uint64_t key_raw, uint32_t seen, TRMPriors& out) const {
        if (view_ == nullptr || !view_->trm_online) return false;
        for (int attempt = 0; attempt < 4; ++attempt) {
            uint32_t s1 = 0, s2 = 0;
            __atomic_load(&view_->trm_seq, &s1, __ATOMIC_ACQUIRE);
            if (s1 & 1u) {
                _mm_pause();
                continue;
            }
            if (s1 == seen) return false;
            const uint64_t pk = view_->pos_key;
            const float cm = view_->complexity_mult, wp = view_->trm_win_prob, sh = view_->trm_sharpness;
            const float ce = view_->trm_certainty;
            const int loops = view_->trm_loops;
            std::memcpy(out.move_bonus_cp, view_->move_bonus_cp, sizeof(out.move_bonus_cp));
            std::atomic_thread_fence(std::memory_order_acquire);
            __atomic_load(&view_->trm_seq, &s2, __ATOMIC_ACQUIRE);
            if (s1 != s2) continue;
            if (pk != key_legal && pk != key_raw) return false;   // still about an earlier position
            out.seq = s1;
            out.complexity_mult = cm > 0.05f ? std::clamp(cm, 0.50f, 2.00f) : 1.0f;
            out.trm_win_prob = std::clamp(wp, 0.0f, 1.0f);
            out.trm_sharpness = std::clamp(sh, 0.0f, 1.0f);
            out.certainty = std::clamp(ce, 0.0f, 1.0f);
            out.loops = loops;
            for (int16_t& b : out.move_bonus_cp) b = std::clamp<int16_t>(b, -15, 15);
            return true;
        }
        return false;
    }

    // What the engine is looking at and what it thinks so far. Touches nothing of the reasoner's.
    void publish_engine_state(const std::string& fen, const uint8_t (&last_move)[6], const std::string& pv,
                              int32_t eval_cp, int32_t depth, uint64_t nodes) {
        if (view_ == nullptr) return;
        uint64_t cur = 0;
        __atomic_load(&view_->seq, &cur, __ATOMIC_ACQUIRE);
        const uint64_t odd = (cur + 1) | 1, even = odd + 1;
        __atomic_store(&view_->seq, &odd, __ATOMIC_RELEASE);
        std::atomic_thread_fence(std::memory_order_seq_cst);
        view_->engine_eval_cp = eval_cp;
        view_->engine_depth = depth;
        view_->engine_nodes = nodes;
        std::memcpy(view_->last_move, last_move, sizeof(last_move));
        write_cstr(view_->current_fen, sizeof(view_->current_fen), fen);
        write_cstr(view_->best_pv, sizeof(view_->best_pv), pv);
        std::atomic_thread_fence(std::memory_order_seq_cst);
        __atomic_store(&view_->seq, &even, __ATOMIC_RELEASE);
    }

private:
    static void write_cstr(char* dst, size_t cap, const std::string& src) {
        const size_t n = std::min(src.size(), cap - 1);
        std::memcpy(dst, src.data(), n);
        std::memset(dst + n, 0, cap - n);
    }

    TRMBusLayout* view_ = nullptr;
#ifdef _WIN32
    HANDLE handle_ = nullptr;
#endif
};

}  // namespace arkis
