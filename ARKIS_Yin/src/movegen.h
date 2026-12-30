// ARKIS 2 - Perft-exact legal move generation
#pragma once
#include "types.h"
#include "position.h"

namespace arkis {

struct MoveList {
    Move moves[MAX_MOVES];
    int count = 0;

    void clear() { count = 0; }
    void push(Move m) { moves[count++] = m; }
    int size() const { return count; }
    bool empty() const { return count == 0; }
    Move operator[](int i) const { return moves[i]; }
    Move& operator[](int i) { return moves[i]; }
    Move* begin() { return moves; }
    Move* end() { return moves + count; }
    const Move* begin() const { return moves; }
    const Move* end() const { return moves + count; }
};

// Generates all strictly legal moves in the position.
void generate_legal(const Position& pos, MoveList& list);

// Generates strictly legal captures and all promotions (for quiescence & staged search).
void generate_captures(const Position& pos, MoveList& list);

// Generates strictly legal quiet non-promotion moves (for staged search when not in check).
void generate_quiets(const Position& pos, MoveList& list);

// Fast check if a position has at least one legal move.
bool has_legal_move(const Position& pos);

// Recursive bulk-counted Perft for exact move-generator verification.
uint64_t perft(Position& pos, int depth);

}  // namespace arkis
