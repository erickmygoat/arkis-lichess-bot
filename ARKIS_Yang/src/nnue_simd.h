// ARKIS 2 - King-bucketed (16_hm) + Threat-aware Pairwise SCReLU AVX2 NNUE with Finny Tables
// Architecture: (768x16_hm + 128_Threats -> 512)x2 -> 16 -> 32 -> 1x8 material output buckets
#pragma once
#include <array>
#include <cstdint>
#include <string>
#include <vector>
#include "types.h"
#include "position.h"

namespace arkis::nnue {

constexpr int KING_BUCKETS    = 16;
constexpr int PSQ_FEATURES    = 768 * KING_BUCKETS;  // 12288
constexpr int THREAT_FEATURES = 128;                 // 64 our threats + 64 enemy threats
constexpr int FT_INPUTS       = PSQ_FEATURES + THREAT_FEATURES;  // 12416
constexpr int FT_HIDDEN       = 512;
constexpr int FT_PAIRS        = FT_HIDDEN / 2;       // 256 Pairwise SCReLU outputs per perspective
constexpr int L1_INPUTS       = FT_PAIRS * 2;        // 512 (256 stm + 256 nstm)
constexpr int L1_SIZE         = 16;
constexpr int L2_SIZE         = 32;
constexpr int OUT_BUCKETS     = 8;
constexpr int QA              = 256;

struct alignas(64) Network {
    alignas(64) int16_t ft_weights[FT_INPUTS][FT_HIDDEN];
    alignas(64) int16_t ft_biases[FT_HIDDEN];

    alignas(64) int8_t  l1_weights[OUT_BUCKETS][L1_SIZE][L1_INPUTS];
    alignas(64) int32_t l1_biases[OUT_BUCKETS][L1_SIZE];

    alignas(64) int16_t l2_weights[OUT_BUCKETS][L2_SIZE][L1_SIZE];
    alignas(64) int32_t l2_biases[OUT_BUCKETS][L2_SIZE];

    alignas(64) int16_t l3_weights[OUT_BUCKETS][L2_SIZE];
    alignas(64) int32_t l3_biases[OUT_BUCKETS];
};

struct alignas(32) Accumulator {
    alignas(32) int16_t v[2][FT_HIDDEN];
    int king_bucket[2] = {-1, -1};
    int hm[2] = {0, 0};
    int state_idx = -1;
    Key key = 0;  // Zobrist key of the position this entry belongs to (siblings share state_idx)
    bool computed[2] = {false, false};
};

struct alignas(32) FinnyEntry {
    alignas(32) int16_t v[FT_HIDDEN];
    Bitboard by_color[2] = {0, 0};
    Bitboard by_type[6] = {0, 0, 0, 0, 0, 0};
    bool valid = false;
};

struct WDLProbs {
    double w = 0.333;
    double d = 0.334;
    double l = 0.333;
};

// How the engine likes to play, added on top of the net's evaluation (so it works with any net).
// Neutral = the net's own judgement, used for training data, strength tests and analysis.
struct Style {
    int sharpness = 50;    // 0..100, 50 = neutral: how much attacks and threats are worth
    int initiative = 100;  // percent weight of that term
    int sacrifice = 0;     // 0..100: how readily material is given up for king pressure
    bool neutral() const { return (sharpness == 50 || initiative == 0) && sacrifice == 0; }
};

class EvalState {
public:
    EvalState();
    void reset();

    // Incremental + Finny-cached AVX2 NNUE evaluation (centipawns from side-to-move perspective).
    int evaluate(const Position& pos, int ply, const Style& style = Style{});

    // Compute dynamic tactical sharpness in [0.0, 1.0] for JSON telemetry & time scaling.
    double compute_sharpness(const Position& pos) const;

private:
    void ensure_accumulator(const Position& pos, int ply, int persp);
    void refresh_perspective(const Position& pos, Accumulator& acc, int persp, int kb, int hm);

    std::array<Accumulator, MAX_PLY + 16> stack_{};
    FinnyEntry finny_[2][KING_BUCKETS][2]{};
};

// Initializes global NNUE network with deterministic Day-0 Bootstrap Weights.
void init_nnue();

// Binary .nnue serialization ("ARKISNN3" header + raw aligned tensors).
bool load_nnue(const std::string& path);
bool save_nnue(const std::string& path);
bool is_external_nnue_loaded();

// Calibrated WDL model mapping (eval_cp, game_phase 0..24) -> (win, draw, loss) probabilities.
WDLProbs eval_to_wdl(int eval_cp, int phase);

// King-bucket helper exposed for diagnostics/tests.
void king_bucket_and_hm(int persp, int ksq, int& kb_out, int& hm_out);
int material_output_bucket(const Position& pos);

// Active input indices for one perspective, exactly as evaluate() uses them (for trainer cross-checks).
std::vector<int> active_features(const Position& pos, int persp);

}  // namespace arkis::nnue
