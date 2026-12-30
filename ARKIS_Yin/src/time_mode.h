// ARKIS 2 - Adaptive Clock Management & Tal x Torch Personality Configuration
#pragma once
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <string>

namespace arkis {

enum class PlayMode : int {
    Auto            = 0,
    Bullet_1m       = 1,
    Blitz_3m_5m     = 2,
    Rapid_10m_Arena = 3,
    Analysis        = 4
};

inline PlayMode parse_play_mode(const std::string& raw) {
    std::string s;
    s.reserve(raw.size());
    for (char ch : raw) {
        s.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }
    if (s.find("bullet") != std::string::npos) return PlayMode::Bullet_1m;
    if (s.find("blitz")  != std::string::npos) return PlayMode::Blitz_3m_5m;
    if (s.find("rapid")  != std::string::npos || s.find("arena") != std::string::npos) return PlayMode::Rapid_10m_Arena;
    if (s.find("analys") != std::string::npos) return PlayMode::Analysis;
    return PlayMode::Auto;
}

inline const char* play_mode_name(PlayMode mode) {
    switch (mode) {
        case PlayMode::Bullet_1m:       return "Bullet_1m";
        case PlayMode::Blitz_3m_5m:     return "Blitz_3m_5m";
        case PlayMode::Rapid_10m_Arena: return "Rapid_10m_Arena";
        case PlayMode::Analysis:        return "Analysis";
        case PlayMode::Auto:
        default:                        return "Auto";
    }
}

struct PersonalityConfig {
    PlayMode play_mode = PlayMode::Auto;
    int sharpness = 65;          // 0..100 (default 65: Tal x Torch attacking initiative; 50 = neutral)
    int initiative_weight = 200; // 0..200 percent: weight of king pressure and threats in that term
    int sacrifice_contempt = 50; // 0..100: how readily material is given up for king pressure
    int contempt  = 0;           // -100..100 (default 0: a grinder takes a fair draw)
    bool use_trm_bus = true;
};

// Share of N at which a flexible movetime sets its usual think, so that the average comes out near N.
constexpr double FLEX_BASE = 0.70;

struct TimeBudget {
    int64_t soft_ms = 0;     // the usual think
    int64_t hard_ms = 0;     // never more, however critical the move
    int64_t floor_ms = 0;    // never less, however obvious the move
    bool    use_time = false;
    bool    exact = false;   // a plain movetime: think exactly that long
    PlayMode effective_mode = PlayMode::Blitz_3m_5m;
};

inline PlayMode resolve_effective_mode(PlayMode configured, int64_t time_ms, int64_t inc_ms) {
    if (configured != PlayMode::Auto) return configured;
    int64_t est_total = time_ms + 30 * inc_ms;
    if (est_total <= 95000)  return PlayMode::Bullet_1m;
    if (est_total <= 450000) return PlayMode::Blitz_3m_5m;
    return PlayMode::Rapid_10m_Arena;
}

inline TimeBudget compute_time_budget(
    PlayMode configured_mode,
    int64_t rem_time_ms,
    int64_t inc_ms,
    int movestogo,
    int game_phase,
    int sharpness,
    int game_ply,
    bool ponder
) {
    TimeBudget tb{};
    tb.use_time = true;

    constexpr int64_t MOVE_OVERHEAD_MS = 15;
    int64_t safe_rem = std::max<int64_t>(5, rem_time_ms - MOVE_OVERHEAD_MS);
    tb.effective_mode = resolve_effective_mode(configured_mode, safe_rem, inc_ms);

    if (tb.effective_mode == PlayMode::Analysis) {
        tb.soft_ms = safe_rem;
        tb.hard_ms = safe_rem;
        return tb;
    }

    // The clock is shared out over this many moves: about 24 with ten minutes left, 30 with three, 35 with one.
    double moves = 0;
    switch (configured_mode) {
        case PlayMode::Bullet_1m:       moves = 35; break;
        case PlayMode::Blitz_3m_5m:     moves = 30; break;
        case PlayMode::Rapid_10m_Arena: moves = 24; break;
        default: moves = std::clamp(24 + 3.4 * std::log2(600000.0 / (safe_rem + 30.0 * inc_ms)), 21.0, 46.0);
    }
    if (movestogo > 0) moves = std::min(moves, movestogo + 1.0);

    // Invest slightly more time in complex middlegames (game_phase 14..22) and sharp personalities
    double phase_mult = (game_phase >= 10 && game_phase <= 22) ? 1.12 : 0.94;
    double sharp_mult = 0.95 + 0.0015 * std::clamp(sharpness, 0, 100);

    // The first moves are the least in need of deep thought: start at 30% and reach full by move 10.
    double opening_mult = std::min(1.0, 0.30 + 0.035 * std::max(0, game_ply));

    const double base_soft = (safe_rem / moves + 0.75 * inc_ms) * phase_mult * sharp_mult * opening_mult * (ponder ? 1.15 : 1.0);

    // One move may take a sixth of what is left (plus 75% of increment when clock is low, never exceeding 75% of remaining time).
    const int64_t base_cap = static_cast<int64_t>(safe_rem * (movestogo == 1 ? 0.75 : 0.17));
    const int64_t inc_cap  = base_cap + static_cast<int64_t>(std::max<int64_t>(0, inc_ms) * 0.75);
    const int64_t max_allowed = std::max<int64_t>(5, std::min<int64_t>(static_cast<int64_t>(safe_rem * 0.75), inc_cap));
    tb.soft_ms = std::clamp<int64_t>(static_cast<int64_t>(base_soft), 3, max_allowed);
    tb.hard_ms = std::clamp<int64_t>(static_cast<int64_t>(tb.soft_ms * 4.5), tb.soft_ms, max_allowed);
    return tb;
}

// "go movetime N": exactly N, or with Flexible Movetime about N: 0.3 N for an obvious move, up to 3 N for a critical one.
inline TimeBudget movetime_budget(int64_t movetime, int64_t overhead, bool flexible) {
    TimeBudget tb{};
    tb.use_time = true;
    tb.effective_mode = PlayMode::Analysis;
    const auto less_lag = [&](int64_t ms) { return std::max<int64_t>(1, ms - std::min(overhead, ms / 10)); };  // reserve for I/O lag
    tb.exact = !flexible;
    tb.soft_ms = flexible ? std::max<int64_t>(1, static_cast<int64_t>(movetime * FLEX_BASE)) : less_lag(movetime);
    tb.hard_ms = flexible ? less_lag(3 * movetime) : tb.soft_ms;
    tb.floor_ms = flexible ? 3 * movetime / 10 : 0;
    return tb;
}

// What the search knows about its own choice after each finished depth.
struct ThinkSignals {
    int    depth = 0;
    int    legal_moves = 2;
    int    stability = 0;       // finished depths in a row with the same best move
    double changes = 0;         // recent changes of the best move, fading
    int    drop_cp = 0;         // how far the score fell, against the last depth or our last move
    int    score_cp = 0;
    int    mate_plies = 0;      // length of the mate it sees, 0 = none
    double effort = 0.6;        // share of the work spent on the best move: near 1 = no rival, below 0.5 = a close one
    double brain = 1.0;         // the TRM's opinion on how complex the position is
};

// How many usual thinks this move deserves: well below 1 = obvious, above 1.5 = critical.
inline double think_factor(const ThinkSignals& s) {
    if (s.legal_moves <= 1) return 0.1;
    if (s.mate_plies > 0 && s.depth > s.mate_plies + 4) return 0.2;
    double f = std::clamp(s.brain, 0.70, 1.75);
    f *= 1.30 - 0.055 * std::min(s.stability, 9);
    f *= 1.0 + 0.35 * s.changes;
    f *= std::clamp(1.60 - 0.95 * s.effort, 0.65, 1.45);
    f *= 1.0 + 0.6 * std::clamp(s.drop_cp, 0, 60) / 60.0;
    if (s.stability >= 8 && s.effort > 0.92 && s.drop_cp < 10) f *= 0.65;       // nothing left to find out
    // A lost game will not last long enough to use the clock later; a won one needs less.
    if (s.score_cp < -100) f *= 1.0 + 0.5 * std::min(1.0, (-s.score_cp - 100) / 500.0);
    else if (s.score_cp > 700) f *= 0.80;
    return f;
}

// The think, in ms of our own time, that `factor` stands for. `pondered` = ms already thought on the opponent's time:
// three quarters of it count, but a critical move still gets some seconds of its own.
inline int64_t think_target_ms(const TimeBudget& tb, double factor, int64_t pondered) {
    const int64_t target = std::clamp<int64_t>(static_cast<int64_t>(tb.soft_ms * factor), std::max<int64_t>(2, tb.floor_ms), tb.hard_ms);
    if (pondered <= 0) return target;
    const int64_t own = static_cast<int64_t>(tb.soft_ms * std::clamp(0.05 + 0.5 * (factor - 0.9), 0.05, 0.9));
    return std::clamp(target - pondered * 3 / 4, std::min(own, target), target);
}

// Dynamic Contempt draw score from side-to-move's perspective.
inline int contempt_draw_score(int stm, int root_stm, int contempt, int sharpness, int game_phase) {
    int raw = contempt + (sharpness - 50) / 4;
    // Taper contempt down in low-material endgames so genuinely drawn endgames aren't overpushed blindly
    int scaled = (raw * std::clamp(game_phase + 4, 4, 24)) / 24;
    scaled = std::clamp(scaled, -120, 120);
    return (stm == root_stm) ? -scaled : +scaled;
}

}  // namespace arkis
