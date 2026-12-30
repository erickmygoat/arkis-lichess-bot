// ARKIS 2 - bitboards and magic slider attacks
#pragma once
#include <bit>
#include "types.h"

namespace arkis {

constexpr Bitboard FILE_A = 0x0101010101010101ULL;
constexpr Bitboard FILE_H = FILE_A << 7;
constexpr Bitboard RANK_1 = 0xFFULL;
constexpr Bitboard RANK_8 = RANK_1 << 56;

constexpr Bitboard sq_bb(int s) { return 1ULL << s; }
constexpr Bitboard file_bb(int s) { return FILE_A << file_of(s); }
constexpr Bitboard rank_bb(int s) { return RANK_1 << (8 * rank_of(s)); }

inline int popcount(Bitboard b) { return std::popcount(b); }
inline int lsb(Bitboard b) { return std::countr_zero(b); }
inline int pop_lsb(Bitboard& b) { int s = lsb(b); b &= b - 1; return s; }
inline bool more_than_one(Bitboard b) { return (b & (b - 1)) != 0; }

struct Magic {
    Bitboard mask;
    Bitboard magic;
    Bitboard* attacks;
    int shift;
    unsigned index(Bitboard occ) const { return unsigned(((occ & mask) * magic) >> shift); }
};

extern Bitboard PawnAttacks[2][64];
extern Bitboard KnightAttacks[64];
extern Bitboard KingAttacks[64];
extern Bitboard BetweenBB[64][64];
extern Bitboard LineBB[64][64];
extern Magic RookMagics[64];
extern Magic BishopMagics[64];

inline Bitboard rook_attacks(int s, Bitboard occ) { const Magic& m = RookMagics[s]; return m.attacks[m.index(occ)]; }
inline Bitboard bishop_attacks(int s, Bitboard occ) { const Magic& m = BishopMagics[s]; return m.attacks[m.index(occ)]; }
inline Bitboard queen_attacks(int s, Bitboard occ) { return rook_attacks(s, occ) | bishop_attacks(s, occ); }

inline Bitboard attacks_bb(int pt, int s, Bitboard occ = 0) {
    switch (pt) {
        case KNIGHT: return KnightAttacks[s];
        case BISHOP: return bishop_attacks(s, occ);
        case ROOK:   return rook_attacks(s, occ);
        case QUEEN:  return queen_attacks(s, occ);
        case KING:   return KingAttacks[s];
        default:     return 0;
    }
}

constexpr Bitboard LIGHT_SQUARES = 0x55AA55AA55AA55AAULL;
constexpr Bitboard DARK_SQUARES  = 0xAA55AA55AA55AA55ULL;

inline Bitboard pawn_attacks_bb(int c, Bitboard pawns) {
    return c == WHITE ? (((pawns << 7) & ~FILE_H) | ((pawns << 9) & ~FILE_A))
                      : (((pawns >> 9) & ~FILE_H) | ((pawns >> 7) & ~FILE_A));
}

void init_bitboards();

}  // namespace arkis
