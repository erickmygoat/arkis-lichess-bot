// ARKIS 2 - King-bucketed (16_hm) + Threat-aware Pairwise SCReLU AVX2 NNUE implementation
#include "nnue_simd.h"
#include <immintrin.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <memory>

namespace arkis::nnue {

namespace {

// Global aligned NNUE weights (shared read-only across all LazySMP worker threads)
std::unique_ptr<Network> g_net;
bool g_external_loaded = false;

struct NnueFileHeader {
    char magic[8];         // "ARKISNN3"
    uint32_t version;      // 3 (layer-2/3 shift 12)
    uint32_t ft_inputs;    // 12416
    uint32_t ft_hidden;    // 512
    uint32_t l1_size;      // 16
    uint32_t l2_size;      // 32
    uint32_t out_buckets;  // 8
};

// 16 Horizontally-Mirrored King Buckets (file 0..3 after HM, rank 0..7 relative to perspective)
// Ranks 0 & 1 have per-square resolution (buckets 0..7); ranks 2..7 have 2x1 / 2x2 resolution (buckets 8..15).
constexpr int HM_KING_BUCKET_TABLE[8][4] = {
    { 0,  1,  2,  3},  // Rank 1 (castled corners & center)
    { 4,  5,  6,  7},  // Rank 2
    { 8,  8,  9,  9},  // Rank 3
    {10, 10, 11, 11},  // Rank 4
    {12, 12, 13, 13},  // Rank 5
    {12, 12, 13, 13},  // Rank 6
    {14, 14, 15, 15},  // Rank 7
    {14, 14, 15, 15}   // Rank 8
};

// Representative half-board king square (file 0..3, rank 0..7) for each of the 16 HM buckets
constexpr int BUCKET_REP_FILE[KING_BUCKETS] = {
    0, 1, 2, 3,
    0, 1, 2, 3,
    1, 2,
    1, 2,
    1, 2,
    1, 2
};
constexpr int BUCKET_REP_RANK[KING_BUCKETS] = {
    0, 0, 0, 0,
    1, 1, 1, 1,
    2, 2,
    3, 3,
    4, 4,
    6, 6
};

// Authentic Rofchade / PeSTO base material values (MG and EG)
constexpr int PESTO_MG_VAL[6] = { 82, 337, 365, 477, 1025, 0 };
constexpr int PESTO_EG_VAL[6] = { 94, 281, 297, 512,  936, 0 };

// Authentic PeSTO Piece-Square Tables (listed Rank 8 = row 0 down to Rank 1 = row 7 -> index with rel_sq ^ 56)
constexpr int PESTO_MG_PST[6][64] = {
    // PAWN MG
    {
          0,   0,   0,   0,   0,   0,   0,   0,
         98, 134,  61,  95,  68, 126,  34, -11,
         -6,   7,  26,  31,  65,  56,  25, -20,
        -14,  13,   6,  21,  23,  12,  17, -23,
        -27,  -2,  -5,  12,  17,   6,  10, -25,
        -26,  -4,  -4, -10,   3,   3,  33, -12,
        -35,  -1, -20, -23, -15,  24,  38, -22,
          0,   0,   0,   0,   0,   0,   0,   0
    },
    // KNIGHT MG
    {
        -167, -89, -34, -49,  61, -97, -15, -107,
         -73, -41,  72,  36,  23,  62,   7,  -17,
         -47,  60,  37,  65,  84, 129,  73,   44,
          -9,  17,  19,  53,  37,  69,  18,   22,
         -13,   4,  16,  13,  28,  19,  21,   -8,
         -23,  -9,  12,  10,  19,  17,  25,  -16,
         -29, -53, -12,  -3,  -1,  18, -14,  -19,
        -105, -21, -58, -33, -17, -28, -19,  -23
    },
    // BISHOP MG
    {
        -29,   4, -82, -37, -25, -42,   7,  -8,
        -26,  16, -18, -13,  30,  59,  18, -47,
        -16,  37,  43,  40,  35,  50,  37,  -2,
         -4,   5,  19,  50,  37,  37,   7,  -2,
         -6,  13,  13,  26,  34,  12,  10,   4,
          0,  15,  15,  15,  14,  27,  18,  10,
          4,  15,  16,   0,   7,  21,  33,   1,
        -33,  -3, -14, -21, -13, -12, -39, -21
    },
    // ROOK MG
    {
         32,  42,  32,  51,  63,   9,  31,  43,
         27,  32,  58,  62,  80,  67,  26,  44,
         -5,  19,  26,  36,  17,  45,  61,  16,
        -24, -11,   7,  26,  24,  35,  -8, -20,
        -36, -26, -12,  -1,   9,  -7,   6, -23,
        -45, -25, -16, -17,   3,   0,  -5, -33,
        -44, -16, -20,  -9,  -1,  11,  -6, -71,
        -19, -13,   1,  17,  16,   7, -37, -26
    },
    // QUEEN MG
    {
        -28,   0,  29,  12,  59,  44,  43,  45,
        -24, -39,  -5,   1, -16,  57,  28,  54,
        -13, -17,   7,   8,  29,  56,  47,  57,
        -27, -27, -16, -16,  -1,  17,  -2,   1,
         -9, -26,  -9, -10,  -2,  -4,   3,  -3,
        -14,   2, -11,  -2,  -5,   2,  14,   5,
        -35,  -8,  11,   2,   8,  15,  -3,   1,
         -1, -18,  -9,  10, -15, -25, -31, -50
    },
    // KING MG
    {
        -65,  23,  16, -15, -56, -34,   2,  13,
         29,  -1, -20,  -7,  -8,  -4, -38, -29,
         -9,  24,   2, -16, -20,   6,  22, -22,
        -17, -20, -12, -27, -30, -25, -14, -36,
        -49,  -1, -27, -39, -46, -44, -33, -51,
        -14, -14, -22, -46, -44, -30, -15, -27,
          1,   7,  -8, -64, -43, -16,   9,   8,
        -15,  36,  12, -54,   8, -28,  24,  14
    }
};

constexpr int PESTO_EG_PST[6][64] = {
    // PAWN EG
    {
          0,   0,   0,   0,   0,   0,   0,   0,
        178, 173, 158, 134, 147, 132, 165, 187,
         94, 100,  85,  67,  56,  53,  82,  84,
         32,  24,  13,   5,  -2,   4,  17,  17,
         13,   9,  -3,  -7,  -7,  -8,   3,  -1,
          4,   7,  -6,   1,   0,  -5,  -1,  -8,
         13,   8,   8,  10,  13,   0,   2,  -7,
          0,   0,   0,   0,   0,   0,   0,   0
    },
    // KNIGHT EG
    {
        -58, -38, -13, -28, -31, -27, -63, -99,
        -25,  -8, -25,  -2,  -9, -25, -24, -52,
        -24, -20,  10,   9,  -1,  -9, -19, -41,
        -17,   3,  22,  22,  22,  11,   8, -18,
        -18,  -6,  16,  25,  16,  17,   4, -18,
        -23,  -3,  -1,  15,  10,  -3, -20, -22,
        -42, -20, -10,  -5,  -2, -20, -23, -44,
        -29, -51, -23, -15, -22, -18, -50, -64
    },
    // BISHOP EG
    {
        -14, -21, -11,  -8,  -7,  -9, -17, -24,
         -8,  -4,   7, -12,  -3, -13,  -4, -14,
          2,  -8,   0,  -1,  -2,   6,   0,   4,
         -3,   9,  12,   9,  14,  10,   3,   2,
         -6,   3,  13,  19,   7,  10,  -3,  -9,
        -12,  -3,   8,  10,  13,   3,  -7, -15,
        -14, -18,  -7,  -1,   4,  -9, -15, -27,
        -23,  -9, -23,  -5,  -9, -16,  -5, -17
    },
    // ROOK EG
    {
         13,  10,  18,  15,  12,  12,   8,   5,
         11,  13,  13,  11,  -3,   3,   8,   3,
          7,   7,   7,   5,   4,  -3,  -5,  -3,
          4,   3,  13,   1,   2,   1,  -1,   2,
          3,   5,   8,   4,  -5,  -6,  -8, -11,
         -4,   0,  -5,  -1,  -7, -12,  -8, -16,
         -6,  -6,   0,   2,  -9,  -9, -11,  -3,
         -9,   2,   3,  -1,  -5, -13,   4, -20
    },
    // QUEEN EG
    {
         -9,  22,  22,  27,  27,  19,  10,  20,
        -17,  20,  32,  41,  58,  25,  30,   0,
        -20,   6,   9,  49,  47,  35,  19,   9,
          3,  22,  24,  45,  57,  40,  57,  36,
        -18,  28,  19,  47,  31,  34,  39,  23,
        -16, -27,  15,   6,   9,  17,  10,   5,
        -22, -23, -30, -16, -16, -23, -36, -32,
        -33, -28, -22, -43,  -5, -32, -20, -41
    },
    // KING EG
    {
        -74, -35, -18, -18, -11,  15,   4, -17,
        -12,  17,  14,  17,  17,  38,  23,  11,
         10,  17,  23,  15,  20,  45,  44,  13,
         -8,  22,  24,  27,  26,  33,  26,   3,
        -18,  -4,  21,  24,  27,  23,   9, -11,
        -19,  -3,  11,  21,  23,  16,   7,  -9,
        -27, -11,   4,  13,  14,   4,  -5, -17,
        -53, -34, -21, -11, -28, -14, -24, -43
    }
};

inline int psq_feature_index(int persp, int kb, int hm, int piece_color, int pt, int sq) {
    int rel_color = (piece_color == persp) ? 0 : 1;
    int rel_sq = sq ^ (persp == BLACK ? 56 : 0) ^ (hm ? 7 : 0);
    return kb * 768 + (rel_color * 6 + pt) * 64 + rel_sq;
}

inline int threat_feature_index(int persp, int hm, bool is_our_threat, int sq) {
    int rel_sq = sq ^ (persp == BLACK ? 56 : 0) ^ (hm ? 7 : 0);
    return PSQ_FEATURES + (is_our_threat ? 0 : 64) + rel_sq;
}

// Fast AVX2 horizontal sum of 8 x int32 lanes in __m256i
inline int32_t hsum_epi32_avx2(__m256i v) {
    __m128i lo = _mm256_castsi256_si128(v);
    __m128i hi = _mm256_extracti128_si256(v, 1);
    __m128i sum128 = _mm_add_epi32(lo, hi);
    sum128 = _mm_add_epi32(sum128, _mm_shuffle_epi32(sum128, _MM_SHUFFLE(1, 0, 3, 2)));
    sum128 = _mm_add_epi32(sum128, _mm_shuffle_epi32(sum128, _MM_SHUFFLE(2, 3, 0, 1)));
    return _mm_cvtsi128_si32(sum128);
}

inline void avx2_copy(int16_t* dst, const int16_t* src) {
    for (int i = 0; i < FT_HIDDEN; i += 32) {
        __m256i a = _mm256_load_si256(reinterpret_cast<const __m256i*>(src + i));
        __m256i b = _mm256_load_si256(reinterpret_cast<const __m256i*>(src + i + 16));
        _mm256_store_si256(reinterpret_cast<__m256i*>(dst + i), a);
        _mm256_store_si256(reinterpret_cast<__m256i*>(dst + i + 16), b);
    }
}

inline void avx2_add_inplace(int16_t* dst, const int16_t* w) {
    for (int i = 0; i < FT_HIDDEN; i += 32) {
        __m256i a = _mm256_load_si256(reinterpret_cast<const __m256i*>(dst + i));
        __m256i b = _mm256_load_si256(reinterpret_cast<const __m256i*>(dst + i + 16));
        a = _mm256_add_epi16(a, _mm256_load_si256(reinterpret_cast<const __m256i*>(w + i)));
        b = _mm256_add_epi16(b, _mm256_load_si256(reinterpret_cast<const __m256i*>(w + i + 16)));
        _mm256_store_si256(reinterpret_cast<__m256i*>(dst + i), a);
        _mm256_store_si256(reinterpret_cast<__m256i*>(dst + i + 16), b);
    }
}

inline void avx2_sub_inplace(int16_t* dst, const int16_t* w) {
    for (int i = 0; i < FT_HIDDEN; i += 32) {
        __m256i a = _mm256_load_si256(reinterpret_cast<const __m256i*>(dst + i));
        __m256i b = _mm256_load_si256(reinterpret_cast<const __m256i*>(dst + i + 16));
        a = _mm256_sub_epi16(a, _mm256_load_si256(reinterpret_cast<const __m256i*>(w + i)));
        b = _mm256_sub_epi16(b, _mm256_load_si256(reinterpret_cast<const __m256i*>(w + i + 16)));
        _mm256_store_si256(reinterpret_cast<__m256i*>(dst + i), a);
        _mm256_store_si256(reinterpret_cast<__m256i*>(dst + i + 16), b);
    }
}

inline void avx2_add1_sub1(int16_t* dst, const int16_t* src, const int16_t* add0, const int16_t* sub0) {
    for (int i = 0; i < FT_HIDDEN; i += 32) {
        __m256i a = _mm256_load_si256(reinterpret_cast<const __m256i*>(src + i));
        __m256i b = _mm256_load_si256(reinterpret_cast<const __m256i*>(src + i + 16));
        a = _mm256_add_epi16(a, _mm256_load_si256(reinterpret_cast<const __m256i*>(add0 + i)));
        b = _mm256_add_epi16(b, _mm256_load_si256(reinterpret_cast<const __m256i*>(add0 + i + 16)));
        a = _mm256_sub_epi16(a, _mm256_load_si256(reinterpret_cast<const __m256i*>(sub0 + i)));
        b = _mm256_sub_epi16(b, _mm256_load_si256(reinterpret_cast<const __m256i*>(sub0 + i + 16)));
        _mm256_store_si256(reinterpret_cast<__m256i*>(dst + i), a);
        _mm256_store_si256(reinterpret_cast<__m256i*>(dst + i + 16), b);
    }
}

inline void avx2_add1_sub2(int16_t* dst, const int16_t* src, const int16_t* add0,
                           const int16_t* sub0, const int16_t* sub1) {
    for (int i = 0; i < FT_HIDDEN; i += 32) {
        __m256i a = _mm256_load_si256(reinterpret_cast<const __m256i*>(src + i));
        __m256i b = _mm256_load_si256(reinterpret_cast<const __m256i*>(src + i + 16));
        a = _mm256_add_epi16(a, _mm256_load_si256(reinterpret_cast<const __m256i*>(add0 + i)));
        b = _mm256_add_epi16(b, _mm256_load_si256(reinterpret_cast<const __m256i*>(add0 + i + 16)));
        a = _mm256_sub_epi16(a, _mm256_load_si256(reinterpret_cast<const __m256i*>(sub0 + i)));
        b = _mm256_sub_epi16(b, _mm256_load_si256(reinterpret_cast<const __m256i*>(sub0 + i + 16)));
        a = _mm256_sub_epi16(a, _mm256_load_si256(reinterpret_cast<const __m256i*>(sub1 + i)));
        b = _mm256_sub_epi16(b, _mm256_load_si256(reinterpret_cast<const __m256i*>(sub1 + i + 16)));
        _mm256_store_si256(reinterpret_cast<__m256i*>(dst + i), a);
        _mm256_store_si256(reinterpret_cast<__m256i*>(dst + i + 16), b);
    }
}

inline void avx2_add2_sub2(int16_t* dst, const int16_t* src, const int16_t* add0, const int16_t* add1,
                           const int16_t* sub0, const int16_t* sub1) {
    for (int i = 0; i < FT_HIDDEN; i += 32) {
        __m256i a = _mm256_load_si256(reinterpret_cast<const __m256i*>(src + i));
        __m256i b = _mm256_load_si256(reinterpret_cast<const __m256i*>(src + i + 16));
        a = _mm256_add_epi16(a, _mm256_load_si256(reinterpret_cast<const __m256i*>(add0 + i)));
        b = _mm256_add_epi16(b, _mm256_load_si256(reinterpret_cast<const __m256i*>(add0 + i + 16)));
        a = _mm256_add_epi16(a, _mm256_load_si256(reinterpret_cast<const __m256i*>(add1 + i)));
        b = _mm256_add_epi16(b, _mm256_load_si256(reinterpret_cast<const __m256i*>(add1 + i + 16)));
        a = _mm256_sub_epi16(a, _mm256_load_si256(reinterpret_cast<const __m256i*>(sub0 + i)));
        b = _mm256_sub_epi16(b, _mm256_load_si256(reinterpret_cast<const __m256i*>(sub0 + i + 16)));
        a = _mm256_sub_epi16(a, _mm256_load_si256(reinterpret_cast<const __m256i*>(sub1 + i)));
        b = _mm256_sub_epi16(b, _mm256_load_si256(reinterpret_cast<const __m256i*>(sub1 + i + 16)));
        _mm256_store_si256(reinterpret_cast<__m256i*>(dst + i), a);
        _mm256_store_si256(reinterpret_cast<__m256i*>(dst + i + 16), b);
    }
}

// Deterministic Day-0 Bootstrap Weight Initializer:
// Encodes exact 1-cp PeSTO MG & EG Material + PSTs (via Hermite 4-lane Coarse+Fine Pairwise SCReLU),
// 16_hm King-Bucketed Pawn Shield & Quadratic Enemy King-Zone Danger, Non-Linear Pairwise Bishop Pair,
// Knight Outposts x Pawn Support, 7th-Rank Rook interactions, Passed/Advanced Pawn Push, and Threat Features.
void bootstrap_day0_weights(Network& net) {
    std::memset(&net, 0, sizeof(Network));

    // Pair channel allocation in [0..255] (u_k = acc[k], v_k = acc[256 + k]):
    //   0..3   : MG Majors Coarse (16 cp units, Hermite offsets 0,1,2,3; v=256)
    //   4..7   : MG Minors+Pawns Coarse (16 cp units, Hermite offsets 0,1,2,3; v=256)
    //   8..11  : MG Fine Residual ([-8..+8] cp, bias 128 + 0..3; v=256)
    //  12..15  : EG Majors Coarse (16 cp units, Hermite offsets 0,1,2,3; v=256)
    //  16..19  : EG Minors+Pawns Coarse (16 cp units, Hermite offsets 0,1,2,3; v=256)
    //  20..23  : EG Fine Residual ([-8..+8] cp, bias 128 + 0..3; v=256)
    //  24..27  : King Pawn Shield (Hermite 4-lane, 4 cp units; v=256)
    //  28      : Quadratic Enemy King-Zone Attack Danger (u = attack_units, v = attack_units!)
    //  29      : Non-Linear Pairwise Bishop Pair (u = light-sq bishop 96, v = dark-sq bishop 96!)
    //  30      : Knight Outpost x Friendly Central Pawn Support (u = outpost N, v = central P!)
    //  31      : Rook 7th-Rank x Enemy Back-Rank/7th Pawns (u = 7th-rank R, v = enemy 7th/8th target!)
    //  32..35  : Advanced / Passed-Candidate Pawns Rank 5-7 (Hermite 4-lane; v=256)
    //  36..39  : Our Threats on Enemy Pieces (Hermite 4-lane, Threat features 0..63; v=256)
    //  40..43  : Enemy Threats on Our Pieces (Hermite 4-lane, Threat features 64..127; v=256)
    //  44..47  : Central Mobility & Piece Activity (Hermite 4-lane; v=256)

    auto init_hermite_rail = [&](int base_pair, int16_t base_bias) {
        for (int j = 0; j < 4; ++j) {
            net.ft_biases[base_pair + j] = static_cast<int16_t>(base_bias + j);
            net.ft_biases[FT_PAIRS + base_pair + j] = QA;  // constant rail v = 256 -> (u * 256) >> 10 == u >> 2
        }
    };

    init_hermite_rail(0,  0);
    init_hermite_rail(4,  0);
    init_hermite_rail(8,  128);
    init_hermite_rail(12, 0);
    init_hermite_rail(16, 0);
    init_hermite_rail(20, 128);
    init_hermite_rail(24, 32);  // Pawn shield centered at 32 so missing shield penalties also work
    init_hermite_rail(32, 0);
    init_hermite_rail(36, 0);
    init_hermite_rail(40, 0);
    init_hermite_rail(44, 64);

    // Pairwise non-linear interaction channels start at 0 bias on both u and v
    net.ft_biases[28] = 0; net.ft_biases[FT_PAIRS + 28] = 0;  // Quadratic king danger
    net.ft_biases[29] = 0; net.ft_biases[FT_PAIRS + 29] = 0;  // Bishop pair (light * dark)
    net.ft_biases[30] = 0; net.ft_biases[FT_PAIRS + 30] = 16; // Outpost N * pawn support
    net.ft_biases[31] = 0; net.ft_biases[FT_PAIRS + 31] = 16; // 7th-rank R * enemy targets

    auto add_hermite_weight = [&](int feat_idx, int base_pair, int16_t delta) {
        for (int j = 0; j < 4; ++j) {
            net.ft_weights[feat_idx][base_pair + j] =
                static_cast<int16_t>(net.ft_weights[feat_idx][base_pair + j] + delta);
        }
    };

    // Populate 768 x 16_hm King-Bucketed Piece-Square features
    for (int kb = 0; kb < KING_BUCKETS; ++kb) {
        int kf = BUCKET_REP_FILE[kb];
        int kr = BUCKET_REP_RANK[kb];

        for (int rel_color = 0; rel_color <= 1; ++rel_color) {
            for (int pt = PAWN; pt <= KING; ++pt) {
                for (int rel_sq = 0; rel_sq < 64; ++rel_sq) {
                    int feat = kb * 768 + (rel_color * 6 + pt) * 64 + rel_sq;
                    int f = file_of(rel_sq);
                    int r = rank_of(rel_sq);
                    int pesto_idx = rel_sq ^ 56;  // PeSTO tables have Rank 8 at index 0..7

                    if (rel_color == 0) {
                        // 1. Exact Coarse + Fine PeSTO MG & EG decomposition for friendly pieces
                        int mg_cp = PESTO_MG_VAL[pt] + PESTO_MG_PST[pt][pesto_idx];
                        int eg_cp = PESTO_EG_VAL[pt] + PESTO_EG_PST[pt][pesto_idx];

                        int mg_q = static_cast<int>(std::lround(mg_cp / 16.0));
                        int mg_r = mg_cp - 16 * mg_q;
                        int eg_q = static_cast<int>(std::lround(eg_cp / 16.0));
                        int eg_r = eg_cp - 16 * eg_q;

                        int mg_coarse_pair = (pt == ROOK || pt == QUEEN) ? 0 : 4;
                        int eg_coarse_pair = (pt == ROOK || pt == QUEEN) ? 12 : 16;

                        add_hermite_weight(feat, mg_coarse_pair, static_cast<int16_t>(mg_q));
                        add_hermite_weight(feat, 8,              static_cast<int16_t>(mg_r));
                        add_hermite_weight(feat, eg_coarse_pair, static_cast<int16_t>(eg_q));
                        add_hermite_weight(feat, 20,             static_cast<int16_t>(eg_r));

                        // 2. King-bucketed Pawn Shield (for castled / back-rank king buckets kb < 8)
                        if (pt == PAWN && kb < 8) {
                            int df = std::abs(f - kf);
                            int dr = r - kr;
                            if (df <= 1 && dr == 1) {
                                add_hermite_weight(feat, 24, 6);  // +24 cp close pawn shield
                            } else if (df <= 1 && dr == 2) {
                                add_hermite_weight(feat, 24, 3);  // +12 cp advanced shield
                            }
                        }

                        // 3. Non-Linear Pairwise Bishop Pair (light vs dark square in mirrored coords)
                        if (pt == BISHOP) {
                            bool is_light = ((f + r) & 1) != 0;
                            if (is_light) {
                                net.ft_weights[feat][29] = 96;
                            } else {
                                net.ft_weights[feat][FT_PAIRS + 29] = 96;
                            }
                        }

                        // 4. Knight Outposts (ranks 5-6, files c..f) x Central Pawn Support
                        if (pt == KNIGHT && r >= 3 && r <= 5 && f >= 1 && f <= 6) {
                            net.ft_weights[feat][30] = (f >= 2 && f <= 5) ? 64 : 40;
                        }
                        if (pt == PAWN && r >= 2 && r <= 4 && f >= 1 && f <= 6) {
                            net.ft_weights[feat][FT_PAIRS + 30] = 24;
                        }

                        // 5. Rook on 7th Rank
                        if (pt == ROOK && r == 6) {
                            net.ft_weights[feat][31] = 80;
                        }

                        // 6. Advanced / Passed-Candidate Pawns (ranks 5, 6, 7)
                        if (pt == PAWN && r >= 4) {
                            int bonus = (r == 4) ? 2 : (r == 5 ? 5 : 10);
                            add_hermite_weight(feat, 32, static_cast<int16_t>(bonus));
                        }

                        // 7. Central Piece Activity & Mobility Proxy
                        if (pt != PAWN && pt != KING) {
                            int center_dist = std::abs(2 * f - 7) + std::abs(2 * r - 7);
                            int act = std::max(0, 5 - center_dist / 2);
                            if (act > 0) {
                                add_hermite_weight(feat, 44, static_cast<int16_t>(act));
                            }
                        }
                    } else {
                        // Enemy pieces relative to our King bucket kb:
                        // Quadratic King-Zone Attack Danger (Chebyshev distance <= 2 from our King!)
                        int cheb = std::max(std::abs(f - kf), std::abs(r - kr));
                        if (cheb <= 3 && pt != KING) {
                            int atk = 0;
                            if (cheb <= 1) {
                                constexpr int RING1[6] = {18, 28, 28, 34, 56, 0};
                                atk = RING1[pt];
                            } else if (cheb == 2) {
                                constexpr int RING2[6] = {10, 20, 18, 22, 40, 0};
                                atk = RING2[pt];
                            } else if (cheb == 3 && (pt == QUEEN || pt == BISHOP || pt == ROOK)) {
                                atk = (pt == QUEEN) ? 18 : 10;
                            }
                            if (atk > 0) {
                                net.ft_weights[feat][28] = static_cast<int16_t>(atk);
                                net.ft_weights[feat][FT_PAIRS + 28] = static_cast<int16_t>(atk);
                            }
                        }

                        // Enemy pawns on 7th rank or enemy king trapped on 8th rank feeds 7th-rank Rook target v
                        if ((pt == PAWN && r == 6) || (pt == KING && r == 7)) {
                            net.ft_weights[feat][FT_PAIRS + 31] = 48;
                        }
                    }
                }
            }
        }
    }

    // Populate Threat Features (12288..12415)
    for (int rel_sq = 0; rel_sq < 64; ++rel_sq) {
        int f = file_of(rel_sq);
        int r = rank_of(rel_sq);
        bool central = (f >= 2 && f <= 5 && r >= 2 && r <= 5);
        int16_t w_threat = central ? 6 : 5;

        int our_threat_feat = PSQ_FEATURES + rel_sq;
        int opp_threat_feat = PSQ_FEATURES + 64 + rel_sq;
        add_hermite_weight(our_threat_feat, 36, w_threat);
        add_hermite_weight(opp_threat_feat, 40, w_threat);
    }

    // Helper to wire Hermite 4-lane channels into L1 (with L1_SHIFT = 2 -> scale factor 4)
    auto set_l1_hermite = [&](int ob, int l1_idx, int base_pair, int8_t stm_w, int8_t nstm_w) {
        for (int j = 0; j < 4; ++j) {
            net.l1_weights[ob][l1_idx][base_pair + j]            = stm_w;
            net.l1_weights[ob][l1_idx][FT_PAIRS + base_pair + j] = nstm_w;
        }
    };

    // Configure L1 (512 -> 16), L2 (16 -> 32), and L3 (32 -> 1) across all 8 Material Output Buckets
    for (int ob = 0; ob < OUT_BUCKETS; ++ob) {
        // L1 Neuron 0 (+MG) & Neuron 1 (-MG): 16*4 = 64 for coarse, 1*4 = 4 for fine residual
        set_l1_hermite(ob, 0, 0,  +64, -64);
        set_l1_hermite(ob, 0, 4,  +64, -64);
        set_l1_hermite(ob, 0, 8,   +4,  -4);

        set_l1_hermite(ob, 1, 0,  -64, +64);
        set_l1_hermite(ob, 1, 4,  -64, +64);
        set_l1_hermite(ob, 1, 8,   -4,  +4);

        // L1 Neuron 2 (+EG) & Neuron 3 (-EG)
        set_l1_hermite(ob, 2, 12, +64, -64);
        set_l1_hermite(ob, 2, 16, +64, -64);
        set_l1_hermite(ob, 2, 20,  +4,  -4);

        set_l1_hermite(ob, 3, 12, -64, +64);
        set_l1_hermite(ob, 3, 16, -64, +64);
        set_l1_hermite(ob, 3, 20,  -4,  +4);

        // L1 Neuron 4 (+KingSafety) & Neuron 5 (-KingSafety):
        // Pawn shield (+16 == 4 cp/unit) + Quadratic King Attack (-24 on us, +28 on enemy for Tal initiative!)
        set_l1_hermite(ob, 4, 24, +16, -16);
        net.l1_weights[ob][4][28]            = -24;
        net.l1_weights[ob][4][FT_PAIRS + 28] = +28;

        set_l1_hermite(ob, 5, 24, -16, +16);
        net.l1_weights[ob][5][28]            = +24;
        net.l1_weights[ob][5][FT_PAIRS + 28] = -28;

        // L1 Neuron 6 (+Positional: Bishop Pair, Outposts, 7th-Rank Rook, Passed Pawns, Activity) & Neuron 7 (-)
        net.l1_weights[ob][6][29]            = +20;  // (96*96>>10)=9 * 20 / 4 = +45 cp Bishop Pair!
        net.l1_weights[ob][6][FT_PAIRS + 29] = -20;
        net.l1_weights[ob][6][30]            = +16;  // Knight outpost
        net.l1_weights[ob][6][FT_PAIRS + 30] = -16;
        net.l1_weights[ob][6][31]            = +20;  // Rook on 7th rank
        net.l1_weights[ob][6][FT_PAIRS + 31] = -20;
        set_l1_hermite(ob, 6, 32, +16, -16);         // Advanced/passed pawns
        set_l1_hermite(ob, 6, 44,  +8,  -8);         // Central activity

        net.l1_weights[ob][7][29]            = -20;
        net.l1_weights[ob][7][FT_PAIRS + 29] = +20;
        net.l1_weights[ob][7][30]            = -16;
        net.l1_weights[ob][7][FT_PAIRS + 30] = +16;
        net.l1_weights[ob][7][31]            = -20;
        net.l1_weights[ob][7][FT_PAIRS + 31] = +20;
        set_l1_hermite(ob, 7, 32, -16, +16);
        set_l1_hermite(ob, 7, 44,  -8,  +8);

        // L1 Neuron 8 (+Tactical Threats) & Neuron 9 (-Tactical Threats)
        // Asymmetric STM initiative: having threats on STM turn is worth more than opponent threats we can parry
        set_l1_hermite(ob, 8, 36, +16,  -8);
        set_l1_hermite(ob, 8, 40,  -8, +16);

        set_l1_hermite(ob, 9, 36, -16,  +8);
        set_l1_hermite(ob, 9, 40,  +8, -16);

        // L1 Neurons 10 & 11: Sacrificial King-Attack Synergy (Enemy king danger + Our threats)
        net.l1_weights[ob][10][FT_PAIRS + 28] = +16;
        set_l1_hermite(ob, 10, 36, +8, 0);
        net.l1_biases[ob][10] = -40 * 4;  // activates only when genuine multi-piece attack + threats exist!

        net.l1_weights[ob][11][28] = +16;
        set_l1_hermite(ob, 11, 36, 0, +8);
        net.l1_biases[ob][11] = -40 * 4;

        // Tapered phase interpolation weights for material bucket ob in [0..7] (scale 64 = 1.0)
        int16_t mg_w = static_cast<int16_t>(std::lround(64.0 * ob / 7.0));
        int16_t eg_w = static_cast<int16_t>(64 - mg_w);
        int16_t ks_w = static_cast<int16_t>(12 + (52 * ob) / 7);   // King safety strongest in opening/MG
        int16_t ps_w = static_cast<int16_t>(52 + (24 * (7 - ob)) / 7);  // Passed pawns/BP stronger in EG

        // L2 (16 -> 32, scale 64):
        net.l2_weights[ob][0][0] = mg_w;
        net.l2_weights[ob][0][2] = eg_w;
        net.l2_weights[ob][1][1] = mg_w;
        net.l2_weights[ob][1][3] = eg_w;

        net.l2_weights[ob][2][4] = ks_w;
        net.l2_weights[ob][3][5] = ks_w;

        net.l2_weights[ob][4][6] = ps_w;
        net.l2_weights[ob][5][7] = ps_w;

        net.l2_weights[ob][6][8] = 64;
        net.l2_weights[ob][7][9] = 64;

        net.l2_weights[ob][8][10] = ks_w;
        net.l2_weights[ob][9][11] = ks_w;

        // L3 (32 -> 1, scale 64):
        net.l3_weights[ob][0] = +64;
        net.l3_weights[ob][1] = -64;
        net.l3_weights[ob][2] = +64;
        net.l3_weights[ob][3] = -64;
        net.l3_weights[ob][4] = +64;
        net.l3_weights[ob][5] = -64;
        net.l3_weights[ob][6] = +64;
        net.l3_weights[ob][7] = -64;
        net.l3_weights[ob][8] = +32;
        net.l3_weights[ob][9] = -32;

        // Side-to-move tempo bonus: +6 cp in endgame up to +13 cp in opening
        int tempo_cp = 6 + ob;
        net.l3_biases[ob] = tempo_cp * 64;

        // The values above were written for >>6 layer-2/3 shifts. Inference now shifts by 12 (finer
        // steps for trained nets), so scale them by 64: the result is bit-identical.
        for (auto& row : net.l2_weights[ob]) for (auto& w : row) w = static_cast<int16_t>(w * 64);
        for (auto& b : net.l2_biases[ob]) b *= 64;
        for (auto& w : net.l3_weights[ob]) w = static_cast<int16_t>(w * 64);
        net.l3_biases[ob] *= 64;
    }
}

}  // namespace

// The two small layers again, stored by input instead of by output: an input that is zero is skipped whole, and
// all outputs are summed side by side. Same arithmetic, so the evaluation is identical to the plain version.
struct FastLayers {
    alignas(64) int8_t  l1[OUT_BUCKETS][L1_INPUTS / 4][L1_SIZE * 4];
    alignas(64) int16_t l2[OUT_BUCKETS][L1_SIZE / 2][L2_SIZE * 2];
};
static std::unique_ptr<FastLayers> g_fast;

static void build_fast_layers() {
    auto fast = std::make_unique<FastLayers>();
    for (int ob = 0; ob < OUT_BUCKETS; ++ob) {
        for (int r = 0; r < L1_SIZE; ++r)
            for (int c = 0; c < L1_INPUTS; ++c) fast->l1[ob][c / 4][r * 4 + c % 4] = g_net->l1_weights[ob][r][c];
        for (int r = 0; r < L2_SIZE; ++r)
            for (int c = 0; c < L1_SIZE; ++c) fast->l2[ob][c / 2][r * 2 + c % 2] = g_net->l2_weights[ob][r][c];
    }
    g_fast = std::move(fast);
}

// acc + the sums of four neighbouring uint8 * int8 products. Inputs stay <= 128, so nothing saturates.
static inline __m256i dot4(__m256i acc, __m256i u, __m256i w) {
#if defined(__AVXVNNI__)
    return _mm256_dpbusd_avx_epi32(acc, u, w);
#else
    return _mm256_add_epi32(acc, _mm256_madd_epi16(_mm256_maddubs_epi16(u, w), _mm256_set1_epi16(1)));
#endif
}

void king_bucket_and_hm(int persp, int ksq, int& kb_out, int& hm_out) {
    int rel_ksq = (persp == WHITE) ? ksq : (ksq ^ 56);
    hm_out = (file_of(rel_ksq) >= 4) ? 1 : 0;
    int mirrored = rel_ksq ^ (hm_out ? 7 : 0);
    kb_out = HM_KING_BUCKET_TABLE[rank_of(mirrored)][file_of(mirrored)];
}

int material_output_bucket(const Position& pos) {
    int cnt = popcount(pos.pieces());
    return std::clamp((cnt - 2) / 4, 0, OUT_BUCKETS - 1);
}

void init_nnue() {
    if (!g_net) {
        g_net = std::make_unique<Network>();
    }
    bootstrap_day0_weights(*g_net);
    build_fast_layers();
    g_external_loaded = false;
}

bool is_external_nnue_loaded() {
    return g_external_loaded;
}

bool save_nnue(const std::string& path) {
    if (!g_net) init_nnue();
    std::ofstream ofs(path, std::ios::binary);
    if (!ofs) return false;

    NnueFileHeader hdr{};
    std::memcpy(hdr.magic, "ARKISNN3", 8);
    hdr.version = 3;
    hdr.ft_inputs = FT_INPUTS;
    hdr.ft_hidden = FT_HIDDEN;
    hdr.l1_size = L1_SIZE;
    hdr.l2_size = L2_SIZE;
    hdr.out_buckets = OUT_BUCKETS;

    ofs.write(reinterpret_cast<const char*>(&hdr), sizeof(hdr));
    ofs.write(reinterpret_cast<const char*>(g_net.get()), sizeof(Network));
    return ofs.good();
}

bool load_nnue(const std::string& path) {
    if (path.empty() || path == "<empty>") return false;
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) return false;

