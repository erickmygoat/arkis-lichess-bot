// ARKIS 2 - Lazy SMP principal-variation alpha-beta search
#pragma once
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "movegen.h"
#include "nnue_simd.h"
#include "position.h"
#include "time_mode.h"
#include "tt.h"

namespace arkis {

struct SearchLimits {
    int64_t time[2] = {-1, -1};  // remaining ms for WHITE / BLACK, -1 = not given
    int64_t inc[2] = {0, 0};
    int movestogo = 0;
    int depth = 0;               // 0 = unlimited
    uint64_t nodes = 0;          // 0 = unlimited
    int64_t movetime = 0;        // 0 = not given
    bool infinite = false;
    bool ponder = false;
    std::vector<Move> searchmoves;
};

struct EngineOptions {
    size_t hash_mb = 64;
    int threads = 1;
    int multipv = 1;
    int64_t move_overhead_ms = 30;
    bool flexible_movetime = false;  // movetime N means about N: less for an obvious move, up to 3 N for a critical one
    bool ponder = false;             // the GUI lets us think on the opponent's time, so we can spend a little more of ours
    PersonalityConfig personality;
    bool familiar_scores = false;    // report scores as large as Stockfish's; what has learned from ARKIS keeps its own scale
};

struct RootMove {
    Move move = MOVE_NONE;
    int score = -VALUE_INF;
    int prev_score = -VALUE_INF;
    int seldepth = 0;
    int64_t order = 0;        // static order used before the first iteration
    uint64_t effort = 0;      // nodes the main thread spent on it
    int bonus = 0;            // the TRM's bounded preference for this move (centipawns)
    std::vector<Move> pv;
};

// Final result of one `go`, also used by bench and by the Rust arena via UCI.
struct SearchResult {
    Move best = MOVE_NONE;
    Move ponder = MOVE_NONE;
    int score = 0;
    int depth = 0;
    uint64_t nodes = 0;
};

class Engine;

// One search thread. Each owns its position copy, NNUE state and move-ordering heuristics;
// all threads share only the transposition table and the stop flag (Lazy SMP).
class Worker {
public:
    Worker(Engine& engine, int id);
    ~Worker();
    void run_search(const Position& root, const std::vector<RootMove>& root_moves);
    void clear_history();

    std::atomic<uint64_t> nodes{0};
    std::vector<RootMove> root_moves;
    int completed_depth = 0;
    int seldepth = 0;
    RootMove last_best;  // best root move of the last fully completed iteration

private:
    friend class Engine;
    struct Stack {
        Move move = MOVE_NONE;
        int piece = NO_PIECE;  // piece that made `move` (for continuation history)
        int static_eval = VALUE_NONE;
        Move excluded = MOVE_NONE;
        Move killers[2] = {MOVE_NONE, MOVE_NONE};
        int ply = 0;
        bool in_check = false;
        bool tt_pv = false;
        int cutoffs = 0;
        int double_ext = 0;  // double extensions along the path to this node
    };

    void iterative_deepening();
    void idle_loop();
    void start_worker(const Position& root, const std::vector<RootMove>& rms);
    void wait_worker();
    int search(int alpha, int beta, int depth, bool cut_node, Stack* ss, bool pv_node);
    int qsearch(int alpha, int beta, Stack* ss, bool pv_node, int qdepth = 0);
    int draw_score() const;
    int corrected_eval(int raw) const;
    void update_correction(int raw_eval, int best, int depth);
    void score_moves(MoveList& ml, int* scores, Move tt_move, Stack* ss, bool captures_only);
    int quiet_history(Move m, int piece, Stack* ss) const;
    void update_quiet_stats(Stack* ss, Move best, int bonus, const Move* quiets, int nq);
    void update_capture_stats(Move best, int bonus, const Move* caps, int nc);
    void update_continuation(Stack* ss, int piece, int to, int bonus);
    void check_time();
    ThinkSignals think_signals(int stability, double changes, int prev_score) const;
    void poll_brain();
    void show_brain(const std::string& pv, int score, int depth);
    int root_bonus(Move m) const;
    void report(int depth, int multipv_count);

