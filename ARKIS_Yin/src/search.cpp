// ARKIS 2 - Lazy SMP principal-variation alpha-beta search
#include "search.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <sstream>
#include "shm_bus.h"
#include "params.h"

namespace arkis {

namespace {

using namespace tune;

constexpr Move MOVE_NULL = 65;  // from == to == b1: never a real move
constexpr int CONT_SIZE = 12 * 64 * 12 * 64;

inline int cont_index(int prev_pc, int prev_to, int pc, int to) {
    return ((prev_pc * 64 + prev_to) * 12 + pc) * 64 + to;
}

inline void gravity(int16_t& e, int bonus, int max) {
    int v = e + bonus - e * std::abs(bonus) / max;
    e = static_cast<int16_t>(std::clamp(v, -max, max));
}

// Captured piece type, or KING as the "no victim" slot for quiet promotions.
inline int victim_type(const Position& pos, Move m) {
    if (flag_of(m) == EP_CAPTURE) return PAWN;
    if (!is_capture(m)) return KING;
    return type_of(pos.piece_on(to_sq(m)));
}

inline int victim_value(int vt) { return vt == KING ? 0 : SEE_VALUE[vt]; }

SharedMemoryBus& trm_bus() {
    static SharedMemoryBus bus;  // opened on first use only, when UseTRMBus is on
    return bus;
}

// How much of a lead is real, in 64ths: 0 for endings that are drawn however much material is left.
int lead_scale(const Position& pos, int leader) {
    const int other = leader ^ 1;
    const int mine = pos.non_pawn_material(leader), theirs = pos.non_pawn_material(other);
    const Bitboard pawns = pos.pieces(leader, PAWN), bishops = pos.pieces(leader, BISHOP);
    if (!pawns) {
        if (mine <= SEE_VALUE[BISHOP]) return 0;                                       // one minor piece can't mate
        if (mine == 2 * SEE_VALUE[KNIGHT] && !theirs) return pos.pieces(other, PAWN) ? 16 : 0;    // nor can two knights
        // A lone queen beats two minor pieces in most cases, unless both are knights.
        if (mine == SEE_VALUE[QUEEN] && theirs > SEE_VALUE[BISHOP] && !pos.pieces(other, ROOK) && pos.pieces(other, BISHOP)) return 64;
        if (mine - theirs <= SEE_VALUE[BISHOP]) return theirs <= SEE_VALUE[BISHOP] ? 8 : 16;      // R v B, R+B v R ...
        return 64;
    }
    if (!theirs && mine == SEE_VALUE[BISHOP] * popcount(bishops) && (!(pawns & ~FILE_A) || !(pawns & ~FILE_H))) {
        // Rook pawns, and no bishop that covers their queening square: a king in that corner can't be driven out.
        const int corner = make_sq(file_of(lsb(pawns)), leader == WHITE ? 7 : 0);
        const Bitboard same = (LIGHT_SQUARES & sq_bb(corner)) ? LIGHT_SQUARES : DARK_SQUARES;
        const int k = pos.king_sq(other);
        if (!(bishops & same) && ((KingAttacks[corner] | sq_bb(corner)) & sq_bb(k))) return 0;
    }
    const Bitboard b = pos.pieces_by_type(BISHOP);
    if (mine == theirs && popcount(bishops) == 1 && popcount(b) == 2 && (b & LIGHT_SQUARES) && (b & DARK_SQUARES)) {
        // Bishops of opposite colours: the defender owns one colour, so an extra pawn or two is often not enough.
        const int extra = popcount(pawns) - popcount(pos.pieces(other, PAWN));
        if (mine == SEE_VALUE[BISHOP]) return extra <= 1 ? 22 : extra == 2 ? 40 : 56;
        if (!pos.pieces_by_type(QUEEN)) return 54;
    }
    return 64;
}

}  // namespace

int Worker::root_bonus(Move m) const {
    if (!brain_ready_) return 0;
    for (const RootMove& rm : root_moves) if (rm.move == m) return rm.bonus;
    return 0;
}

// Pick up the TRM's latest view of the root position. Never waits. The two think side by side: each
// finished depth goes to the TRM as new evidence, and whatever it concluded by the next one is used.
void Worker::poll_brain() {
    if (!brain_wanted_) return;
    TRMPriors pri;
    if (!trm_bus().try_read_priors(root_key_, root_key_raw_, brain_seen_, pri)) return;
    brain_seen_ = pri.seq;
    bool steers = brain_ready_;         // a brain that only watches (all bonuses 0) leaves the search exactly as it is
    for (RootMove& rm : root_moves) {
        const int bonus = pri.move_bonus_cp[from_sq(rm.move) * 64 + to_sq(rm.move)];
        // scores carried over from the last depth contain the old bonus
        if (rm.score != -VALUE_INF && std::abs(rm.score) < VALUE_MATE_IN_MAX) rm.score += bonus - (brain_ready_ ? rm.bonus : 0);
        rm.bonus = bonus;
        steers |= bonus != 0;
    }
    engine_.trm_complexity = pri.complexity_mult;
    engine_.trm_loops = pri.loops;
    engine_.trm_certainty = pri.certainty;
    engine_.trm_win_prob = pri.trm_win_prob;
    brain_ready_ = steers;
}

// Show the TRM the root position (depth 0) or what the search says about it so far.
void Worker::show_brain(const std::string& pv, int score, int depth) {
    const StateInfo& st = pos_.state();
    uint8_t last[6] = {0, 0, 0, 0, 0, 0};
    if (st.last_move != MOVE_NONE) {
        const int from = from_sq(st.last_move), to = to_sq(st.last_move);
        const bool ep = flag_of(st.last_move) == EP_CAPTURE;
        last[0] = 1;
        last[1] = static_cast<uint8_t>(from);
        last[2] = static_cast<uint8_t>(to);
        last[3] = static_cast<uint8_t>(1 + type_of(st.moved_piece));
        last[4] = static_cast<uint8_t>(st.captured_piece == NO_PIECE ? 0 : 1 + type_of(st.captured_piece));
        last[5] = static_cast<uint8_t>(ep ? (from & 56) | (to & 7) : to);
    }
    trm_bus().publish_engine_state(pos_.fen(), last, pv, score, depth, engine_.total_nodes());
}

// ARKIS's scores are smaller than Stockfish's for the same positions. In percent, by tools/score_scale.py: measure every new net.
constexpr int FAMILIAR = 120;

std::string score_to_uci(int score, int percent) {
    if (score >= VALUE_MATE_IN_MAX) return "mate " + std::to_string((VALUE_MATE - score + 1) / 2);
    if (score <= -VALUE_MATE_IN_MAX) return "mate " + std::to_string(-(VALUE_MATE + score) / 2);
    return "cp " + std::to_string(score * percent / 100);
}

// ---------------------------------------------------------------------------------------------
// Worker
// ---------------------------------------------------------------------------------------------

Worker::Worker(Engine& engine, int id)
    : engine_(engine), id_(id), eval_(std::make_unique<nnue::EvalState>()),
      cont_hist_(std::make_unique<int16_t[]>(CONT_SIZE)) {
    if (id_ > 0) thread_ = std::thread(&Worker::idle_loop, this);
}

Worker::~Worker() {
    if (thread_.joinable()) {
        {
            std::lock_guard<std::mutex> lk(thread_mu_);
            thread_exit_ = true;
        }
        thread_cv_.notify_one();
        thread_.join();
    }
}

void Worker::idle_loop() {
    std::unique_lock<std::mutex> lk(thread_mu_);
    while (true) {
        thread_cv_.wait(lk, [this] { return thread_busy_ || thread_exit_; });
        if (thread_exit_) return;
        Position root_copy = std::move(pending_root_);
        std::vector<RootMove> rms_copy = std::move(pending_rms_);
        lk.unlock();

        try {
            run_search(root_copy, rms_copy);
        } catch (...) {
            engine_.stop_flag.store(true, std::memory_order_release);
        }

        lk.lock();
        thread_busy_ = false;
        lk.unlock();
        thread_cv_.notify_all();
        lk.lock();
    }
}

void Worker::start_worker(const Position& root, const std::vector<RootMove>& rms) {
    {
        std::lock_guard<std::mutex> lk(thread_mu_);
        pending_root_ = root;
        pending_rms_ = rms;
        thread_busy_ = true;
    }
    thread_cv_.notify_one();
}

void Worker::wait_worker() {
    std::unique_lock<std::mutex> lk(thread_mu_);
    thread_cv_.wait(lk, [this] { return !thread_busy_; });
}

void Worker::clear_history() {
    std::memset(butterfly_, 0, sizeof(butterfly_));
    std::memset(capture_hist_, 0, sizeof(capture_hist_));
    std::fill(cont_hist_.get(), cont_hist_.get() + CONT_SIZE, int16_t(0));
    std::memset(counter_moves_, 0, sizeof(counter_moves_));
    std::memset(corr_pawn_, 0, sizeof(corr_pawn_));
    std::memset(corr_nonpawn_, 0, sizeof(corr_nonpawn_));
    eval_->reset();
}

void Worker::run_search(const Position& root, const std::vector<RootMove>& rms) {
    pos_ = root;
    root_moves = rms;
    nodes.store(0, std::memory_order_relaxed);
    completed_depth = 0;
    seldepth = 0;
    root_stm_ = pos_.side_to_move();
    think_factor_ = 1.0;
    unsettled_ = false;
    const PersonalityConfig& pers = engine_.options.personality;
    style_ = pers.play_mode == PlayMode::Analysis
           ? nnue::Style{}  // analysis reports the net's own judgement
           : nnue::Style{pers.sharpness, pers.initiative_weight, pers.sacrifice_contempt};
    nmp_disabled_[0] = nmp_disabled_[1] = false;
    last_best = root_moves.front();
    iterative_deepening();
}

int Worker::draw_score() const {
    const PersonalityConfig& p = engine_.options.personality;
    if (p.play_mode == PlayMode::Analysis) return VALUE_DRAW;
    return contempt_draw_score(pos_.side_to_move(), root_stm_, p.contempt, p.sharpness, pos_.game_phase());
}

// A lead fades as the 50-move rule comes near. Not part of the stored evaluation, which other move counts reuse.
inline int faded(int raw, int rule50) { return rule50 > 60 ? raw * (120 - rule50) / 60 : raw; }

int Worker::corrected_eval(int raw) const {
    raw = faded(raw, pos_.rule50());
    const int stm = pos_.side_to_move();
    const int pawn = corr_pawn_[stm][pos_.pawn_key() % CORR_SIZE];
    const int npw = corr_nonpawn_[stm][WHITE][pos_.non_pawn_key(WHITE) % CORR_SIZE];
    const int npb = corr_nonpawn_[stm][BLACK][pos_.non_pawn_key(BLACK) % CORR_SIZE];
    const int corr = (CorrPawn * pawn + CorrNonPawn * (npw + npb)) / (256 * CORR_GRAIN);
    const int v = raw + corr;
    return std::clamp(v * lead_scale(pos_, v > 0 ? stm : stm ^ 1) / 64, -VALUE_MATE_IN_MAX + 1, VALUE_MATE_IN_MAX - 1);
}

void Worker::update_correction(int raw_eval, int best, int depth) {
    raw_eval = faded(raw_eval, pos_.rule50());
    const int stm = pos_.side_to_move();
    if (lead_scale(pos_, raw_eval > 0 ? stm : stm ^ 1) != 64) return;  // the gap is the scaling, not the net's error
    const int target = std::clamp(best - raw_eval, -CORR_MAX / CORR_GRAIN, CORR_MAX / CORR_GRAIN) * CORR_GRAIN;
    const int w = std::min(depth + 1, 16);
    auto blend = [&](int& e) { e = std::clamp((e * (256 - w) + target * w) / 256, -CORR_MAX, CORR_MAX); };
    blend(corr_pawn_[stm][pos_.pawn_key() % CORR_SIZE]);
    blend(corr_nonpawn_[stm][WHITE][pos_.non_pawn_key(WHITE) % CORR_SIZE]);
    blend(corr_nonpawn_[stm][BLACK][pos_.non_pawn_key(BLACK) % CORR_SIZE]);
}

int Worker::quiet_history(Move m, int piece, Stack* ss) const {
    const int to = to_sq(m);
    int h = butterfly_[pos_.side_to_move()][from_sq(m)][to];
    for (int k : {1, 2}) {
        const Stack* p = ss - k;
        if (p->piece != NO_PIECE) h += cont_hist_[cont_index(p->piece, to_sq(p->move), piece, to)];
    }
    return h;
}

void Worker::update_continuation(Stack* ss, int piece, int to, int bonus) {
    for (int k : {1, 2}) {
        const Stack* p = ss - k;
        if (p->piece != NO_PIECE) gravity(cont_hist_[cont_index(p->piece, to_sq(p->move), piece, to)], bonus, HIST_MAX);
    }
}

void Worker::update_quiet_stats(Stack* ss, Move best, int bonus, const Move* quiets, int nq) {
    if (ss->killers[0] != best) {
        ss->killers[1] = ss->killers[0];
        ss->killers[0] = best;
    }
    const Stack* prev = ss - 1;
    if (prev->piece != NO_PIECE) counter_moves_[prev->piece][to_sq(prev->move)] = best;

    const int stm = pos_.side_to_move();
    gravity(butterfly_[stm][from_sq(best)][to_sq(best)], bonus, HIST_MAX);
    update_continuation(ss, pos_.piece_on(from_sq(best)), to_sq(best), bonus);
    for (int i = 0; i < nq; ++i) {
        gravity(butterfly_[stm][from_sq(quiets[i])][to_sq(quiets[i])], -bonus, HIST_MAX);
        update_continuation(ss, pos_.piece_on(from_sq(quiets[i])), to_sq(quiets[i]), -bonus);
    }
}

void Worker::update_capture_stats(Move best, int bonus, const Move* caps, int nc) {
    if (best != MOVE_NONE && !is_quiet(best))
        gravity(capture_hist_[pos_.piece_on(from_sq(best))][to_sq(best)][victim_type(pos_, best)], bonus, HIST_MAX);
    for (int i = 0; i < nc; ++i)
        gravity(capture_hist_[pos_.piece_on(from_sq(caps[i]))][to_sq(caps[i])][victim_type(pos_, caps[i])], -bonus, HIST_MAX);
}

// Move ordering: TT move > good captures > killers / counter move > quiets by history > bad captures.
void Worker::score_moves(MoveList& ml, int* scores, Move tt_move, Stack* ss, bool captures_only) {
    const Stack* prev = ss - 1;
    const Move counter = prev->piece != NO_PIECE ? counter_moves_[prev->piece][to_sq(prev->move)] : MOVE_NONE;
    for (int i = 0; i < ml.size(); ++i) {
        const Move m = ml[i];
        const int piece = pos_.piece_on(from_sq(m));
        if (m == tt_move) {
            scores[i] = 1 << 30;
        } else if (!is_quiet(m)) {
            const int vt = victim_type(pos_, m);
            int s = 16 * victim_value(vt) + capture_hist_[piece][to_sq(m)][vt] / 16;
            if (is_promotion(m)) s += 16 * (SEE_VALUE[promo_type(m)] - SEE_VALUE[PAWN]);
            if (captures_only) scores[i] = s;
            else scores[i] = pos_.see_ge(m, 0) ? (1 << 27) + s : -(1 << 27) + s;
        } else if (m == ss->killers[0]) {
            scores[i] = (1 << 26) + 2;
        } else if (m == ss->killers[1]) {
            scores[i] = (1 << 26) + 1;
        } else if (m == counter) {
            scores[i] = 1 << 26;
        } else {
            scores[i] = quiet_history(m, piece, ss);
        }
    }
}

namespace {
inline void pick_next(MoveList& ml, int* scores, int i) {
    int best = i;
    for (int j = i + 1; j < ml.size(); ++j)
        if (scores[j] > scores[best]) best = j;
    if (best != i) {
        std::swap(ml[i], ml[best]);
        std::swap(scores[i], scores[best]);
    }
}
}  // namespace

void Worker::check_time() {
    if (engine_.pondering.load(std::memory_order_acquire) || engine_.limits.infinite) return;
    const TimeBudget& tb = engine_.budget;
    if (tb.use_time) {
        // A depth that only confirms the last one may be cut short; one that upsets it gets the full limit.
        int64_t limit = tb.hard_ms;
        if (!tb.exact && !unsettled_ && completed_depth > 0)
            limit = std::min(limit, think_target_ms(tb, think_factor_, engine_.ponder_ms.load(std::memory_order_relaxed)) * 9 / 5);
        if (engine_.own_ms() >= limit) engine_.stop_flag = true;
    }
    if (engine_.limits.nodes && engine_.total_nodes() >= engine_.limits.nodes) engine_.stop_flag = true;
}

// Is this move obvious or critical? See think_factor().
ThinkSignals Worker::think_signals(int stability, double changes, int prev_score) const {
    const RootMove& rm = root_moves[0];
    ThinkSignals s;
    s.depth = completed_depth;
    s.legal_moves = static_cast<int>(root_moves.size());
    s.stability = stability;
    s.changes = changes;
    s.brain = engine_.trm_complexity;
    if (std::abs(rm.score) >= VALUE_MATE_IN_MAX) s.mate_plies = VALUE_MATE - std::abs(rm.score);
    s.score_cp = std::clamp(rm.score, -2000, 2000);
    auto drop = [&](int before) { return before == VALUE_NONE ? 0 : std::clamp(before, -2000, 2000) - s.score_cp; };
    s.drop_cp = std::max(drop(prev_score), engine_.last_ply_ == pos_.game_ply() - 2 ? drop(engine_.last_score_) : 0);
    uint64_t total = 0;
    for (const RootMove& r : root_moves) total += r.effort;
    if (total && engine_.options.multipv == 1) s.effort = double(rm.effort) / double(total);
    return s;
}

int Worker::search(int alpha, int beta, int depth, bool cut_node, Stack* ss, bool pv_node) {
    const int ply = ss->ply;
    const bool root = ply == 0;
    pv_len_[ply] = ply;

    if (depth <= 0) return qsearch(alpha, beta, ss, pv_node);
    depth = std::min(depth, MAX_PLY - 1);

    nodes.store(nodes.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    if (id_ == 0 && (nodes.load(std::memory_order_relaxed) & 1023) == 0) check_time();
    if (pv_node) seldepth = std::max(seldepth, ply + 1);

    if (!root) {
        if (engine_.stop_flag.load(std::memory_order_relaxed)) return 0;
        if (pos_.is_draw(ply)) return draw_score();
        if (ply >= MAX_PLY - 1) return pos_.in_check() ? 0 : corrected_eval(eval_->evaluate(pos_, ply, style_));
        // Mate distance pruning: no line from here can beat a shorter mate already found.
        alpha = std::max(alpha, -VALUE_MATE + ply);
        beta = std::min(beta, VALUE_MATE - ply - 1);
        if (alpha >= beta) return alpha;
    }

    const Move excluded = ss->excluded;
    (ss + 2)->cutoffs = 0;
    const int us = pos_.side_to_move();
    const Key key = pos_.key();
    ss->double_ext = (ss - 1)->double_ext;

    // --- Transposition table ---------------------------------------------------------------
    TTData tte;
    const bool tt_hit = !excluded && engine_.tt.probe(key, tte);
    const int tt_score = tt_hit ? score_from_tt(tte.score, ply, pos_.rule50()) : VALUE_NONE;
    Move tt_move = root ? root_moves[pv_idx_].move : (tt_hit ? tte.move : MOVE_NONE);
    if (!excluded) ss->tt_pv = pv_node || (tt_hit && tte.was_pv);

    if (!pv_node && tt_hit && tte.depth >= depth && tt_score != VALUE_NONE && pos_.rule50() < 90
        && (tte.bound & (tt_score >= beta ? BOUND_LOWER : BOUND_UPPER))) {
        // The remembered move refutes this position once more: keep it high in the move ordering.
        if (tt_score >= beta && tte.move != MOVE_NONE && is_quiet(tte.move)) {
            const int pc = pos_.piece_on(from_sq(tte.move));
            if (pc != NO_PIECE && color_of(pc) == us) {
                const int bonus = std::min(HistSlope * depth - HistBase, HistTop) / 2;
                gravity(butterfly_[us][from_sq(tte.move)][to_sq(tte.move)], bonus, HIST_MAX);
                update_continuation(ss, pc, to_sq(tte.move), bonus);
            }
        }
        return tt_score;
    }

    // --- Static evaluation -----------------------------------------------------------------
    ss->in_check = pos_.in_check();
    int raw_eval = VALUE_NONE, eval = VALUE_NONE;
    if (ss->in_check) {
        ss->static_eval = VALUE_NONE;
    } else if (excluded) {
        eval = ss->static_eval;  // computed by the enclosing (non-singular) visit of this node
    } else {
        raw_eval = (tt_hit && tte.eval != VALUE_NONE) ? tte.eval
                 : eval_->evaluate(pos_, ply, style_);
        ss->static_eval = eval = corrected_eval(raw_eval);
        if (!tt_hit) engine_.tt.store(key, MOVE_NONE, VALUE_NONE, raw_eval, -1, BOUND_NONE, ss->tt_pv);
        if (tt_score != VALUE_NONE && (tte.bound & (tt_score > eval ? BOUND_LOWER : BOUND_UPPER))) eval = tt_score;
    }
    bool improving = false;
    if (!ss->in_check) {
        if ((ss - 2)->static_eval != VALUE_NONE) improving = ss->static_eval > (ss - 2)->static_eval;
        else if ((ss - 4)->static_eval != VALUE_NONE) improving = ss->static_eval > (ss - 4)->static_eval;
        else improving = true;
    }

    // --- Whole-node pruning (non-PV, not in check) -------------------------------------------
    if (!pv_node && !ss->in_check && !excluded && std::abs(eval) < VALUE_MATE_IN_MAX) {
        // Reverse futility: far enough above beta that a shallow search will not drop below it.
        if (depth <= 8 && std::abs(beta) < VALUE_MATE_IN_MAX && eval - RfpMargin * (depth - improving) >= beta) return (eval + beta) / 2;

        // Razoring: hopeless at low depth unless a capture sequence rescues it.
        if (depth <= 3 && std::abs(alpha) < VALUE_MATE_IN_MAX && eval + RazorBase + RazorSlope * depth < alpha) {
            const int v = qsearch(alpha - 1, alpha, ss, false);
            if (v < alpha) return v;
        }

        // Null move: if passing still beats beta, a real move almost surely does too.
        if (depth >= 3 && eval >= beta && ss->static_eval >= beta - NullSlope * depth + NullBase
            && (ss - 1)->move != MOVE_NULL && !nmp_disabled_[us] && pos_.non_pawn_material(us) > 0
            && beta > -VALUE_MATE_IN_MAX) {
            const int R = (NullR + NullDepth * depth) / 1024 + std::min((eval - beta) / NullEval, 3);
            ss->move = MOVE_NULL;
            ss->piece = NO_PIECE;
            pos_.do_null_move();
            int v = -search(-beta, -beta + 1, depth - R, !cut_node, ss + 1, false);
            pos_.undo_null_move();
            if (engine_.stop_flag.load(std::memory_order_relaxed)) return 0;
            if (v >= beta && v < VALUE_MATE_IN_MAX) {
                if (depth < 14) return v;
                // Zugzwang guard at high depth: verify without null moves for this side.
                nmp_disabled_[us] = true;
                const int verify = search(beta - 1, beta, depth - R, false, ss, false);
                nmp_disabled_[us] = false;
                if (verify >= beta) return v;
            }
        }

        // ProbCut: a good capture that beats beta by a margin at reduced depth likely cuts.
        const int pc_beta = beta + ProbBeta - ProbImproving * improving;
        if (depth >= 5 && std::abs(beta) < VALUE_MATE_IN_MAX
            && !(tt_hit && tte.depth >= depth - 3 && tt_score != VALUE_NONE && tt_score < pc_beta)) {
            MoveList caps;
            generate_captures(pos_, caps);
            int cs[MAX_MOVES];
            score_moves(caps, cs, tt_move, ss, true);
            for (int i = 0; i < caps.size(); ++i) {
                pick_next(caps, cs, i);
                const Move m = caps[i];
                if (!is_capture(m) || !pos_.see_ge(m, pc_beta - ss->static_eval)) continue;
                ss->move = m;
                ss->piece = pos_.piece_on(from_sq(m));
                engine_.tt.prefetch(pos_.key_after(m));
                pos_.do_move(m);
                int v = -qsearch(-pc_beta, -pc_beta + 1, ss + 1, false);
                if (v >= pc_beta) v = -search(-pc_beta, -pc_beta + 1, depth - 4, !cut_node, ss + 1, false);
                pos_.undo_move(m);
                if (engine_.stop_flag.load(std::memory_order_relaxed)) return 0;
                if (v >= pc_beta) {
                    engine_.tt.store(key, m, score_to_tt(v, ply), raw_eval, depth - 3, BOUND_LOWER, ss->tt_pv);
                    return v;
                }
            }
        }
    }

    // Internal iterative reduction: no TT move means this node was never searched well.
    if (!root && depth >= 4 && tt_move == MOVE_NONE && (pv_node || cut_node) && !excluded) --depth;

    // --- Move loop ---------------------------------------------------------------------------
    MoveList ml;
    int scores[MAX_MOVES];
    if (root) {
        for (size_t i = pv_idx_; i < root_moves.size(); ++i) {
            scores[ml.size()] = -static_cast<int>(i);
            ml.push(root_moves[i].move);
        }
    } else {
        generate_legal(pos_, ml);
        score_moves(ml, scores, tt_move, ss, false);
    }

    Move quiets[64], caps[32];
    int nq = 0, nc = 0;
    int best = -VALUE_INF;
    Move best_move = MOVE_NONE;
    int move_count = 0;
    const int alpha_orig = alpha;

    for (int i = 0; i < ml.size(); ++i) {
        if (!root) pick_next(ml, scores, i);
        const Move m = ml[i];
        if (m == excluded) continue;
        const bool quiet = is_quiet(m);

        const int piece = pos_.piece_on(from_sq(m));
        const bool gives_check = pos_.gives_check(m);
        ++move_count;
        const int hist = quiet ? quiet_history(m, piece, ss)
                               : capture_hist_[piece][to_sq(m)][victim_type(pos_, m)];

        // Per-move pruning once a non-losing line exists.
        if (!root && best > -VALUE_MATE_IN_MAX && pos_.non_pawn_material(us) > 0) {
            const int lmr_depth = std::max(0, depth - 1 + (hist * 1024 / LmrHist - engine_.lmr[depth][std::min(move_count, MAX_MOVES - 1)]) / 1024);
            if (quiet) {
                if (!ss->in_check && !gives_check && 100 * move_count >= (LmpBase + LmpSlope * depth * depth) / (2 - improving)) {
                    // late-move pruning: drop the remaining quiets instead of sorting through them, but keep quiet checks
                    int kept = i + 1;
                    for (int j = i + 1; j < ml.size(); ++j)
                        if (!is_quiet(ml[j]) || pos_.gives_check(ml[j])) { ml[kept] = ml[j]; scores[kept++] = scores[j]; }
                    ml.count = kept;
                    continue;
                }
                if (!ss->in_check && !gives_check && lmr_depth <= 9
                    && ss->static_eval + FutBase + FutSlope * lmr_depth <= alpha) continue;  // futility
                if (lmr_depth <= 4 && hist < -HistPrune * depth) continue;            // history pruning
                if (!pos_.see_ge(m, -SeeQuiet * lmr_depth * lmr_depth)) continue;      // losing quiet
            } else {
                if (!ss->in_check && !gives_check && depth <= 8 && is_capture(m)
                    && ss->static_eval + CapFutBase + CapFutSlope * depth + victim_value(victim_type(pos_, m)) <= alpha) continue;
                if (!pos_.see_ge(m, -SeeCapture * depth)) continue;
            }
        }

        // Extensions
        int ext = 0;
        if (!root && ply < 2 * root_depth_) {
            if (depth >= 7 && m == tt_move && !excluded && tt_hit && tt_score != VALUE_NONE
                && std::abs(tt_score) < VALUE_MATE_IN_MAX && (tte.bound & BOUND_LOWER) && tte.depth >= depth - 3) {
                // Singular extension: is the TT move much better than every alternative?
                const int s_beta = tt_score - depth * SingBeta / 64;
                ss->excluded = m;
                const int v = search(s_beta - 1, s_beta, (depth - 1) / 2, cut_node, ss, false);
                ss->excluded = MOVE_NONE;
                if (engine_.stop_flag.load(std::memory_order_relaxed)) return 0;
                if (v < s_beta) {
                    ext = 1;
                    if (!pv_node && v < s_beta - SingDouble && ss->double_ext < 6) ext = 2;
                } else if (s_beta >= beta) {
                    return s_beta;  // multi-cut: several moves beat beta
                } else if (tt_score >= beta || cut_node) {
                    ext = -1;
                }
            } else if (gives_check && pos_.see_ge(m, 0)) {
                ext = 1;
            }
        }
        const int new_depth = depth - 1 + ext;

        // The TRM's bounded opinion (+-15 cp) on root moves: each root move is searched against bounds
        // shifted by its bonus, so the engine plays the move maximising search score + bonus.
        const int bonus = root ? root_bonus(m) : 0;
        const int alpha_ref = alpha, beta_ref = beta;
        alpha -= bonus;
        beta -= bonus;

        ss->move = m;
        ss->piece = piece;
        const int saved_double = ss->double_ext;
        if (ext >= 2) ++ss->double_ext;
        engine_.tt.prefetch(pos_.key_after(m));
        const uint64_t nodes_before = nodes.load(std::memory_order_relaxed);
        pos_.do_move(m);

        int v = -VALUE_INF;
        if (depth >= 2 && move_count > 1 + (root ? 1 : 0)) {
            // Late move reductions
            int r = engine_.lmr[depth][std::min(move_count, MAX_MOVES - 1)];
            r += cut_node * LmrCut;             // in 1/1024 of a ply
            r -= ss->tt_pv * LmrPv;
            r += !improving * LmrImproving;
            r -= gives_check * LmrCheck;
            r -= !quiet * LmrCapture;
            r -= hist * 1024 / LmrHist;
            r += (ss + 1)->cutoffs > 3;  // the replies here keep refuting us
            if (quiet && tt_move != MOVE_NONE && !is_quiet(tt_move)) r += LmrTtCapture;
            const int d = std::clamp(new_depth - r / 1024, 1, new_depth + 1);
            v = -search(-alpha - 1, -alpha, d, true, ss + 1, false);
            if (v > alpha && d < new_depth) {
                // look deeper when it beat the bound clearly, a little less when only just
                const int full = new_depth + (!root && v > best + 50) - (!root && v < best + new_depth);
                if (full > d) v = -search(-alpha - 1, -alpha, full, !cut_node, ss + 1, false);
            }
        } else if (!pv_node || move_count > 1) {
            v = -search(-alpha - 1, -alpha, new_depth, !cut_node, ss + 1, false);
        }
        if (pv_node && (move_count == 1 || v > alpha)) v = -search(-beta, -alpha, new_depth, false, ss + 1, true);

        pos_.undo_move(m);
        ss->double_ext = saved_double;
        alpha = alpha_ref;
        beta = beta_ref;
        if (engine_.stop_flag.load(std::memory_order_relaxed)) return 0;
        if (std::abs(v) < VALUE_MATE_IN_MAX) v += bonus;

        if (root) {
            RootMove& rm = *std::find_if(root_moves.begin(), root_moves.end(), [m](const RootMove& r) { return r.move == m; });
            rm.effort += nodes.load(std::memory_order_relaxed) - nodes_before;
            if (move_count > 1 && v > alpha) unsettled_ = true;
            if (move_count == 1 || v > alpha) {
                rm.score = v;
                rm.seldepth = seldepth;
                rm.pv.assign(1, m);
                for (int k = ply + 1; k < pv_len_[ply + 1]; ++k) rm.pv.push_back(pv_[ply + 1][k]);
            } else {
                rm.score = -VALUE_INF;
            }
        }

        if (v > best) {
            best = v;
            if (v > alpha) {
                best_move = m;
                if (pv_node) {
                    pv_[ply][ply] = m;
                    int k = ply + 1;
                    for (; k < pv_len_[ply + 1]; ++k) pv_[ply][k] = pv_[ply + 1][k];
                    pv_len_[ply] = std::max(k, ply + 1);
                }
                if (v >= beta) {
                    ++ss->cutoffs;
                    break;
                }
                alpha = v;
            }
        }
        if (m != best_move) {
            if (quiet && nq < 64) quiets[nq++] = m;
            else if (!quiet && nc < 32) caps[nc++] = m;
        }
    }

    if (move_count == 0) return excluded ? alpha : (ss->in_check ? -VALUE_MATE + ply : draw_score());

    if (best >= beta && best_move != MOVE_NONE) {
        const int bonus = std::min(HistSlope * depth - HistBase, HistTop);
        if (is_quiet(best_move)) update_quiet_stats(ss, best_move, bonus, quiets, nq);
        update_capture_stats(best_move, bonus, caps, nc);
    } else if (best_move == MOVE_NONE && !root && !excluded && (ss - 1)->piece != NO_PIECE && is_quiet((ss - 1)->move)) {
        // Nothing worked here, so the quiet move that led here was a good one: remember it for the other side.
        const Move before = (ss - 1)->move;
        const int bonus = std::min(HistSlope * depth - HistBase, HistTop) / 2;
        gravity(butterfly_[us ^ 1][from_sq(before)][to_sq(before)], bonus, HIST_MAX);
        update_continuation(ss - 1, (ss - 1)->piece, to_sq(before), bonus);
    }

    if (!ss->in_check && !excluded && raw_eval != VALUE_NONE && (best_move == MOVE_NONE || is_quiet(best_move))
        && !(best >= beta && best <= ss->static_eval) && !(best_move == MOVE_NONE && best >= ss->static_eval))
        update_correction(raw_eval, best, depth);

    if (!excluded && !(root && (pv_idx_ > 0 || brain_ready_))) {  // root scores may include the TRM bonus
        const Bound b = best >= beta ? BOUND_LOWER : (pv_node && best > alpha_orig ? BOUND_EXACT : BOUND_UPPER);
        engine_.tt.store(key, best_move, score_to_tt(best, ply), raw_eval, depth, b, ss->tt_pv);
    }
    return best;
}

int Worker::qsearch(int alpha, int beta, Stack* ss, bool pv_node, int qdepth) {
    const int ply = ss->ply;
    pv_len_[ply] = ply;
    nodes.store(nodes.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    if (id_ == 0 && (nodes.load(std::memory_order_relaxed) & 1023) == 0) check_time();
    if (pv_node) seldepth = std::max(seldepth, ply + 1);
    if (engine_.stop_flag.load(std::memory_order_relaxed)) return 0;
    if (pos_.is_draw(ply)) return draw_score();

    ss->in_check = pos_.in_check();
    if (ply >= MAX_PLY - 1) return ss->in_check ? 0 : corrected_eval(eval_->evaluate(pos_, ply, style_));

    const Key key = pos_.key();
    TTData tte;
    const bool tt_hit = engine_.tt.probe(key, tte);
    const int tt_score = tt_hit ? score_from_tt(tte.score, ply, pos_.rule50()) : VALUE_NONE;
    if (!pv_node && tt_hit && tte.depth >= 0 && tt_score != VALUE_NONE
        && (tte.bound & (tt_score >= beta ? BOUND_LOWER : BOUND_UPPER)))
        return tt_score;

    int best = -VALUE_INF, raw_eval = VALUE_NONE, futility_base = -VALUE_INF;
    if (ss->in_check) {
        ss->static_eval = VALUE_NONE;
    } else {
        raw_eval = (tt_hit && tte.eval != VALUE_NONE) ? tte.eval : eval_->evaluate(pos_, ply, style_);
        best = ss->static_eval = corrected_eval(raw_eval);
        if (tt_score != VALUE_NONE && (tte.bound & (tt_score > best ? BOUND_LOWER : BOUND_UPPER))) best = tt_score;
        if (best >= beta) {  // stand pat
            if (!tt_hit) engine_.tt.store(key, MOVE_NONE, score_to_tt(best, ply), raw_eval, -1, BOUND_LOWER, false);
            return best;
        }
        alpha = std::max(alpha, best);
        futility_base = ss->static_eval + QsFut;
    }

    MoveList ml;
    if (ss->in_check) generate_legal(pos_, ml);
    else generate_captures(pos_, ml);
    if (ss->in_check && ml.empty()) return -VALUE_MATE + ply;

    int scores[MAX_MOVES];
    score_moves(ml, scores, tt_hit ? tte.move : MOVE_NONE, ss, !ss->in_check);
    Move best_move = MOVE_NONE;

    for (int i = 0; i < ml.size(); ++i) {
        pick_next(ml, scores, i);
        const Move m = ml[i];
        if (best > -VALUE_MATE_IN_MAX && !ss->in_check) {
            if (!is_promotion(m) && !pos_.gives_check(m)) {
                const int fut = futility_base + victim_value(victim_type(pos_, m));
                if (fut <= alpha) {  // even winning the piece outright stays below alpha
                    best = std::max(best, fut);
                    continue;
                }
            }
            if (!pos_.see_ge(m, 0)) continue;
            if (qdepth >= 8 && !is_capture(m)) continue;
        }
        if (ss->in_check && best > -VALUE_MATE_IN_MAX && is_quiet(m)) continue;  // one safe way out of check is enough
        ss->move = m;
        ss->piece = pos_.piece_on(from_sq(m));
        engine_.tt.prefetch(pos_.key_after(m));
        pos_.do_move(m);
        const int v = -qsearch(-beta, -alpha, ss + 1, pv_node, qdepth + 1);
        pos_.undo_move(m);
        if (engine_.stop_flag.load(std::memory_order_relaxed)) return 0;

        if (v > best) {
            best = v;
            if (v > alpha) {
                best_move = m;
                if (pv_node) {
                    pv_[ply][ply] = m;
                    int k = ply + 1;
                    for (; k < pv_len_[ply + 1]; ++k) pv_[ply][k] = pv_[ply + 1][k];
                    pv_len_[ply] = std::max(k, ply + 1);
                }
                if (v >= beta) break;
                alpha = v;
            }
        }
    }

    engine_.tt.store(key, best_move, score_to_tt(best, ply), raw_eval, 0, best >= beta ? BOUND_LOWER : BOUND_UPPER, false);
    return best;
}

void Worker::report(int depth, int multipv_count) {
    if (engine_.silent) return;
    const int64_t t = std::max<int64_t>(1, engine_.elapsed_ms());
    const uint64_t n = engine_.total_nodes();
    const int hf = engine_.tt.hashfull();
    for (int i = 0; i < multipv_count; ++i) {
        const RootMove& rm = root_moves[i];
        const bool updated = rm.score != -VALUE_INF;
        int v = updated ? rm.score : rm.prev_score;
        if (v == -VALUE_INF) continue;
        if (brain_ready_ && std::abs(v) < VALUE_MATE_IN_MAX) v -= rm.bonus;  // report the pure search score
        std::ostringstream o;
        o << "info depth " << (updated ? depth : std::max(1, depth - 1)) << " seldepth " << rm.seldepth
          << " multipv " << (i + 1) << " score " << score_to_uci(v, engine_.options.familiar_scores ? FAMILIAR : 100) << " nodes " << n
          << " nps " << (n * 1000 / t) << " hashfull " << hf << " time " << t << " pv";
        for (Move m : rm.pv) o << ' ' << move_to_uci(m);
        engine_.emit(o.str());
    }
}

void Worker::iterative_deepening() {
    Stack stack[MAX_PLY + 12];
    for (int i = 0; i < MAX_PLY + 12; ++i) stack[i].ply = i - 7;
    Stack* ss = stack + 7;

    const bool main = id_ == 0;
    const int multipv = std::min<int>(engine_.options.multipv, static_cast<int>(root_moves.size()));
    const int max_depth = engine_.limits.depth > 0 ? std::min(engine_.limits.depth, MAX_PLY - 4) : MAX_PLY - 4;

    // Show the position to the TRM before searching, so its answer arrives early in the search.
    const PersonalityConfig& brain_opts = engine_.options.personality;
    brain_ready_ = false;
    brain_seen_ = 0;
    brain_wanted_ = main && brain_opts.use_trm_bus && trm_bus().is_open();
    if (brain_wanted_) {
        root_key_ = fnv1a_fen4(pos_.fen());
        root_key_raw_ = fnv1a_fen4(pos_.fen(true));
        show_brain("", 0, 0);
    }

    Move prev_best = MOVE_NONE;
    int prev_best_score = VALUE_NONE;
    int stability = 0;
    double best_changes = 0.0;

    for (root_depth_ = 1; root_depth_ <= max_depth; ++root_depth_) {
        if (engine_.stop_flag.load()) break;
        // Lazy SMP diversity: helpers skip alternating depths (staggered by id), so they reach
        // deeper iterations earlier and fill the shared TT with different subtrees.
        if (!main && root_depth_ > 2 && (root_depth_ + id_) % 3 == 0) continue;
        if (main) poll_brain();
        unsettled_ = false;
        for (RootMove& rm : root_moves) {
            rm.prev_score = rm.score;
        }

        for (pv_idx_ = 0; pv_idx_ < multipv && !engine_.stop_flag.load(); ++pv_idx_) {
            seldepth = 0;
            const int prev = root_moves[pv_idx_].prev_score;
            int delta = AspBase + (prev != -VALUE_INF ? std::abs(prev) / 80 : 0);
            int alpha = -VALUE_INF, beta = VALUE_INF;
            if (root_depth_ >= 4 && prev != -VALUE_INF && std::abs(prev) < VALUE_MATE_IN_MAX) {
                alpha = std::max(prev - delta, -VALUE_INF);
                beta = std::min(prev + delta, int(VALUE_INF));
            }
            while (true) {
                for (size_t k = pv_idx_; k < root_moves.size(); ++k) root_moves[k].score = -VALUE_INF;
                const int score = search(alpha, beta, root_depth_, false, ss, true);
                std::stable_sort(root_moves.begin() + pv_idx_, root_moves.end(),
                                 [](const RootMove& a, const RootMove& b) { return a.score > b.score; });
                if (engine_.stop_flag.load()) break;
                if (score <= alpha) {
                    unsettled_ = true;
                    beta = (alpha + beta) / 2;
                    alpha = std::max(score - delta, -VALUE_INF);
                } else if (score >= beta) {
                    if (pv_idx_ == 0) last_best = root_moves[0];  // proved better: play it even if time runs out in the re-search
                    beta = std::min(score + delta, int(VALUE_INF));
                } else {
                    break;
                }
                delta += delta / 2;
            }
            std::stable_sort(root_moves.begin(), root_moves.begin() + pv_idx_ + 1,
                             [](const RootMove& a, const RootMove& b) { return a.score > b.score; });
        }

        if (engine_.stop_flag.load()) break;
        completed_depth = root_depth_;
        last_best = root_moves[0];
        if (!main) continue;

        report(root_depth_, multipv);

        if (brain_wanted_) {
            std::string pv;
            for (Move m : root_moves[0].pv) pv += move_to_uci(m) + " ";
            const int s = root_moves[0].score;
            show_brain(pv, brain_ready_ && std::abs(s) < VALUE_MATE_IN_MAX ? s - root_moves[0].bonus : s, root_depth_);
        }

        // Time management after each completed iteration
        const Move best_now = root_moves[0].move;
        if (best_now == prev_best) ++stability;
        else { stability = 0; best_changes += 1.0; }
        best_changes *= 0.5;
        // A plain movetime is exact: only the limit in check_time() applies to it. While pondering the verdict
        // is only noted, so a ponderhit finds it ready.
        if (engine_.budget.use_time && !engine_.budget.exact) {
            think_factor_ = think_factor(think_signals(stability, best_changes, prev_best_score));
            if (!engine_.pondering.load(std::memory_order_acquire) && !engine_.limits.infinite
                && engine_.own_ms() >= think_target_ms(engine_.budget, think_factor_, engine_.ponder_ms.load(std::memory_order_relaxed)))
                engine_.stop_flag = true;
        }
        prev_best = best_now;
        prev_best_score = root_moves[0].score;
    }
}

// ---------------------------------------------------------------------------------------------
// Engine
// ---------------------------------------------------------------------------------------------

void Engine::fill_reductions() {
    for (int d = 1; d < MAX_PLY; ++d)
        for (int m = 1; m < MAX_MOVES; ++m)
            lmr[d][m] = static_cast<int>(1024 * (LmrBase / 100.0 + std::log(d) * std::log(m) * 100 / LmrDiv));
}

Engine::Engine() {
    fill_reductions();
    output = [](const std::string& s) { std::cout << s << '\n' << std::flush; };
    apply_options();
    main_thread_ = std::thread(&Engine::main_loop, this);
}

Engine::~Engine() {
    stop();
    wait();
    if (main_thread_.joinable()) {
        {
            std::lock_guard<std::mutex> lk(wait_mu_);
            main_exit_ = true;
        }
        wait_cv_.notify_all();
        main_thread_.join();
    }
    workers_.clear();
}

void Engine::emit(const std::string& line) {
    std::lock_guard<std::mutex> lk(out_mu_);
    output(line);
}

int64_t Engine::elapsed_ms() const {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start_time).count();
}

uint64_t Engine::total_nodes() const {
    uint64_t n = 0;
    for (const auto& w : workers_) n += w->nodes.load(std::memory_order_relaxed);
    return n;
}

void Engine::apply_options() {
    stop();
    wait();
    if (applied_hash_ != options.hash_mb) {
        tt.resize(options.hash_mb);
        applied_hash_ = options.hash_mb;
    }
    const int n = std::max(1, options.threads);
    // Those that stay keep what they have learned in this game (move ordering, corrections of the net).
    if (static_cast<int>(workers_.size()) > n) workers_.resize(static_cast<size_t>(n));
    while (static_cast<int>(workers_.size()) < n) workers_.push_back(std::make_unique<Worker>(*this, static_cast<int>(workers_.size())));
}

void Engine::new_game() {
    stop();
    wait();
    tt.clear();
    last_ply_ = -1;
    for (auto& w : workers_) w->clear_history();
}

namespace {
std::vector<RootMove> make_root_moves(const Position& pos, const std::vector<Move>& only) {
    MoveList ml;
    generate_legal(pos, ml);
    std::vector<RootMove> rms;
    for (Move m : ml) {
        if (!only.empty() && std::find(only.begin(), only.end(), m) == only.end()) continue;
        RootMove rm;
        rm.move = m;
        rm.pv.assign(1, m);
        // Initial order: captures by victim value, promotions by the piece they make.
        rm.order = 100 * victim_value(victim_type(pos, m)) * !is_quiet(m);
        if (is_promotion(m)) rm.order += 100 * SEE_VALUE[promo_type(m)];  // try queening before underpromotions
        rms.push_back(rm);
    }
    std::stable_sort(rms.begin(), rms.end(), [](const RootMove& a, const RootMove& b) { return a.order > b.order; });
    return rms;
}
}  // namespace

void Engine::go(const Position& pos, const SearchLimits& lim) {
    stop();
    wait();
    apply_options();

    budget = TimeBudget{};
    const int us = pos.side_to_move();
    if (lim.movetime > 0) {
        budget = movetime_budget(lim.movetime, options.move_overhead_ms, options.flexible_movetime);
    } else if (lim.time[us] >= 0 && !lim.infinite) {
        budget = compute_time_budget(options.personality.play_mode,
                                     std::max<int64_t>(1, lim.time[us] - options.move_overhead_ms + 15),
                                     lim.inc[us], lim.movestogo, pos.game_phase(), options.personality.sharpness, pos.game_ply(), options.ponder);
    }
    tt.new_search();

    {
        std::lock_guard<std::mutex> lk(wait_mu_);
        stop_flag.store(false, std::memory_order_release);
        pondering.store(lim.ponder, std::memory_order_release);
        limits = lim;
        ponder_ms.store(0, std::memory_order_relaxed);
        start_time = std::chrono::steady_clock::now();
        pending_pos_ = pos;
        pending_limits_ = lim;
        main_busy_ = true;
        main_start_ = true;
        searching_.store(true, std::memory_order_release);
    }
    wait_cv_.notify_all();
}

void Engine::main_loop() {
    std::unique_lock<std::mutex> lk(wait_mu_);
    while (true) {
        wait_cv_.wait(lk, [this] { return main_start_ || main_exit_; });
        if (main_exit_) return;
        Position pos = std::move(pending_pos_);
        SearchLimits lim = std::move(pending_limits_);
        main_start_ = false;
        lk.unlock();

        main_thread_search(std::move(pos), std::move(lim));

        lk.lock();
        main_busy_ = false;
        searching_.store(false, std::memory_order_release);
        wait_cv_.notify_all();
    }
}

void Engine::main_thread_search(Position pos, SearchLimits lim) {
    trm_complexity = 1.0f;
    trm_loops = 0;
    std::vector<RootMove> rms = make_root_moves(pos, lim.searchmoves);
    if (rms.empty()) {
        emit(std::string("info depth 0 score ") + (pos.in_check() ? "mate 0" : "cp 0"));
        emit("bestmove 0000");
        return;
    }

    for (size_t i = 1; i < workers_.size(); ++i)
        workers_[i]->start_worker(pos, rms);
    workers_[0]->run_search(pos, rms);

    // UCI: in ponder / infinite mode the bestmove must wait for "stop" or "ponderhit".
    if (!stop_flag.load(std::memory_order_acquire) && (pondering.load(std::memory_order_acquire) || limits.infinite)) {
        std::unique_lock<std::mutex> lk(wait_mu_);
        wait_cv_.wait(lk, [this] {
            return stop_flag.load(std::memory_order_acquire) || (!pondering.load(std::memory_order_acquire) && !limits.infinite);
        });
    }

    stop_flag.store(true, std::memory_order_release);
    for (size_t i = 1; i < workers_.size(); ++i)
        workers_[i]->wait_worker();
    finish_and_report(pos);
}

void Engine::finish_and_report(const Position& pos) {
    Worker& w = *workers_[0];
    // If the interrupted iteration already produced a scored first move, it is at least as
    // informed as the last completed iteration; otherwise fall back to that iteration.
    const RootMove& mine = (w.root_moves[0].score != -VALUE_INF) ? w.root_moves[0] : w.last_best;

    // The helpers searched too: each votes for the move of its last finished iteration, a deeper and
    // happier thread counting for more. A forced mate is taken from whoever found the shortest one.
    const RootMove* chosen = &mine;
    int chosen_depth = w.completed_depth;
    if (workers_.size() > 1 && options.multipv == 1 && !w.brain_ready_ && mine.score != -VALUE_INF) {
        std::vector<std::pair<const RootMove*, int>> ballot{{&mine, std::max(1, w.completed_depth)}};
        for (size_t i = 1; i < workers_.size(); ++i) {
            const Worker& h = *workers_[i];
            if (h.completed_depth > 0 && h.last_best.score != -VALUE_INF) ballot.push_back({&h.last_best, h.completed_depth});
        }
        int lowest = mine.score;
        for (const auto& [rm, d] : ballot) lowest = std::min(lowest, rm->score);
        auto votes = [&](Move m) {
            int64_t sum = 0;
            for (const auto& [rm, d] : ballot)
                if (rm->move == m) sum += int64_t(rm->score - lowest + 14) * d;
            return sum;
        };
        for (const auto& [rm, d] : ballot) {
            bool better;
            if (chosen->score >= VALUE_MATE_IN_MAX) better = rm->score > chosen->score;
            else if (chosen->score <= -VALUE_MATE_IN_MAX) better = d >= chosen_depth && rm->score > chosen->score;
            else better = rm->score >= VALUE_MATE_IN_MAX
                          || (rm->score > -VALUE_MATE_IN_MAX && votes(rm->move) > votes(chosen->move));
            if (better) { chosen = rm; chosen_depth = d; }
        }
    }
    const RootMove& best = *chosen;
    if (chosen != &mine && !silent) {  // show the line that is actually played
        std::ostringstream o;
        o << "info depth " << chosen_depth << " score " << score_to_uci(best.score, options.familiar_scores ? FAMILIAR : 100)
          << " nodes " << total_nodes() << " pv";
        for (Move m : best.pv) o << ' ' << move_to_uci(m);
        emit(o.str());
    }
    if (best.score != -VALUE_INF) {
        last_score_ = best.score;
        last_ply_ = pos.game_ply();
    }
    if (trm_loops > 0) {
        std::ostringstream o;
        o << "info string TRM thought along for " << trm_loops << " loops: win " << int(trm_win_prob * 100 + 0.5f)
          << "%, " << int(trm_certainty * 100 + 0.5f) << "% sure, time x" << trm_complexity;
        emit(o.str());
    }
    std::string line = "bestmove " + move_to_uci(best.move);
    Move reply = best.pv.size() > 1 ? best.pv[1] : MOVE_NONE;
    if (reply == MOVE_NONE) {  // a move that has just proved better has no line yet: ask the table for the reply
        Position after = pos;
        after.do_move(best.move);
        TTData t;
        if (tt.probe(after.key(), t) && t.move != MOVE_NONE) reply = after.parse_uci_move(move_to_uci(t.move));
    }
    if (reply != MOVE_NONE) line += " ponder " + move_to_uci(reply);
    if (!silent) emit(line);
}

void Engine::stop() {
    {
        std::lock_guard<std::mutex> lk(wait_mu_);
        stop_flag.store(true, std::memory_order_release);
        pondering.store(false, std::memory_order_release);
    }
    wait_cv_.notify_all();
}

void Engine::ponderhit() {
    std::unique_lock<std::mutex> lk(wait_mu_);
    if (!pondering.load(std::memory_order_acquire)) return;
    ponder_ms.store(elapsed_ms(), std::memory_order_relaxed);  // from here on our own clock runs; what was thought before counts as think_target_ms() says
    pondering.store(false, std::memory_order_release);
    if (!budget.use_time && !limits.depth && !limits.nodes && !limits.infinite)
        stop_flag.store(true, std::memory_order_release);  // a bare "go ponder" has no limit
    lk.unlock();
    wait_cv_.notify_all();
}

void Engine::wait() {
    std::unique_lock<std::mutex> lk(wait_mu_);
    wait_cv_.wait(lk, [this] { return !main_busy_; });
}

SearchResult Engine::search_sync(const Position& pos, int depth) {
    stop();
    wait();
    apply_options();
    SearchLimits lim;
    lim.depth = depth;
    limits = lim;
    budget = TimeBudget{};
    stop_flag = false;
    pondering = false;
    ponder_ms = 0;
    start_time = std::chrono::steady_clock::now();
    tt.new_search();
    std::vector<RootMove> rms = make_root_moves(pos, {});
    SearchResult r;
    if (rms.empty()) return r;
    Worker& w = *workers_[0];
    w.run_search(pos, rms);
    r.best = w.root_moves[0].move;
    r.ponder = w.root_moves[0].pv.size() > 1 ? w.root_moves[0].pv[1] : MOVE_NONE;
    r.score = w.root_moves[0].score;
    r.depth = w.completed_depth;
    r.nodes = w.nodes.load();
    return r;
}

}  // namespace arkis
