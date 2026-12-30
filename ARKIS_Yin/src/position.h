// ARKIS 2 - Chess board position, incremental Zobrist/Pawn/Material hashes, SEE, and repetition/draw rules
#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include "types.h"
#include "bitboard.h"

namespace arkis {

enum Square : int {
    SQ_A1 = 0,  SQ_B1, SQ_C1, SQ_D1, SQ_E1, SQ_F1, SQ_G1, SQ_H1,
    SQ_A2 = 8,  SQ_B2, SQ_C2, SQ_D2, SQ_E2, SQ_F2, SQ_G2, SQ_H2,
    SQ_A3 = 16, SQ_B3, SQ_C3, SQ_D3, SQ_E3, SQ_F3, SQ_G3, SQ_H3,
    SQ_A4 = 24, SQ_B4, SQ_C4, SQ_D4, SQ_E4, SQ_F4, SQ_G4, SQ_H4,
    SQ_A5 = 32, SQ_B5, SQ_C5, SQ_D5, SQ_E5, SQ_F5, SQ_G5, SQ_H5,
    SQ_A6 = 40, SQ_B6, SQ_C6, SQ_D6, SQ_E6, SQ_F6, SQ_G6, SQ_H6,
    SQ_A7 = 48, SQ_B7, SQ_C7, SQ_D7, SQ_E7, SQ_F7, SQ_G7, SQ_H7,
    SQ_A8 = 56, SQ_B8, SQ_C8, SQ_D8, SQ_E8, SQ_F8, SQ_G8, SQ_H8
};

inline constexpr const char* STARTPOS_FEN = "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1";

inline constexpr int SEE_VALUE[7] = {100, 320, 330, 500, 950, 20000, 0};

struct DirtyPiece {
    struct Feat {
        int pc = NO_PIECE;
        int sq = SQ_NONE;
    };
    int rem_cnt = 0;
    int add_cnt = 0;
    Feat removed[2]{};
    Feat added[2]{};
    bool king_moved = false;
    int moved_color = WHITE;
};

struct StateInfo {
    int castling_rights = 0;
    int ep_square = SQ_NONE;
    int raw_ep_square = SQ_NONE;
    int rule50 = 0;
    int plies_from_null = 0;
    int captured_piece = NO_PIECE;
    Move last_move = MOVE_NONE;
    int moved_piece = NO_PIECE;

    Key key = 0;
    Key pawn_key = 0;
    Key non_pawn_key[2] = {0, 0};
    Key material_key = 0;

    Bitboard checkers = 0;
    Bitboard blockers_for_king[2] = {0, 0};
    Bitboard pinners[2] = {0, 0};
    Bitboard check_squares[6] = {0, 0, 0, 0, 0, 0};

    DirtyPiece dirty{};
};

void init_zobrist();
uint64_t fnv1a_fen4(const std::string& fen);

class Position {
public:
    Position();
    explicit Position(const std::string& fen_str);

    void set_startpos() { set_fen(STARTPOS_FEN); }
    void set_fen(const std::string& fen_str);
    const char* problem() const;     // why this position can't be played or searched, nullptr if it can
    std::string fen(bool use_raw_ep = false) const;

    void do_move(Move m);
    void undo_move(Move m);
    Key key_after(Move m) const;     // the key after an ordinary move: a hint for prefetching, not exact for castling etc.
    void do_null_move();
    void undo_null_move();

    int side_to_move() const { return stm_; }
    int piece_on(int sq) const { return board_[sq]; }
    Bitboard pieces() const { return occupied_; }
    Bitboard pieces_by_color(int c) const { return by_color_[c]; }
    Bitboard pieces_by_type(int pt) const { return by_type_[pt]; }
    Bitboard pieces(int c, int pt) const { return by_color_[c] & by_type_[pt]; }
    int piece_count(int pc) const { return piece_cnt_[pc]; }
    int king_sq(int c) const { return lsb(by_color_[c] & by_type_[KING]); }

    const StateInfo& state() const { return states_.back(); }
    const StateInfo& state_at(int idx) const { return states_[idx]; }
    int state_index() const { return static_cast<int>(states_.size()) - 1; }
    int game_ply() const { return game_ply_; }

    bool in_check() const { return states_.back().checkers != 0; }
    Bitboard checkers() const { return states_.back().checkers; }
    Bitboard blockers_for_king(int c) const { return states_.back().blockers_for_king[c]; }

    Key key() const { return states_.back().key; }
    Key pawn_key() const { return states_.back().pawn_key; }
    Key non_pawn_key(int c) const { return states_.back().non_pawn_key[c]; }
    Key non_pawn_material_key() const {
        Key w = states_.back().non_pawn_key[WHITE];
        Key b = states_.back().non_pawn_key[BLACK];
        return w ^ ((b << 1) | (b >> 63));
    }
    Key material_key() const { return states_.back().material_key; }

    int castling_rights() const { return states_.back().castling_rights; }
    int ep_square() const { return states_.back().ep_square; }
    int raw_ep_square() const { return states_.back().raw_ep_square; }
    int rule50() const { return states_.back().rule50; }

    Bitboard attackers_to(int sq, Bitboard occ) const;
    bool is_square_attacked(int sq, int by_color, Bitboard occ) const;
    bool is_ep_legal(int from, int ep_sq, int us) const;

    bool gives_check(Move m) const;
    bool see_ge(Move m, int threshold = 0) const;

    bool is_insufficient_material() const;
    bool is_repetition(int ply) const;
    bool is_draw(int ply) const;

    int game_phase() const;
    int non_pawn_material(int c) const;
    Bitboard attacks_by_color(int c) const;
    Bitboard threatened_pieces(int victim_color) const;
    int threat_count(int attacker_color) const;

    // Everything evaluation needs from attack maps, computed once: threatened[c] equals
    // threatened_pieces(c); king_pressure[c] = weighted attacks by c on the enemy king's zone.
    struct AttackInfo {
        Bitboard threatened[2] = {0, 0};
        int king_pressure[2] = {0, 0};
    };
    AttackInfo attack_info() const;

    Move parse_uci_move(const std::string& uci) const;

private:
    void put_piece(int pc, int sq);
    void remove_piece(int sq);
    void move_piece(int from, int to);
    void compute_check_info(StateInfo& st) const;
    void compute_keys(StateInfo& st) const;

    int board_[64]{};
    Bitboard by_type_[6]{};
    Bitboard by_color_[2]{};
    Bitboard occupied_ = 0;
    int piece_cnt_[12]{};
    int stm_ = WHITE;
    int game_ply_ = 0;
    std::vector<StateInfo> states_;
};

}  // namespace arkis
