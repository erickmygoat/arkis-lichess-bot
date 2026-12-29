// ARKIS 2 - bitboard tables, runtime magic generation (deterministic seed)
#include "bitboard.h"

namespace arkis {

Bitboard PawnAttacks[2][64];
Bitboard KnightAttacks[64];
Bitboard KingAttacks[64];
Bitboard BetweenBB[64][64];
Bitboard LineBB[64][64];
Magic RookMagics[64];
Magic BishopMagics[64];

namespace {

Bitboard RookTable[0x19000];
Bitboard BishopTable[0x1480];

constexpr int RookDirs[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
constexpr int BishopDirs[4][2] = {{1, 1}, {1, -1}, {-1, 1}, {-1, -1}};

Bitboard sliding_attack(const int dirs[4][2], int sq, Bitboard occ) {
    Bitboard att = 0;
    for (int d = 0; d < 4; ++d) {
        int f = file_of(sq) + dirs[d][0], r = rank_of(sq) + dirs[d][1];
        while (f >= 0 && f < 8 && r >= 0 && r < 8) {
            int s = make_sq(f, r);
            att |= sq_bb(s);
            if (occ & sq_bb(s)) break;
            f += dirs[d][0];
            r += dirs[d][1];
        }
    }
    return att;
}

struct PRNG {
    uint64_t s;
    uint64_t next() { s ^= s >> 12; s ^= s << 25; s ^= s >> 27; return s * 2685821657736338717ULL; }
    uint64_t sparse() { return next() & next() & next(); }
};

void init_magics(Bitboard table[], Magic magics[], const int dirs[4][2], uint64_t seed) {
    static Bitboard occupancy[4096], reference[4096];
    static int epoch[4096];
    int cnt = 0, size = 0;
    for (int i = 0; i < 4096; ++i) epoch[i] = 0;
    PRNG rng{seed};

    for (int s = 0; s < 64; ++s) {
        Bitboard edges = ((RANK_1 | RANK_8) & ~rank_bb(s)) | ((FILE_A | FILE_H) & ~file_bb(s));
        Magic& m = magics[s];
        m.mask = sliding_attack(dirs, s, 0) & ~edges;
        m.shift = 64 - popcount(m.mask);
        m.attacks = s == 0 ? table : magics[s - 1].attacks + size;

        size = 0;
        Bitboard b = 0;
        do {
            occupancy[size] = b;
            reference[size] = sliding_attack(dirs, s, b);
            ++size;
            b = (b - m.mask) & m.mask;
        } while (b);

        for (int i = 0; i < size;) {
            for (m.magic = 0; popcount((m.magic * m.mask) >> 56) < 6;) m.magic = rng.sparse();
            for (++cnt, i = 0; i < size; ++i) {
                unsigned idx = m.index(occupancy[i]);
                if (epoch[idx] < cnt) {
                    epoch[idx] = cnt;
                    m.attacks[idx] = reference[i];
                } else if (m.attacks[idx] != reference[i]) {
                    break;
                }
            }
        }
    }
}

Bitboard step_attacks(int s, const int (*offs)[2], int n) {
    Bitboard b = 0;
    for (int i = 0; i < n; ++i) {
        int f = file_of(s) + offs[i][0], r = rank_of(s) + offs[i][1];
        if (f >= 0 && f < 8 && r >= 0 && r < 8) b |= sq_bb(make_sq(f, r));
    }
    return b;
}

}  // namespace

void init_bitboards() {
    static const int knight[8][2] = {{1, 2}, {2, 1}, {2, -1}, {1, -2}, {-1, -2}, {-2, -1}, {-2, 1}, {-1, 2}};
    static const int king[8][2] = {{1, 0}, {1, 1}, {0, 1}, {-1, 1}, {-1, 0}, {-1, -1}, {0, -1}, {1, -1}};
    for (int s = 0; s < 64; ++s) {
        KnightAttacks[s] = step_attacks(s, knight, 8);
        KingAttacks[s] = step_attacks(s, king, 8);
        PawnAttacks[WHITE][s] = pawn_attacks_bb(WHITE, sq_bb(s));
        PawnAttacks[BLACK][s] = pawn_attacks_bb(BLACK, sq_bb(s));
    }

    init_magics(RookTable, RookMagics, RookDirs, 0x2545F4914F6CDD1DULL);
    init_magics(BishopTable, BishopMagics, BishopDirs, 0x9E3779B97F4A7C15ULL);

    for (int a = 0; a < 64; ++a)
        for (int b = 0; b < 64; ++b) {
            BetweenBB[a][b] = 0;
            LineBB[a][b] = 0;
            if (a == b) continue;
            if (bishop_attacks(a, 0) & sq_bb(b)) {
                LineBB[a][b] = (bishop_attacks(a, 0) & bishop_attacks(b, 0)) | sq_bb(a) | sq_bb(b);
                BetweenBB[a][b] = bishop_attacks(a, sq_bb(b)) & bishop_attacks(b, sq_bb(a));
            } else if (rook_attacks(a, 0) & sq_bb(b)) {
                LineBB[a][b] = (rook_attacks(a, 0) & rook_attacks(b, 0)) | sq_bb(a) | sq_bb(b);
                BetweenBB[a][b] = rook_attacks(a, sq_bb(b)) & rook_attacks(b, sq_bb(a));
            }
        }
}

}  // namespace arkis