    NnueFileHeader hdr{};
    ifs.read(reinterpret_cast<char*>(&hdr), sizeof(hdr));
    if (!ifs || std::memcmp(hdr.magic, "ARKISNN3", 8) != 0 || hdr.version != 3 ||
        hdr.ft_inputs != FT_INPUTS || hdr.ft_hidden != FT_HIDDEN ||
        hdr.l1_size != L1_SIZE || hdr.l2_size != L2_SIZE || hdr.out_buckets != OUT_BUCKETS) {
        return false;
    }

    auto loaded = std::make_unique<Network>();
    ifs.read(reinterpret_cast<char*>(loaded.get()), sizeof(Network));
    if (!ifs) return false;

    g_net = std::move(loaded);
    build_fast_layers();
    g_external_loaded = true;
    return true;
}

WDLProbs eval_to_wdl(int eval_cp, int phase) {
    // Smooth phase-aware logistic WDL model (endgames draw slightly less at high cp, middlegames have wider draw band)
    double cp = std::clamp(static_cast<double>(eval_cp), -4000.0, 4000.0);
    double scale = 190.0 + 3.5 * phase;
    double draw_spread = 95.0 + 2.5 * phase;

    double w = 1.0 / (1.0 + std::exp(-(cp - draw_spread) / scale));
    double l = 1.0 / (1.0 + std::exp((cp + draw_spread) / scale));
    double d = std::max(0.0, 1.0 - w - l);
    double sum = w + d + l;
    if (sum > 0.0) {
        w /= sum;
        d /= sum;
        l /= sum;
    }
    return {w, d, l};
}

