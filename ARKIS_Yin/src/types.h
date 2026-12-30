// ARKIS 2 - core types
#pragma once
#include <cstdint>
#include <string>

namespace arkis {

using Bitboard = uint64_t;
using Key = uint64_t;
using Move = uint16_t;

constexpr int MAX_PLY = 128;
constexpr int MAX_MOVES = 256;

enum Color : int { WHITE = 0, BLACK = 1 };
enum PieceType : int { PAWN = 0, KNIGHT, BISHOP, ROOK, QUEEN, KING, NO_PIECE_TYPE };

constexpr int NO_PIECE = 12;
constexpr int SQ_NONE = 64;

constexpr int make_piece(int c, int pt) { return c * 6 + pt; }
constexpr int color_of(int pc) { return pc / 6; }
constexpr int type_of(int pc) { return pc % 6; }
constexpr int file_of(int s) { return s & 7; }
constexpr int rank_of(int s) { return s >> 3; }
constexpr int make_sq(int f, int r) { return r * 8 + f; }
constexpr int relative_rank(int c, int s) { return c == WHITE ? rank_of(s) : 7 - rank_of(s); }

enum CastlingRight : int { WK = 1, WQ = 2, BK = 4, BQ = 8 };

// 16-bit move: from(6) | to(6) | flag(4)
enum MoveFlag : int {
    QUIET = 0, DOUBLE_PUSH = 1, KING_CASTLE = 2, QUEEN_CASTLE = 3,
    CAPTURE = 4, EP_CAPTURE = 5,
    PROMO_N = 8, PROMO_B = 9, PROMO_R = 10, PROMO_Q = 11,
    PROMO_CAP_N = 12, PROMO_CAP_B = 13, PROMO_CAP_R = 14, PROMO_CAP_Q = 15
};

constexpr Move MOVE_NONE = 0;
constexpr Move make_move(int from, int to, int flag) { return Move(from | (to << 6) | (flag << 12)); }
constexpr int from_sq(Move m) { return m & 63; }
constexpr int to_sq(Move m) { return (m >> 6) & 63; }
constexpr int flag_of(Move m) { return m >> 12; }
constexpr bool is_capture(Move m) { return (flag_of(m) & 4) != 0; }
constexpr bool is_promotion(Move m) { return (flag_of(m) & 8) != 0; }
constexpr int promo_type(Move m) { return (flag_of(m) & 3) + KNIGHT; }
constexpr bool is_castle(Move m) { return flag_of(m) == KING_CASTLE || flag_of(m) == QUEEN_CASTLE; }
constexpr bool is_quiet(Move m) { return !is_capture(m) && !is_promotion(m); }

constexpr int VALUE_DRAW = 0;
constexpr int VALUE_MATE = 32000;
constexpr int VALUE_INF = 32001;
constexpr int VALUE_NONE = 32002;
constexpr int VALUE_MATE_IN_MAX = VALUE_MATE - MAX_PLY;

inline std::string square_name(int s) {
    std::string r;
    r += char('a' + file_of(s));
    r += char('1' + rank_of(s));
    return r;
}

inline std::string move_to_uci(Move m) {
    if (m == MOVE_NONE) return "0000";
    std::string r = square_name(from_sq(m)) + square_name(to_sq(m));
    if (is_promotion(m)) r += "nbrq"[promo_type(m) - KNIGHT];
    return r;
}

}  // namespace arkis
