// ARKIS 2 - Perft-exact legal move generator
#include "movegen.h"

namespace arkis {

namespace {

enum GenMode : int { MODE_ALL = 0, MODE_CAPTURES = 1, MODE_QUIETS = 2 };

inline void add_promotions(MoveList& list, int from, int to, bool is_cap, GenMode mode) {
    if (mode == MODE_QUIETS) return;
    if (is_cap) {
        list.push(make_move(from, to, PROMO_CAP_Q));
        list.push(make_move(from, to, PROMO_CAP_R));
        list.push(make_move(from, to, PROMO_CAP_B));
        list.push(make_move(from, to, PROMO_CAP_N));
    } else {
        list.push(make_move(from, to, PROMO_Q));
        list.push(make_move(from, to, PROMO_R));
        list.push(make_move(from, to, PROMO_B));
        list.push(make_move(from, to, PROMO_N));
    }
}

template <GenMode Mode>
void generate_moves_impl(const Position& pos, MoveList& list) {
    list.clear();

    const int us = pos.side_to_move();
    const int them = us ^ 1;
    const Bitboard our_pieces = pos.pieces_by_color(us);
    const Bitboard their_pieces = pos.pieces_by_color(them);
    const Bitboard occ = pos.pieces();
    const Bitboard empty = ~occ;
    const int ksq = pos.king_sq(us);
    const Bitboard checkers = pos.checkers();

    // 1. King normal & capture moves (always checked against occ without our king)
    const Bitboard occ_no_king = occ ^ sq_bb(ksq);
    Bitboard king_targets = KingAttacks[ksq] & ~our_pieces;
    if constexpr (Mode == MODE_CAPTURES) {
        king_targets &= their_pieces;
    } else if constexpr (Mode == MODE_QUIETS) {
        king_targets &= empty;
    }
    while (king_targets) {
        int to = pop_lsb(king_targets);
        if (!pos.is_square_attacked(to, them, occ_no_king)) {
            int flag = (their_pieces & sq_bb(to)) ? CAPTURE : QUIET;
            list.push(make_move(ksq, to, flag));
        }
    }

    // If double check, ONLY king moves can be legal.
    if (more_than_one(checkers)) {
        return;
    }

    // Target mask for non-king moves: if in single check, must capture checker or block ray.
    Bitboard check_target = ~0ULL;
    if (checkers) {
        int checker_sq = lsb(checkers);
        check_target = BetweenBB[ksq][checker_sq] | sq_bb(checker_sq);
    }

    const Bitboard pinned = pos.blockers_for_king(us) & our_pieces;

    // 2. Castling (only when not in check and not captures-only)
    if constexpr (Mode != MODE_CAPTURES) {
        if (!checkers) {
            const int cr = pos.castling_rights();
            if (us == WHITE) {
                if ((cr & WK) && !(occ & (sq_bb(SQ_F1) | sq_bb(SQ_G1)))) {
                    if (!pos.is_square_attacked(SQ_F1, BLACK, occ) &&
                        !pos.is_square_attacked(SQ_G1, BLACK, occ)) {
                        list.push(make_move(SQ_E1, SQ_G1, KING_CASTLE));
                    }
                }
                if ((cr & WQ) && !(occ & (sq_bb(SQ_B1) | sq_bb(SQ_C1) | sq_bb(SQ_D1)))) {
                    if (!pos.is_square_attacked(SQ_D1, BLACK, occ) &&
                        !pos.is_square_attacked(SQ_C1, BLACK, occ)) {
                        list.push(make_move(SQ_E1, SQ_C1, QUEEN_CASTLE));
                    }
                }
            } else {
                if ((cr & BK) && !(occ & (sq_bb(SQ_F8) | sq_bb(SQ_G8)))) {
                    if (!pos.is_square_attacked(SQ_F8, WHITE, occ) &&
                        !pos.is_square_attacked(SQ_G8, WHITE, occ)) {
                        list.push(make_move(SQ_E8, SQ_G8, KING_CASTLE));
                    }
                }
                if ((cr & BQ) && !(occ & (sq_bb(SQ_B8) | sq_bb(SQ_C8) | sq_bb(SQ_D8)))) {
                    if (!pos.is_square_attacked(SQ_D8, WHITE, occ) &&
                        !pos.is_square_attacked(SQ_C8, WHITE, occ)) {
                        list.push(make_move(SQ_E8, SQ_C8, QUEEN_CASTLE));
                    }
                }
            }
        }
    }

    // 3. Pawn moves (pushes, double pushes, promotions, captures, en-passant)
    const Bitboard pawns = pos.pieces(us, PAWN);
    const Bitboard promo_rank = (us == WHITE) ? RANK_8 : RANK_1;
    const Bitboard rank3_rel  = (us == WHITE) ? (RANK_1 << 16) : (RANK_1 << 40);
    const int up = (us == WHITE) ? 8 : -8;

    Bitboard p_iter = pawns;
    while (p_iter) {
        int from = pop_lsb(p_iter);
        Bitboard pin_mask = (pinned & sq_bb(from)) ? LineBB[ksq][from] : ~0ULL;
        Bitboard valid_mask = check_target & pin_mask;

        // Single & double pushes
        int push1 = from + up;
        if (empty & sq_bb(push1)) {
            if (promo_rank & sq_bb(push1)) {
                if constexpr (Mode != MODE_QUIETS) {
                    if (valid_mask & sq_bb(push1)) {
                        add_promotions(list, from, push1, false, Mode);
                    }
                }
            } else {
                if constexpr (Mode != MODE_CAPTURES) {
                    if (valid_mask & sq_bb(push1)) {
                        list.push(make_move(from, push1, QUIET));
                    }
                    if (rank3_rel & sq_bb(push1)) {
                        int push2 = push1 + up;
                        if ((empty & sq_bb(push2)) && (valid_mask & sq_bb(push2))) {
                            list.push(make_move(from, push2, DOUBLE_PUSH));
                        }
                    }
                }
            }
        }

        // Diagonal captures (including capture promotions)
        if constexpr (Mode != MODE_QUIETS) {
            Bitboard caps = PawnAttacks[us][from] & their_pieces & valid_mask;
            while (caps) {
                int to = pop_lsb(caps);
                if (promo_rank & sq_bb(to)) {
                    add_promotions(list, from, to, true, Mode);
                } else {
                    list.push(make_move(from, to, CAPTURE));
                }
            }
        }
    }

    // En-passant captures (verified against exact post-EP occupancy for all pins & checks)
    if constexpr (Mode != MODE_QUIETS) {
        int ep_sq = pos.ep_square();
        if (ep_sq != SQ_NONE) {
            Bitboard ep_pawns = PawnAttacks[them][ep_sq] & pawns;
            while (ep_pawns) {
                int from = pop_lsb(ep_pawns);
                if (pos.is_ep_legal(from, ep_sq, us)) {
                    list.push(make_move(from, ep_sq, EP_CAPTURE));
                }
            }
        }
    }

    // Target mask filtered by Mode for non-pawn pieces
    Bitboard mode_mask = ~our_pieces & check_target;
    if constexpr (Mode == MODE_CAPTURES) {
        mode_mask &= their_pieces;
    } else if constexpr (Mode == MODE_QUIETS) {
        mode_mask &= empty;
    }

    // 4. Knights (pinned knights can NEVER move along any pin ray)
    Bitboard knights = pos.pieces(us, KNIGHT) & ~pinned;
    while (knights) {
        int from = pop_lsb(knights);
        Bitboard targets = KnightAttacks[from] & mode_mask;
        while (targets) {
            int to = pop_lsb(targets);
            int flag = (their_pieces & sq_bb(to)) ? CAPTURE : QUIET;
            list.push(make_move(from, to, flag));
        }
    }

    // 5. Bishops & Queens (diagonal) + Rooks & Queens (orthogonal)
    Bitboard bishops = pos.pieces(us, BISHOP);
    while (bishops) {
        int from = pop_lsb(bishops);
        Bitboard pin_mask = (pinned & sq_bb(from)) ? LineBB[ksq][from] : ~0ULL;
        Bitboard targets = bishop_attacks(from, occ) & mode_mask & pin_mask;
        while (targets) {
            int to = pop_lsb(targets);
            int flag = (their_pieces & sq_bb(to)) ? CAPTURE : QUIET;
            list.push(make_move(from, to, flag));
        }
    }

    Bitboard rooks = pos.pieces(us, ROOK);
    while (rooks) {
        int from = pop_lsb(rooks);
        Bitboard pin_mask = (pinned & sq_bb(from)) ? LineBB[ksq][from] : ~0ULL;
        Bitboard targets = rook_attacks(from, occ) & mode_mask & pin_mask;
        while (targets) {
            int to = pop_lsb(targets);
            int flag = (their_pieces & sq_bb(to)) ? CAPTURE : QUIET;
            list.push(make_move(from, to, flag));
        }
    }

    Bitboard queens = pos.pieces(us, QUEEN);
    while (queens) {
        int from = pop_lsb(queens);
        Bitboard pin_mask = (pinned & sq_bb(from)) ? LineBB[ksq][from] : ~0ULL;
        Bitboard targets = queen_attacks(from, occ) & mode_mask & pin_mask;
        while (targets) {
            int to = pop_lsb(targets);
            int flag = (their_pieces & sq_bb(to)) ? CAPTURE : QUIET;
            list.push(make_move(from, to, flag));
        }
    }
}

}  // namespace

void generate_legal(const Position& pos, MoveList& list) {
    generate_moves_impl<MODE_ALL>(pos, list);
}

void generate_captures(const Position& pos, MoveList& list) {
    generate_moves_impl<MODE_CAPTURES>(pos, list);
}

void generate_quiets(const Position& pos, MoveList& list) {
    generate_moves_impl<MODE_QUIETS>(pos, list);
}

bool has_legal_move(const Position& pos) {
    MoveList list;
    generate_legal(pos, list);
    return !list.empty();
}

uint64_t perft(Position& pos, int depth) {
    if (depth <= 0) return 1ULL;
    MoveList list;
    generate_legal(pos, list);
    if (depth == 1) return static_cast<uint64_t>(list.size());

    uint64_t nodes = 0;
    for (Move m : list) {
        pos.do_move(m);
        nodes += perft(pos, depth - 1);
        pos.undo_move(m);
    }
    return nodes;
}

}  // namespace arkis