EvalState::EvalState() {
    reset();
}

void EvalState::reset() {
    for (auto& acc : stack_) {
        acc.computed[0] = false;
        acc.computed[1] = false;
        acc.state_idx = -1;
    }
    for (int p = 0; p < 2; ++p) {
        for (int kb = 0; kb < KING_BUCKETS; ++kb) {
            for (int hm = 0; hm < 2; ++hm) {
                finny_[p][kb][hm].valid = false;
            }
        }
    }
}

void EvalState::refresh_perspective(const Position& pos, Accumulator& acc, int persp, int kb, int hm) {
    const Network& net = *g_net;
    FinnyEntry& fe = finny_[persp][kb][hm];

    if (!fe.valid) {
        avx2_copy(fe.v, net.ft_biases);
        fe.by_color[0] = fe.by_color[1] = 0;
        for (int pt = 0; pt < 6; ++pt) fe.by_type[pt] = 0;
        fe.valid = true;
    }

    for (int c = WHITE; c <= BLACK; ++c) {
        for (int pt = PAWN; pt <= KING; ++pt) {
            Bitboard prev_bb = fe.by_color[c] & fe.by_type[pt];
            Bitboard curr_bb = pos.pieces(c, pt);
            Bitboard added   = curr_bb & ~prev_bb;
            Bitboard removed = prev_bb & ~curr_bb;

            while (added) {
                int sq = pop_lsb(added);
                int feat = psq_feature_index(persp, kb, hm, c, pt, sq);
                avx2_add_inplace(fe.v, net.ft_weights[feat]);
            }
            while (removed) {
                int sq = pop_lsb(removed);
                int feat = psq_feature_index(persp, kb, hm, c, pt, sq);
                avx2_sub_inplace(fe.v, net.ft_weights[feat]);
            }
        }
    }

    fe.by_color[WHITE] = pos.pieces_by_color(WHITE);
    fe.by_color[BLACK] = pos.pieces_by_color(BLACK);
    for (int pt = PAWN; pt <= KING; ++pt) {
        fe.by_type[pt] = pos.pieces_by_type(pt);
    }

    avx2_copy(acc.v[persp], fe.v);
    acc.king_bucket[persp] = kb;
    acc.hm[persp] = hm;
    acc.computed[persp] = true;
}

