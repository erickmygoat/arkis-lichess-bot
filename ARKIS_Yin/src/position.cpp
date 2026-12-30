// ARKIS 2 - Position implementation: FEN, Zobrist/Pawn/Material hashes, Make/Unmake, SEE, Draws
#include "position.h"
#include "movegen.h"
#include <algorithm>
#include <cctype>
#include <cstring>
#include <sstream>

namespace arkis {

namespace {

struct ZobristTables {
    Key psq[12][64]{};
    Key ep_file[8]{};
    Key castling[16]{};
    Key material[12][16]{};
    Key side = 0;
    Key no_pawns = 0;
};

ZobristTables Zobrist;
int CastlingMask[64];

uint64_t splitmix64(uint64_t& state) {
    uint64_t z = (state += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

int char_to_piece(char ch) {
    static const std::string pcs = "PNBRQKpnbrqk";
    auto pos = pcs.find(ch);
    return pos == std::string::npos ? NO_PIECE : static_cast<int>(pos);
}

char piece_to_char(int pc) {
    static const char* pcs = "PNBRQKpnbrqk.";
    return (pc >= 0 && pc < 12) ? pcs[pc] : '.';
}

}  // namespace

void init_zobrist() {
    uint64_t seed = 0x10703728AB42C195ULL;
    for (int pc = 0; pc < 12; ++pc) {
        for (int sq = 0; sq < 64; ++sq) {
            Zobrist.psq[pc][sq] = splitmix64(seed);
        }
        Zobrist.material[pc][0] = 0;
        for (int cnt = 1; cnt < 16; ++cnt) {
            Zobrist.material[pc][cnt] = splitmix64(seed);
        }
    }
    for (int f = 0; f < 8; ++f) {
        Zobrist.ep_file[f] = splitmix64(seed);
    }
    Zobrist.castling[0] = 0;
    Key cr_base[4] = {
        splitmix64(seed), splitmix64(seed), splitmix64(seed), splitmix64(seed)
    };
    for (int cr = 1; cr < 16; ++cr) {
        Key k = 0;
        for (int b = 0; b < 4; ++b) {
            if (cr & (1 << b)) k ^= cr_base[b];
        }
        Zobrist.castling[cr] = k;
    }
    Zobrist.side = splitmix64(seed);
    Zobrist.no_pawns = splitmix64(seed);

    for (int sq = 0; sq < 64; ++sq) CastlingMask[sq] = 15;
    CastlingMask[SQ_A1] &= ~WQ;
    CastlingMask[SQ_E1] &= ~(WK | WQ);
    CastlingMask[SQ_H1] &= ~WK;
    CastlingMask[SQ_A8] &= ~BQ;
    CastlingMask[SQ_E8] &= ~(BK | BQ);
    CastlingMask[SQ_H8] &= ~BK;
}

uint64_t fnv1a_fen4(const std::string& fen) {
    std::istringstream iss(fen);
    std::string t0, t1, t2, t3;
    iss >> t0 >> t1 >> t2 >> t3;
    std::string four = t0 + " " + t1 + " " + t2 + " " + t3;
    uint64_t h = 14695981039346656037ULL;
    for (unsigned char ch : four) {
        h ^= static_cast<uint64_t>(ch);
        h *= 1099511628211ULL;
    }
    return h;
}

Position::Position() {
    states_.reserve(512);
    set_startpos();
}

Position::Position(const std::string& fen_str) {
    states_.reserve(512);
    set_fen(fen_str);
}

void Position::put_piece(int pc, int sq) {
    Bitboard b = sq_bb(sq);
    board_[sq] = pc;
    by_type_[type_of(pc)] |= b;
    by_color_[color_of(pc)] |= b;
    occupied_ |= b;
    piece_cnt_[pc]++;
}

void Position::remove_piece(int sq) {
    int pc = board_[sq];
    Bitboard b = sq_bb(sq);
    board_[sq] = NO_PIECE;
    by_type_[type_of(pc)] &= ~b;
    by_color_[color_of(pc)] &= ~b;
    occupied_ &= ~b;
    piece_cnt_[pc]--;
}

void Position::move_piece(int from, int to) {
    int pc = board_[from];
    Bitboard fb = sq_bb(from) | sq_bb(to);
    board_[from] = NO_PIECE;
    board_[to] = pc;
    by_type_[type_of(pc)] ^= fb;
    by_color_[color_of(pc)] ^= fb;
    occupied_ ^= fb;
}

Bitboard Position::attackers_to(int sq, Bitboard occ) const {
    return (PawnAttacks[BLACK][sq] & pieces(WHITE, PAWN))
         | (PawnAttacks[WHITE][sq] & pieces(BLACK, PAWN))
         | (KnightAttacks[sq]      & by_type_[KNIGHT])
         | (KingAttacks[sq]        & by_type_[KING])
         | (rook_attacks(sq, occ)   & (by_type_[ROOK]   | by_type_[QUEEN]))
         | (bishop_attacks(sq, occ) & (by_type_[BISHOP] | by_type_[QUEEN]));
}

bool Position::is_square_attacked(int sq, int by_color, Bitboard occ) const {
    Bitboard enemy = by_color_[by_color];
    if (KnightAttacks[sq] & enemy & by_type_[KNIGHT]) return true;
    if (PawnAttacks[by_color ^ 1][sq] & enemy & by_type_[PAWN]) return true;
    if (KingAttacks[sq] & enemy & by_type_[KING]) return true;
    if (rook_attacks(sq, occ) & enemy & (by_type_[ROOK] | by_type_[QUEEN])) return true;
    if (bishop_attacks(sq, occ) & enemy & (by_type_[BISHOP] | by_type_[QUEEN])) return true;
    return false;
}

bool Position::is_ep_legal(int from, int ep_sq, int us) const {
    int them = us ^ 1;
    int cap_sq = ep_sq ^ 8;
    Bitboard kbb = pieces(us, KING);
    if (!kbb) return false;
    int ksq = lsb(kbb);
    Bitboard occ_after = (occupied_ ^ sq_bb(from) ^ sq_bb(cap_sq)) | sq_bb(ep_sq);
    Bitboard enemy = by_color_[them];
    if (rook_attacks(ksq, occ_after) & enemy & (by_type_[ROOK] | by_type_[QUEEN])) return false;
    if (bishop_attacks(ksq, occ_after) & enemy & (by_type_[BISHOP] | by_type_[QUEEN])) return false;
    if (KnightAttacks[ksq] & enemy & by_type_[KNIGHT]) return false;
    if (PawnAttacks[us][ksq] & ((enemy & by_type_[PAWN]) & ~sq_bb(cap_sq))) return false;
    return true;
}

void Position::compute_check_info(StateInfo& st) const {
    int us = stm_;
    int them = us ^ 1;
    int us_ksq = king_sq(us);
    st.checkers = attackers_to(us_ksq, occupied_) & by_color_[them];

    for (int c = WHITE; c <= BLACK; ++c) {
        st.blockers_for_king[c] = 0;
        st.pinners[c] = 0;
        int ksq = king_sq(c);
        int opp = c ^ 1;
        Bitboard snipers = ((rook_attacks(ksq, 0) & (by_type_[ROOK] | by_type_[QUEEN]))
                          | (bishop_attacks(ksq, 0) & (by_type_[BISHOP] | by_type_[QUEEN])))
                         & by_color_[opp];
        while (snipers) {
            int s = pop_lsb(snipers);
            Bitboard b = BetweenBB[ksq][s] & occupied_;
            if (b && !more_than_one(b)) {
                st.blockers_for_king[c] |= b;
                if (b & by_color_[c]) {
                    st.pinners[c] |= sq_bb(s);
                }
            }
        }
    }

    int opp_ksq = king_sq(them);
    st.check_squares[PAWN]   = PawnAttacks[them][opp_ksq];
    st.check_squares[KNIGHT] = KnightAttacks[opp_ksq];
    st.check_squares[BISHOP] = bishop_attacks(opp_ksq, occupied_);
    st.check_squares[ROOK]   = rook_attacks(opp_ksq, occupied_);
    st.check_squares[QUEEN]  = st.check_squares[BISHOP] | st.check_squares[ROOK];
    st.check_squares[KING]   = 0;
}

void Position::compute_keys(StateInfo& st) const {
    st.key = 0;
    st.pawn_key = Zobrist.no_pawns;
    st.non_pawn_key[WHITE] = 0;
    st.non_pawn_key[BLACK] = 0;
    st.material_key = 0;

    for (int sq = 0; sq < 64; ++sq) {
        int pc = board_[sq];
        if (pc != NO_PIECE) {
            Key k = Zobrist.psq[pc][sq];
            st.key ^= k;
            if (type_of(pc) == PAWN) {
                st.pawn_key ^= k;
            } else {
                st.non_pawn_key[color_of(pc)] ^= k;
            }
        }
    }
    for (int pc = 0; pc < 12; ++pc) {
        int cnt = std::min(piece_cnt_[pc], 15);
        st.material_key ^= Zobrist.material[pc][cnt];
    }
    if (stm_ == BLACK) st.key ^= Zobrist.side;
    st.key ^= Zobrist.castling[st.castling_rights & 15];
    if (st.ep_square != SQ_NONE) {
        st.key ^= Zobrist.ep_file[file_of(st.ep_square)];
    }
}

void Position::set_fen(const std::string& fen_str) {
    for (int i = 0; i < 64; ++i) board_[i] = NO_PIECE;
    for (int i = 0; i < 6; ++i) by_type_[i] = 0;
    by_color_[WHITE] = by_color_[BLACK] = 0;
    occupied_ = 0;
    for (int i = 0; i < 12; ++i) piece_cnt_[i] = 0;
    states_.clear();
    states_.reserve(512);

    std::istringstream iss(fen_str);
    std::string board_tok, stm_tok, cr_tok, ep_tok;
    int rule50_tok = 0, fullmove_tok = 1;
    iss >> board_tok >> stm_tok >> cr_tok >> ep_tok;
    if (!(iss >> rule50_tok)) rule50_tok = 0;
    if (!(iss >> fullmove_tok)) fullmove_tok = 1;

    int rank = 7, file = 0;
    for (char ch : board_tok) {
        if (ch == '/') {
            --rank;
            file = 0;
        } else if (std::isdigit(static_cast<unsigned char>(ch))) {
            file += ch - '0';
        } else {
            int pc = char_to_piece(ch);
            if (pc != NO_PIECE && rank >= 0 && rank < 8 && file >= 0 && file < 8) {
                put_piece(pc, make_sq(file, rank));
            }
            ++file;
        }
    }

    stm_ = (stm_tok == "b" || stm_tok == "B") ? BLACK : WHITE;

    StateInfo st{};
    st.castling_rights = 0;
    if (cr_tok != "-") {
        for (char ch : cr_tok) {
            if (ch == 'K') st.castling_rights |= WK;
            else if (ch == 'Q') st.castling_rights |= WQ;
            else if (ch == 'k') st.castling_rights |= BK;
            else if (ch == 'q') st.castling_rights |= BQ;
        }
        // A right without its king and rook at home would castle with a piece that isn't there.
        auto home = [&](int c, int rook, int king) { return board_[rook] == make_piece(c, ROOK) && board_[king] == make_piece(c, KING); };
        if (!home(WHITE, SQ_H1, SQ_E1)) st.castling_rights &= ~WK;
        if (!home(WHITE, SQ_A1, SQ_E1)) st.castling_rights &= ~WQ;
        if (!home(BLACK, SQ_H8, SQ_E8)) st.castling_rights &= ~BK;
        if (!home(BLACK, SQ_A8, SQ_E8)) st.castling_rights &= ~BQ;
    }

    st.raw_ep_square = SQ_NONE;
    st.ep_square = SQ_NONE;
    if (ep_tok.size() == 2 && ep_tok[0] >= 'a' && ep_tok[0] <= 'h' && ep_tok[1] >= '1' && ep_tok[1] <= '8') {
        int parsed_ep = make_sq(ep_tok[0] - 'a', ep_tok[1] - '1');
        int expected_rank = (stm_ == WHITE) ? 5 : 2;
        // only behind a pawn that can really have just moved two squares
        if (rank_of(parsed_ep) == expected_rank && board_[parsed_ep] == NO_PIECE
            && board_[parsed_ep ^ 8] == make_piece(stm_ ^ 1, PAWN)) {
            st.raw_ep_square = parsed_ep;
            Bitboard cand = PawnAttacks[stm_ ^ 1][parsed_ep] & pieces(stm_, PAWN);
            while (cand) {
                int from = pop_lsb(cand);
                if (is_ep_legal(from, parsed_ep, stm_)) {
                    st.ep_square = parsed_ep;
                    break;
                }
            }
        }
    }

    st.rule50 = std::clamp(rule50_tok, 0, 100);
    st.plies_from_null = 0;
    game_ply_ = std::max(0, 2 * (std::max(1, fullmove_tok) - 1) + (stm_ == BLACK ? 1 : 0));

    compute_keys(st);
    if (pieces(WHITE, KING) && pieces(BLACK, KING)) compute_check_info(st);  // without a king: see problem()
    states_.push_back(st);
}

const char* Position::problem() const {
    if (piece_cnt_[make_piece(WHITE, KING)] != 1 || piece_cnt_[make_piece(BLACK, KING)] != 1) return "each side needs exactly one king";
    if (by_type_[PAWN] & (RANK_1 | RANK_8)) return "a pawn can't stand on the first or last rank";
    if (is_square_attacked(king_sq(stm_ ^ 1), stm_, occupied_)) return "the side that is not to move is in check";
    for (int c = WHITE; c <= BLACK; ++c) {
        // Move lists hold 256 moves: enough for every material a game can reach, not for a board full of queens.
        auto n = [&](int pt) { return piece_cnt_[make_piece(c, pt)]; };
        const int promoted = std::max(0, n(KNIGHT) - 2) + std::max(0, n(BISHOP) - 2) + std::max(0, n(ROOK) - 2) + std::max(0, n(QUEEN) - 1);
        const int moves = 27 * n(QUEEN) + 14 * n(ROOK) + 13 * n(BISHOP) + 8 * n(KNIGHT) + 12 * n(PAWN) + 10;
        if (n(PAWN) + promoted > 8 && moves > MAX_MOVES) return "too many pieces";
    }
    return nullptr;
}

std::string Position::fen(bool use_raw_ep) const {
    std::ostringstream oss;
    for (int r = 7; r >= 0; --r) {
        int empty = 0;
        for (int f = 0; f < 8; ++f) {
            int pc = board_[make_sq(f, r)];
            if (pc == NO_PIECE) {
                ++empty;
            } else {
                if (empty > 0) { oss << empty; empty = 0; }
                oss << piece_to_char(pc);
            }
        }
        if (empty > 0) oss << empty;
        if (r > 0) oss << '/';
    }

    oss << (stm_ == WHITE ? " w " : " b ");

    const StateInfo& st = states_.back();
    if (st.castling_rights == 0) {
        oss << '-';
    } else {
        if (st.castling_rights & WK) oss << 'K';
        if (st.castling_rights & WQ) oss << 'Q';
        if (st.castling_rights & BK) oss << 'k';
        if (st.castling_rights & BQ) oss << 'q';
    }

    int ep = use_raw_ep ? st.raw_ep_square : st.ep_square;
    oss << ' ' << (ep == SQ_NONE ? "-" : square_name(ep));
    oss << ' ' << st.rule50 << ' ' << (1 + game_ply_ / 2);
    return oss.str();
}

void Position::do_move(Move m) {
    states_.emplace_back();
    StateInfo& st = states_.back();
    const StateInfo& prev = states_[states_.size() - 2];
    st.castling_rights = prev.castling_rights;
    st.rule50 = prev.rule50 + 1;
    st.plies_from_null = prev.plies_from_null + 1;
    st.key = prev.key ^ Zobrist.side;
    st.pawn_key = prev.pawn_key;
    st.non_pawn_key[WHITE] = prev.non_pawn_key[WHITE];
    st.non_pawn_key[BLACK] = prev.non_pawn_key[BLACK];
    st.material_key = prev.material_key;
    st.last_move = m;

    if (prev.ep_square != SQ_NONE) {
        st.key ^= Zobrist.ep_file[file_of(prev.ep_square)];
    }
    st.ep_square = SQ_NONE;
    st.raw_ep_square = SQ_NONE;

    const int us = stm_;
    const int them = us ^ 1;
    const int from = from_sq(m);
    const int to = to_sq(m);
    const int flag = flag_of(m);
    const int pc = board_[from];
    const int pt = type_of(pc);

    st.moved_piece = pc;
    st.captured_piece = (flag == EP_CAPTURE) ? make_piece(them, PAWN) : board_[to];
    st.dirty.moved_color = us;
    st.dirty.king_moved = (pt == KING);

    auto hash_remove = [&](int p, int sq) {
        Key k = Zobrist.psq[p][sq];
        st.key ^= k;
        if (type_of(p) == PAWN) st.pawn_key ^= k;
        else st.non_pawn_key[color_of(p)] ^= k;
        int cnt = piece_cnt_[p];
        if (cnt > 0 && cnt < 16) {
            st.material_key ^= Zobrist.material[p][cnt] ^ Zobrist.material[p][cnt - 1];
        }
    };

    auto hash_add = [&](int p, int sq) {
        Key k = Zobrist.psq[p][sq];
        st.key ^= k;
        if (type_of(p) == PAWN) st.pawn_key ^= k;
        else st.non_pawn_key[color_of(p)] ^= k;
        int cnt = piece_cnt_[p];
        if (cnt >= 0 && cnt + 1 < 16) {
            st.material_key ^= Zobrist.material[p][cnt] ^ Zobrist.material[p][cnt + 1];
        }
    };

    auto hash_move = [&](int p, int s1, int s2) {
        Key delta = Zobrist.psq[p][s1] ^ Zobrist.psq[p][s2];
        st.key ^= delta;
        if (type_of(p) == PAWN) st.pawn_key ^= delta;
        else st.non_pawn_key[color_of(p)] ^= delta;
    };

    if (flag == KING_CASTLE || flag == QUEEN_CASTLE) {
        int rfrom = (flag == KING_CASTLE) ? (us == WHITE ? SQ_H1 : SQ_H8)
                                          : (us == WHITE ? SQ_A1 : SQ_A8);
        int rto   = (flag == KING_CASTLE) ? (us == WHITE ? SQ_F1 : SQ_F8)
                                          : (us == WHITE ? SQ_D1 : SQ_D8);
        int rpc   = make_piece(us, ROOK);

        hash_move(pc, from, to);
        hash_move(rpc, rfrom, rto);
        move_piece(from, to);
        move_piece(rfrom, rto);

        st.dirty.rem_cnt = 2;
        st.dirty.removed[0] = {pc, from};
        st.dirty.removed[1] = {rpc, rfrom};
        st.dirty.add_cnt = 2;
        st.dirty.added[0] = {pc, to};
        st.dirty.added[1] = {rpc, rto};
        st.captured_piece = NO_PIECE;
    } else {
        if (st.captured_piece != NO_PIECE) {
            int cap_sq = (flag == EP_CAPTURE) ? (to ^ 8) : to;
            hash_remove(st.captured_piece, cap_sq);
            remove_piece(cap_sq);
            st.rule50 = 0;
        }

        if (is_promotion(m)) {
            int promo_pc = make_piece(us, promo_type(m));
            hash_remove(pc, from);
            remove_piece(from);
            hash_add(promo_pc, to);
            put_piece(promo_pc, to);
            st.rule50 = 0;

            if (st.captured_piece != NO_PIECE) {
                st.dirty.rem_cnt = 2;
                st.dirty.removed[0] = {pc, from};
                st.dirty.removed[1] = {st.captured_piece, to};
            } else {
                st.dirty.rem_cnt = 1;
                st.dirty.removed[0] = {pc, from};
            }
            st.dirty.add_cnt = 1;
            st.dirty.added[0] = {promo_pc, to};
        } else {
            hash_move(pc, from, to);
            move_piece(from, to);
            if (pt == PAWN) st.rule50 = 0;

            if (st.captured_piece != NO_PIECE) {
                int cap_sq = (flag == EP_CAPTURE) ? (to ^ 8) : to;
                st.dirty.rem_cnt = 2;
                st.dirty.removed[0] = {pc, from};
                st.dirty.removed[1] = {st.captured_piece, cap_sq};
            } else {
                st.dirty.rem_cnt = 1;
                st.dirty.removed[0] = {pc, from};
            }
            st.dirty.add_cnt = 1;
            st.dirty.added[0] = {pc, to};
        }
    }

    int new_cr = st.castling_rights & CastlingMask[from] & CastlingMask[to];
    if (new_cr != st.castling_rights) {
        st.key ^= Zobrist.castling[st.castling_rights] ^ Zobrist.castling[new_cr];
        st.castling_rights = new_cr;
    }

    stm_ = them;
    ++game_ply_;

    if (flag == DOUBLE_PUSH) {
        int ep = (from + to) >> 1;
        st.raw_ep_square = ep;
        Bitboard cand = PawnAttacks[us][ep] & pieces(them, PAWN);
        while (cand) {
            int cfrom = pop_lsb(cand);
            if (is_ep_legal(cfrom, ep, them)) {
                st.ep_square = ep;
                st.key ^= Zobrist.ep_file[file_of(ep)];
                break;
            }
        }
    }

    compute_check_info(st);
}

Key Position::key_after(Move m) const {
    const StateInfo& st = states_.back();
    const int from = from_sq(m), to = to_sq(m), pc = board_[from];
    Key k = st.key ^ Zobrist.side ^ Zobrist.psq[pc][from] ^ Zobrist.psq[pc][to];
    if (board_[to] != NO_PIECE) k ^= Zobrist.psq[board_[to]][to];
    if (st.ep_square != SQ_NONE) k ^= Zobrist.ep_file[file_of(st.ep_square)];
    return k;
}

void Position::undo_move(Move m) {
    const int captured = states_.back().captured_piece;
    states_.pop_back();

    stm_ ^= 1;
    --game_ply_;

    const int us = stm_;
    const int from = from_sq(m);
    const int to = to_sq(m);
    const int flag = flag_of(m);

    if (flag == KING_CASTLE || flag == QUEEN_CASTLE) {
        int rfrom = (flag == KING_CASTLE) ? (us == WHITE ? SQ_H1 : SQ_H8)
                                          : (us == WHITE ? SQ_A1 : SQ_A8);
        int rto   = (flag == KING_CASTLE) ? (us == WHITE ? SQ_F1 : SQ_F8)
                                          : (us == WHITE ? SQ_D1 : SQ_D8);
        move_piece(rto, rfrom);
        move_piece(to, from);
    } else {
        if (is_promotion(m)) {
            remove_piece(to);
            put_piece(make_piece(us, PAWN), from);
        } else {
            move_piece(to, from);
        }

        if (captured != NO_PIECE) {
            int cap_sq = (flag == EP_CAPTURE) ? (to ^ 8) : to;
            put_piece(captured, cap_sq);
        }
    }
}

void Position::do_null_move() {
    const StateInfo prev = states_.back();
    StateInfo st{};
    st.castling_rights = prev.castling_rights;
    st.rule50 = prev.rule50 + 1;
    st.plies_from_null = 0;
    st.captured_piece = NO_PIECE;
    st.last_move = MOVE_NONE;
    st.moved_piece = NO_PIECE;
    st.key = prev.key ^ Zobrist.side;
    if (prev.ep_square != SQ_NONE) {
        st.key ^= Zobrist.ep_file[file_of(prev.ep_square)];
    }
    st.ep_square = SQ_NONE;
    st.raw_ep_square = SQ_NONE;
    st.pawn_key = prev.pawn_key;
    st.non_pawn_key[WHITE] = prev.non_pawn_key[WHITE];
    st.non_pawn_key[BLACK] = prev.non_pawn_key[BLACK];
    st.material_key = prev.material_key;

    stm_ ^= 1;
    ++game_ply_;

    compute_check_info(st);
    states_.push_back(st);
}

void Position::undo_null_move() {
    states_.pop_back();
    stm_ ^= 1;
    --game_ply_;
}

bool Position::gives_check(Move m) const {
    const StateInfo& st = states_.back();
    const int us = stm_;
    const int them = us ^ 1;
    const int from = from_sq(m);
    const int to = to_sq(m);
    const int flag = flag_of(m);
    const int pt = type_of(board_[from]);
    const int opp_ksq = king_sq(them);

    if (!is_promotion(m) && !is_castle(m) && (st.check_squares[pt] & sq_bb(to))) {
        return true;
    }

    if ((st.blockers_for_king[them] & sq_bb(from)) && !(LineBB[opp_ksq][from] & sq_bb(to))) {
        return true;
    }

    if (is_promotion(m)) {
        int ppt = promo_type(m);
        if (attacks_bb(ppt, to, occupied_ ^ sq_bb(from)) & sq_bb(opp_ksq)) return true;
        return false;
    }

    if (flag == EP_CAPTURE) {
        int cap_sq = to ^ 8;
        if (PawnAttacks[us][to] & sq_bb(opp_ksq)) return true;
        Bitboard occ_after = (occupied_ ^ sq_bb(from) ^ sq_bb(cap_sq)) | sq_bb(to);
        if (rook_attacks(opp_ksq, occ_after) & by_color_[us] & (by_type_[ROOK] | by_type_[QUEEN])) return true;
        if (bishop_attacks(opp_ksq, occ_after) & by_color_[us] & (by_type_[BISHOP] | by_type_[QUEEN])) return true;
        return false;
    }

    if (is_castle(m)) {
        int rfrom = (flag == KING_CASTLE) ? (us == WHITE ? SQ_H1 : SQ_H8)
                                          : (us == WHITE ? SQ_A1 : SQ_A8);
        int rto   = (flag == KING_CASTLE) ? (us == WHITE ? SQ_F1 : SQ_F8)
                                          : (us == WHITE ? SQ_D1 : SQ_D8);
        Bitboard occ_after = (occupied_ ^ sq_bb(from) ^ sq_bb(rfrom)) | sq_bb(to) | sq_bb(rto);
        return (rook_attacks(opp_ksq, occ_after) & sq_bb(rto)) != 0;
    }

    return false;
}

bool Position::see_ge(Move m, int threshold) const {
    const int flag = flag_of(m);
    if (flag == KING_CASTLE || flag == QUEEN_CASTLE) {
        return 0 >= threshold;
    }

    const int from = from_sq(m);
    const int to = to_sq(m);

    int gain = 0;
    if (flag == EP_CAPTURE) {
        gain = SEE_VALUE[PAWN];
    } else if (board_[to] != NO_PIECE) {
        gain = SEE_VALUE[type_of(board_[to])];
    }

    int next_victim = type_of(board_[from]);
    if (is_promotion(m)) {
        int ppt = promo_type(m);
        gain += SEE_VALUE[ppt] - SEE_VALUE[PAWN];
        next_victim = ppt;
    }

    int score = gain - threshold;
    if (score < 0) return false;
    if (score - SEE_VALUE[next_victim] >= 0) return true;

    Bitboard occ = occupied_ ^ sq_bb(from);
    if (flag == EP_CAPTURE) occ ^= sq_bb(to ^ 8);
    occ &= ~sq_bb(to);

    const Bitboard diag_sliders = by_type_[BISHOP] | by_type_[QUEEN];
    const Bitboard orth_sliders = by_type_[ROOK]   | by_type_[QUEEN];
    Bitboard attackers = attackers_to(to, occ) & occ;

    int stm = stm_ ^ 1;
    bool us_turn = false;
    int victim_val = SEE_VALUE[next_victim];

    while (true) {
        Bitboard stm_att = attackers & by_color_[stm];
        if (!stm_att) {
            return !us_turn;
        }

        int pt = PAWN;
        Bitboard bb = 0;
        for (; pt <= KING; ++pt) {
            bb = stm_att & by_type_[pt];
            if (bb) break;
        }

        if (pt == KING) {
            if (attackers & by_color_[stm ^ 1]) {
                return !us_turn;
            }
            return us_turn;
        }

        int att_sq = lsb(bb);
        occ ^= sq_bb(att_sq);

        if (pt == PAWN || pt == BISHOP || pt == QUEEN) {
            attackers |= bishop_attacks(to, occ) & diag_sliders;
        }
        if (pt == ROOK || pt == QUEEN) {
            attackers |= rook_attacks(to, occ) & orth_sliders;
        }
        attackers &= occ;

        int next_val = SEE_VALUE[pt];
        if (!us_turn) {
            score -= victim_val;
            if (score + next_val < 0) return false;
        } else {
            score += victim_val;
            if (score - next_val >= 0) return true;
        }

        victim_val = next_val;
        stm ^= 1;
        us_turn = !us_turn;
    }
}

bool Position::is_insufficient_material() const {
    if (by_type_[PAWN] | by_type_[ROOK] | by_type_[QUEEN]) return false;
    int total = popcount(occupied_);
    if (total <= 3) return true;
    if (total == 4 && by_type_[KNIGHT] == 0) {
        Bitboard wb = pieces(WHITE, BISHOP);
        Bitboard bb = pieces(BLACK, BISHOP);
        if (popcount(wb) == 1 && popcount(bb) == 1) {
            bool w_light = (wb & LIGHT_SQUARES) != 0;
            bool b_light = (bb & LIGHT_SQUARES) != 0;
            if (w_light == b_light) return true;
        }
    }
    return false;
}

bool Position::is_repetition(int ply) const {
    const StateInfo& cur = states_.back();
    int max_back = std::min(cur.rule50, cur.plies_from_null);
    if (max_back < 4) return false;

    int cur_idx = static_cast<int>(states_.size()) - 1;
    int cnt = 0;
    for (int dist = 4; dist <= max_back && dist <= cur_idx; dist += 2) {
        if (states_[cur_idx - dist].key == cur.key) {
            if (dist < ply) return true;  // 2-fold repetition inside search tree
            if (++cnt >= 2) return true;  // 3-fold repetition across game history
        }
    }
    return false;
}

bool Position::is_draw(int ply) const {
    const StateInfo& st = states_.back();
    if (st.rule50 >= 100) {
        if (!in_check()) return true;
        if (has_legal_move(*this)) return true;
        return false;
    }
    if (is_insufficient_material()) return true;
    if (is_repetition(ply)) return true;
    return false;
}

int Position::game_phase() const {
    int phase = popcount(by_type_[KNIGHT]) + popcount(by_type_[BISHOP])
              + 2 * popcount(by_type_[ROOK]) + 4 * popcount(by_type_[QUEEN]);
    return std::clamp(phase, 0, 24);
}

int Position::non_pawn_material(int c) const {
    return 320 * popcount(pieces(c, KNIGHT))
         + 330 * popcount(pieces(c, BISHOP))
         + 500 * popcount(pieces(c, ROOK))
         + 950 * popcount(pieces(c, QUEEN));
}

Bitboard Position::attacks_by_color(int c) const {
    Bitboard att = pawn_attacks_bb(c, pieces(c, PAWN));
    Bitboard kn = pieces(c, KNIGHT);
    while (kn) att |= KnightAttacks[pop_lsb(kn)];
    Bitboard bi = pieces(c, BISHOP);
    while (bi) att |= bishop_attacks(pop_lsb(bi), occupied_);
    Bitboard ro = pieces(c, ROOK);
    while (ro) att |= rook_attacks(pop_lsb(ro), occupied_);
    Bitboard qu = pieces(c, QUEEN);
    while (qu) att |= queen_attacks(pop_lsb(qu), occupied_);
    Bitboard ki = pieces(c, KING);
    if (ki) att |= KingAttacks[lsb(ki)];
    return att;
}

Bitboard Position::threatened_pieces(int victim_color) const {
    int att_color = victim_color ^ 1;
    Bitboard pawn_att = pawn_attacks_bb(att_color, pieces(att_color, PAWN));

    Bitboard minor_att = 0;
    Bitboard kn = pieces(att_color, KNIGHT);
    while (kn) minor_att |= KnightAttacks[pop_lsb(kn)];
    Bitboard bi = pieces(att_color, BISHOP);
    while (bi) minor_att |= bishop_attacks(pop_lsb(bi), occupied_);

    Bitboard rook_att = 0;
    Bitboard ro = pieces(att_color, ROOK);
    while (ro) rook_att |= rook_attacks(pop_lsb(ro), occupied_);

    Bitboard all_att = attacks_by_color(att_color);
    Bitboard def_att = attacks_by_color(victim_color);

    Bitboard victims = by_color_[victim_color] & ~by_type_[KING];
    Bitboard threatened = 0;

    // Non-pawns attacked by enemy pawns
    threatened |= victims & ~by_type_[PAWN] & pawn_att;
    // Rooks and Queens attacked by enemy minors
    threatened |= victims & (by_type_[ROOK] | by_type_[QUEEN]) & minor_att;
    // Queens attacked by enemy rooks
    threatened |= victims & by_type_[QUEEN] & rook_att;
    // Hanging (undefended) pieces attacked by anything
    threatened |= victims & all_att & ~def_att;

    return threatened;
}

Position::AttackInfo Position::attack_info() const {
    AttackInfo out;
    Bitboard pawn[2], minor[2], rook[2], all[2];
    for (int c = WHITE; c <= BLACK; ++c) {
        const int eksq = king_sq(c ^ 1);
        const Bitboard zone = KingAttacks[eksq] | sq_bb(eksq);
        int pressure = 0;
        pawn[c] = pawn_attacks_bb(c, pieces(c, PAWN));
        minor[c] = rook[c] = 0;
        Bitboard queen = 0;
        for (Bitboard b = pieces(c, KNIGHT); b;) {
            const Bitboard a = KnightAttacks[pop_lsb(b)];
            minor[c] |= a;
            pressure += 2 * popcount(a & zone);
        }
        for (Bitboard b = pieces(c, BISHOP); b;) {
            const Bitboard a = bishop_attacks(pop_lsb(b), occupied_);
            minor[c] |= a;
            pressure += 2 * popcount(a & zone);
        }
        for (Bitboard b = pieces(c, ROOK); b;) {
            const Bitboard a = rook_attacks(pop_lsb(b), occupied_);
            rook[c] |= a;
            pressure += 3 * popcount(a & zone);
        }
        for (Bitboard b = pieces(c, QUEEN); b;) {
            const Bitboard a = queen_attacks(pop_lsb(b), occupied_);
            queen |= a;
            pressure += 5 * popcount(a & zone);
        }
        all[c] = pawn[c] | minor[c] | rook[c] | queen | KingAttacks[king_sq(c)];
        out.king_pressure[c] = pressure;
    }
    for (int v = WHITE; v <= BLACK; ++v) {
        const int a = v ^ 1;
        const Bitboard victims = by_color_[v] & ~by_type_[KING];
        out.threatened[v] = (victims & ~by_type_[PAWN] & pawn[a])
                          | (victims & (by_type_[ROOK] | by_type_[QUEEN]) & minor[a])
                          | (victims & by_type_[QUEEN] & rook[a])
                          | (victims & all[a] & ~all[v]);
    }
    return out;
}

int Position::threat_count(int attacker_color) const {
    return popcount(threatened_pieces(attacker_color ^ 1));
}

Move Position::parse_uci_move(const std::string& uci) const {
    if (uci.size() < 4) return MOVE_NONE;
    MoveList legal;
    generate_legal(*this, legal);
    for (Move m : legal) {
        if (move_to_uci(m) == uci) return m;
    }
    return MOVE_NONE;
}

}  // namespace arkis