    Engine& engine_;
    int id_;
    Position pos_;
    std::unique_ptr<nnue::EvalState> eval_;
    int root_depth_ = 0;
    int pv_idx_ = 0;
    int root_stm_ = WHITE;
    bool nmp_disabled_[2] = {false, false};
    nnue::Style style_;               // personality for this search (neutral in Analysis mode)
    double think_factor_ = 1.0;       // main thread only: how much thought this move deserves, updated every depth
    bool unsettled_ = false;          // ...and the running depth has upset the last one's verdict
    bool brain_wanted_ = false;       // main thread only: TRM bus in use for this search
    bool brain_ready_ = false;        // ...and its advice for this root has arrived
    uint32_t brain_seen_ = 0;         // which version of that advice is in use
    uint64_t root_key_ = 0, root_key_raw_ = 0;

    Move pv_[MAX_PLY + 2][MAX_PLY + 2]{};
    int pv_len_[MAX_PLY + 2]{};

    // Move-ordering heuristics (history gravity keeps every entry within +-HIST_MAX)
    static constexpr int HIST_MAX = 16384;
    int16_t butterfly_[2][64][64]{};
    int16_t capture_hist_[12][64][6]{};
    std::unique_ptr<int16_t[]> cont_hist_;  // [12][64][12][64]
    Move counter_moves_[12][64]{};

    // Static-eval correction: learns how far the NNUE is off for a pawn structure.
    static constexpr int CORR_SIZE = 16384, CORR_GRAIN = 256, CORR_MAX = CORR_GRAIN * 64;
    int corr_pawn_[2][CORR_SIZE]{};
    int corr_nonpawn_[2][2][CORR_SIZE]{};

    // Persistent worker thread state (used by helper threads id_ > 0)
    Position pending_root_;
    std::vector<RootMove> pending_rms_;
    std::thread thread_;
    std::mutex thread_mu_;
    std::condition_variable thread_cv_;
    bool thread_busy_ = false;
    bool thread_exit_ = false;
};

class Engine {
public:
    Engine();
    ~Engine();

    EngineOptions options;
    TranspositionTable tt;

    void apply_options();     // re-create threads / hash after setoption
    void new_game();
    void go(const Position& pos, const SearchLimits& limits);
    void stop();
    void ponderhit();
    void wait();              // block until the current search has printed bestmove
    bool searching() const { return searching_.load(); }

    // Synchronous fixed-depth search used by `bench` (single thread, no output).
    SearchResult search_sync(const Position& pos, int depth);

    std::function<void(const std::string&)> output;  // UCI line sink (defaults to stdout)
    void emit(const std::string& line);              // thread-safe write of one output line
    bool silent = false;

    // shared state read by workers
    std::atomic<bool> stop_flag{false};
    std::atomic<bool> pondering{false};
    SearchLimits limits;
    TimeBudget budget;
    std::chrono::steady_clock::time_point start_time;
    std::atomic<int64_t> ponder_ms{0};    // how much of elapsed_ms was the opponent's time
    int64_t elapsed_ms() const;           // since "go"
    int64_t own_ms() const { return elapsed_ms() - ponder_ms.load(std::memory_order_relaxed); }  // on our own clock
    uint64_t total_nodes() const;
    float trm_complexity = 1.0f;
    float trm_certainty = 0.0f, trm_win_prob = 0.5f;
    int trm_loops = 0;                // how long it has thought about this position

    // Move-count based late-move-reduction table
    int lmr[MAX_PLY][MAX_MOVES]{};      // late move reductions, in 1/1024 of a ply
    void fill_reductions();

private:
    friend class Worker;
    void main_loop();
    void main_thread_search(Position pos, SearchLimits limits);
    void finish_and_report(const Position& pos);

    std::vector<std::unique_ptr<Worker>> workers_;
    std::thread main_thread_;
    std::atomic<bool> searching_{false};
    std::mutex out_mu_;
    std::mutex wait_mu_;
    std::condition_variable wait_cv_;
    Position pending_pos_;
    SearchLimits pending_limits_;
    bool main_start_ = false;
    bool main_busy_ = false;
    bool main_exit_ = false;
    size_t applied_hash_ = 0;
    int last_score_ = VALUE_NONE;     // of our previous move in this game...
    int last_ply_ = -1;               // ...which was made at this ply
};

std::string score_to_uci(int score, int percent = 100);

}  // namespace arkis