void EvalState::ensure_accumulator(const Position& pos, int ply, int persp) {
    const int clamped_ply = std::clamp(ply, 0, static_cast<int>(stack_.size()) - 1);
    const int cur_sidx = pos.state_index();

    int kb = 0, hm = 0;
    king_bucket_and_hm(persp, pos.king_sq(persp), kb, hm);

    // An entry is only reusable if it belongs to this exact position: sibling moves at the
    // same ply share state_idx, so the Zobrist key is what tells them apart.
    auto belongs = [&](const Accumulator& a, int sidx) {
        return a.state_idx == sidx && a.key == pos.state_at(sidx).key;
    };
    auto claim = [&](Accumulator& a, int sidx) {
        if (!belongs(a, sidx)) {
            a.computed[0] = a.computed[1] = false;
            a.state_idx = sidx;
            a.key = pos.state_at(sidx).key;
        }
    };

    Accumulator& cur = stack_[clamped_ply];
    if (cur.computed[persp] && belongs(cur, cur_sidx) &&
        cur.king_bucket[persp] == kb && cur.hm[persp] == hm) {
        return;
    }

    // Walk backward up the search stack to find a valid ancestor with the same (kb, hm)
    int anc_ply = -1;
    for (int p = clamped_ply - 1; p >= 0; --p) {
        int expected_sidx = cur_sidx - (clamped_ply - p);
        if (expected_sidx < 0) break;
        const Accumulator& cand = stack_[p];
        if (cand.computed[persp] && belongs(cand, expected_sidx) &&
            cand.king_bucket[persp] == kb && cand.hm[persp] == hm) {
            anc_ply = p;
            break;
        }
        // If king of persp moved on step expected_sidx + 1, inspect whether bucket changed
        const DirtyPiece& dp = pos.state_at(expected_sidx + 1).dirty;
        if (dp.king_moved && dp.moved_color == persp) {
            int was_kb = 0, was_hm = 0;   // a king step inside its bucket changes nothing but the king itself
            king_bucket_and_hm(persp, dp.removed[0].sq, was_kb, was_hm);
            if (was_kb != kb || was_hm != hm) break;
        }
    }

    if (anc_ply < 0) {
        claim(cur, cur_sidx);
        refresh_perspective(pos, cur, persp, kb, hm);
        return;
    }

    const Network& net = *g_net;
    for (int p = anc_ply + 1; p <= clamped_ply; ++p) {
        int sidx = cur_sidx - (clamped_ply - p);
        Accumulator& dst = stack_[p];
        const Accumulator& src = stack_[p - 1];
        claim(dst, sidx);

        const DirtyPiece& dp = pos.state_at(sidx).dirty;
        if (dp.rem_cnt == 0 && dp.add_cnt == 0) {
            avx2_copy(dst.v[persp], src.v[persp]);
        } else if (dp.rem_cnt == 1 && dp.add_cnt == 1) {
            int f_add0 = psq_feature_index(persp, kb, hm, color_of(dp.added[0].pc), type_of(dp.added[0].pc), dp.added[0].sq);
            int f_sub0 = psq_feature_index(persp, kb, hm, color_of(dp.removed[0].pc), type_of(dp.removed[0].pc), dp.removed[0].sq);
            avx2_add1_sub1(dst.v[persp], src.v[persp], net.ft_weights[f_add0], net.ft_weights[f_sub0]);
        } else if (dp.rem_cnt == 2 && dp.add_cnt == 1) {
            int f_add0 = psq_feature_index(persp, kb, hm, color_of(dp.added[0].pc), type_of(dp.added[0].pc), dp.added[0].sq);
            int f_sub0 = psq_feature_index(persp, kb, hm, color_of(dp.removed[0].pc), type_of(dp.removed[0].pc), dp.removed[0].sq);
            int f_sub1 = psq_feature_index(persp, kb, hm, color_of(dp.removed[1].pc), type_of(dp.removed[1].pc), dp.removed[1].sq);
            avx2_add1_sub2(dst.v[persp], src.v[persp], net.ft_weights[f_add0], net.ft_weights[f_sub0], net.ft_weights[f_sub1]);
        } else if (dp.rem_cnt == 2 && dp.add_cnt == 2) {
            int f_add0 = psq_feature_index(persp, kb, hm, color_of(dp.added[0].pc), type_of(dp.added[0].pc), dp.added[0].sq);
            int f_add1 = psq_feature_index(persp, kb, hm, color_of(dp.added[1].pc), type_of(dp.added[1].pc), dp.added[1].sq);
            int f_sub0 = psq_feature_index(persp, kb, hm, color_of(dp.removed[0].pc), type_of(dp.removed[0].pc), dp.removed[0].sq);
            int f_sub1 = psq_feature_index(persp, kb, hm, color_of(dp.removed[1].pc), type_of(dp.removed[1].pc), dp.removed[1].sq);
            avx2_add2_sub2(dst.v[persp], src.v[persp], net.ft_weights[f_add0], net.ft_weights[f_add1],
                           net.ft_weights[f_sub0], net.ft_weights[f_sub1]);
        }

        dst.king_bucket[persp] = kb;
        dst.hm[persp] = hm;
        dst.computed[persp] = true;
    }
}

std::vector<int> active_features(const Position& pos, int persp) {
    int kb = 0, hm = 0;
    king_bucket_and_hm(persp, pos.king_sq(persp), kb, hm);
    std::vector<int> f;
    for (Bitboard b = pos.pieces(); b;) {
        const int sq = pop_lsb(b), pc = pos.piece_on(sq);
        f.push_back(psq_feature_index(persp, kb, hm, color_of(pc), type_of(pc), sq));
    }
    const Position::AttackInfo ai = pos.attack_info();
    for (Bitboard b = ai.threatened[persp ^ 1]; b;) f.push_back(threat_feature_index(persp, hm, true, pop_lsb(b)));
    for (Bitboard b = ai.threatened[persp]; b;) f.push_back(threat_feature_index(persp, hm, false, pop_lsb(b)));
    std::sort(f.begin(), f.end());
    return f;
}

// Attack/initiative preference in centipawns for the side to move, bounded so style can tip a close
// choice but never outweigh a real material or positional difference.
static int style_term(const Position& pos, const Position::AttackInfo& ai, const Style& s) {
    const int us = pos.side_to_move(), them = us ^ 1;
    const int pressure = ai.king_pressure[us] - ai.king_pressure[them];
    const int threats = popcount(ai.threatened[them]) - popcount(ai.threatened[us]);
    int v = (s.sharpness - 50) * s.initiative * std::clamp(3 * pressure + 6 * threats, -60, 60) / 5000;
    if (s.sacrifice > 0) {
        // Down material but pressing the king: soften the deficit (and the mirror image for them).
        const int deficit = pos.non_pawn_material(them) - pos.non_pawn_material(us);
        if (deficit > 0 && pressure >= 8) v += s.sacrifice * std::min(deficit, 400) / 1000;
        if (deficit < 0 && pressure <= -8) v -= s.sacrifice * std::min(-deficit, 400) / 1000;
    }
    return v;
}

int EvalState::evaluate(const Position& pos, int ply, const Style& style) {
    if (!g_net) init_nnue();
    const Network& net = *g_net;

    const int clamped_ply = std::clamp(ply, 0, static_cast<int>(stack_.size()) - 1);
    ensure_accumulator(pos, clamped_ply, WHITE);
    ensure_accumulator(pos, clamped_ply, BLACK);

    const Accumulator& acc = stack_[clamped_ply];
    const int stm = pos.side_to_move();
    const int nstm = stm ^ 1;

    const Position::AttackInfo ai = pos.attack_info();
    const Bitboard white_threatened = ai.threatened[WHITE];
    const Bitboard black_threatened = ai.threatened[BLACK];

    // Step 1: accumulator + active threat features -> pairwise SCReLU, (512)x2 int16 -> 512 uint8, all in registers.
    // u = clamp(acc[k], 0, 256), v = clamp(acc[256+k], 0, 256), act = ((u << 6) * v) >> 16 == (u * v) >> 10 in [0..64]
    const bool trained = g_external_loaded;
    alignas(64) uint8_t l1_in[L1_INPUTS];
    const __m256i zero16 = _mm256_setzero_si256();
    const __m256i qa16   = _mm256_set1_epi16(QA);

    for (int side_idx = 0; side_idx < 2; ++side_idx) {
        const int persp = (side_idx == 0) ? stm : nstm;
        const int hm = acc.hm[persp];
        const int16_t* add[64];
        int n_add = 0;
        for (Bitboard b = (persp == WHITE) ? black_threatened : white_threatened; b;)
            add[n_add++] = net.ft_weights[threat_feature_index(persp, hm, true, pop_lsb(b))];
        for (Bitboard b = (persp == WHITE) ? white_threatened : black_threatened; b;)
            add[n_add++] = net.ft_weights[threat_feature_index(persp, hm, false, pop_lsb(b))];

        const int16_t* base = acc.v[persp];
        uint8_t* out_ptr = l1_in + side_idx * FT_PAIRS;
        auto at = [](const int16_t* p) { return _mm256_load_si256(reinterpret_cast<const __m256i*>(p)); };
        for (int i = 0; i < FT_PAIRS; i += 32) {
            __m256i u0 = at(base + i), u1 = at(base + i + 16);
            __m256i v0 = at(base + FT_PAIRS + i), v1 = at(base + FT_PAIRS + i + 16);
            for (int k = 0; k < n_add; ++k) {
                u0 = _mm256_add_epi16(u0, at(add[k] + i));
                u1 = _mm256_add_epi16(u1, at(add[k] + i + 16));
                v0 = _mm256_add_epi16(v0, at(add[k] + FT_PAIRS + i));
                v1 = _mm256_add_epi16(v1, at(add[k] + FT_PAIRS + i + 16));
            }
            u0 = _mm256_slli_epi16(_mm256_min_epi16(_mm256_max_epi16(u0, zero16), qa16), 6);
            u1 = _mm256_slli_epi16(_mm256_min_epi16(_mm256_max_epi16(u1, zero16), qa16), 6);
            v0 = _mm256_min_epi16(_mm256_max_epi16(v0, zero16), qa16);
            v1 = _mm256_min_epi16(_mm256_max_epi16(v1, zero16), qa16);
            // Trained nets: round(u*v / 512) in [0..128]. The Day-0 net's hand-built channels rely on
            // the original floor(u*v / 1024) in [0..64], so it keeps that.
            const __m256i p0 = trained ? _mm256_mulhrs_epi16(u0, v0) : _mm256_mulhi_epi16(u0, v0);
            const __m256i p1 = trained ? _mm256_mulhrs_epi16(u1, v1) : _mm256_mulhi_epi16(u1, v1);
            _mm256_store_si256(reinterpret_cast<__m256i*>(out_ptr + i),
                               _mm256_permute4x64_epi64(_mm256_packus_epi16(p0, p1), 0xD8));
        }
    }

    const int ob = material_output_bucket(pos);
    const __m256i top32 = _mm256_set1_epi32(4096);
    auto crelu32 = [&](__m256i x) { return _mm256_min_epi32(_mm256_max_epi32(x, _mm256_setzero_si256()), top32); };

    // Step 2: L1 (512 uint8 x int8 -> 16 int16 Clamped ReLU [0..4096]), only the non-zero groups of four inputs
    int active[L1_INPUTS / 4], n_active = 0;
    for (int c = 0; c < L1_INPUTS / 4; c += 8) {
        const __m256i group = _mm256_load_si256(reinterpret_cast<const __m256i*>(l1_in + 4 * c));
        unsigned used = 0xFF ^ static_cast<unsigned>(_mm256_movemask_ps(_mm256_castsi256_ps(_mm256_cmpeq_epi32(group, _mm256_setzero_si256()))));
        for (; used; used &= used - 1) active[n_active++] = c + __builtin_ctz(used);
    }
    const auto& w1 = g_fast->l1[ob];
    auto in4 = [&](int c) { int32_t x; std::memcpy(&x, l1_in + 4 * c, 4); return _mm256_set1_epi32(x); };
    auto w1at = [&](int c, int half) { return _mm256_load_si256(reinterpret_cast<const __m256i*>(w1[c] + 32 * half)); };
    __m256i a0 = _mm256_load_si256(reinterpret_cast<const __m256i*>(net.l1_biases[ob]));
    __m256i a1 = _mm256_load_si256(reinterpret_cast<const __m256i*>(net.l1_biases[ob] + 8));
    __m256i b0 = _mm256_setzero_si256(), b1 = b0, c0 = b0, c1 = b0;
    int k = 0;
    for (; k + 2 < n_active; k += 3) {      // three independent sums keep the multiplier busy
        const int i0 = active[k], i1 = active[k + 1], i2 = active[k + 2];
        const __m256i x0 = in4(i0), x1 = in4(i1), x2 = in4(i2);
        a0 = dot4(a0, x0, w1at(i0, 0)); a1 = dot4(a1, x0, w1at(i0, 1));
        b0 = dot4(b0, x1, w1at(i1, 0)); b1 = dot4(b1, x1, w1at(i1, 1));
        c0 = dot4(c0, x2, w1at(i2, 0)); c1 = dot4(c1, x2, w1at(i2, 1));
    }
    for (; k < n_active; ++k) {
        const __m256i x = in4(active[k]);
        a0 = dot4(a0, x, w1at(active[k], 0)); a1 = dot4(a1, x, w1at(active[k], 1));
    }
    const __m128i l1_shift = _mm_cvtsi32_si128(trained ? 3 : 2);
    a0 = crelu32(_mm256_sra_epi32(_mm256_add_epi32(a0, _mm256_add_epi32(b0, c0)), l1_shift));
    a1 = crelu32(_mm256_sra_epi32(_mm256_add_epi32(a1, _mm256_add_epi32(b1, c1)), l1_shift));
    alignas(32) int16_t l1_out[L1_SIZE];
    _mm256_store_si256(reinterpret_cast<__m256i*>(l1_out), _mm256_permute4x64_epi64(_mm256_packs_epi32(a0, a1), 0xD8));

    // Step 3: L2 (16 int16 -> 32 int16 Clamped ReLU [0..4096]), two inputs at a time into all 32 outputs
    __m256i s2[L2_SIZE / 8];
    for (int q = 0; q < L2_SIZE / 8; ++q) s2[q] = _mm256_load_si256(reinterpret_cast<const __m256i*>(net.l2_biases[ob] + 8 * q));
    for (int c = 0; c < L1_SIZE / 2; ++c) {
        int32_t pair;
        std::memcpy(&pair, l1_out + 2 * c, 4);
        if (!pair) continue;
        const __m256i x = _mm256_set1_epi32(pair);
        for (int q = 0; q < L2_SIZE / 8; ++q)
            s2[q] = _mm256_add_epi32(s2[q], _mm256_madd_epi16(x, _mm256_load_si256(reinterpret_cast<const __m256i*>(g_fast->l2[ob][c] + 16 * q))));
    }
    for (__m256i& v : s2) v = crelu32(_mm256_srai_epi32(v, 12));  // L2 weights: 4096 = 1.0

    // Step 4: AVX2 L3 (32 int16 -> 1 scalar output for active material bucket ob)
    const __m256i l2_v0 = _mm256_permute4x64_epi64(_mm256_packs_epi32(s2[0], s2[1]), 0xD8);
    const __m256i l2_v1 = _mm256_permute4x64_epi64(_mm256_packs_epi32(s2[2], s2[3]), 0xD8);
    const __m256i l3_w0 = _mm256_load_si256(reinterpret_cast<const __m256i*>(net.l3_weights[ob]));
    const __m256i l3_w1 = _mm256_load_si256(reinterpret_cast<const __m256i*>(net.l3_weights[ob] + 16));
    __m256i out32 = _mm256_add_epi32(_mm256_madd_epi16(l2_v0, l3_w0), _mm256_madd_epi16(l2_v1, l3_w1));
    int eval_cp = (hsum_epi32_avx2(out32) + net.l3_biases[ob]) >> 12;  // L3 weights: 1 = 1 cp per unit activation

    // Tal x Torch personality: see Style.
    if (!style.neutral()) eval_cp += style_term(pos, ai, style);

    return std::clamp(eval_cp, -VALUE_MATE_IN_MAX + 1, VALUE_MATE_IN_MAX - 1);
}

double EvalState::compute_sharpness(const Position& pos) const {
    int tw = pos.threat_count(WHITE);
    int tb = pos.threat_count(BLACK);
    int phase = pos.game_phase();

    // Measure opposite-side castling / king exposure + mutual threats + check tension
    int wk_f = file_of(pos.king_sq(WHITE));
    int bk_f = file_of(pos.king_sq(BLACK));
    bool opp_castling = ((wk_f <= 2 && bk_f >= 5) || (wk_f >= 5 && bk_f <= 2));

    double s = 0.15 + 0.012 * phase + 0.09 * (tw + tb);
    if (opp_castling && phase >= 10) s += 0.18;
    if (pos.in_check()) s += 0.20;
    return std::clamp(s, 0.0, 1.0);
}

}  // namespace arkis::nnue
