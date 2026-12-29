// ARKIS 2 - UCI front end
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>
#include "bitboard.h"
#include "movegen.h"
#include "nnue_simd.h"
#include "position.h"
#include "params.h"
#include "search.h"

using namespace arkis;

namespace {

constexpr const char* ENGINE_NAME = "ARKIS 2";

// Fixed positions for `bench`: node count doubles as a deterministic build signature.
const char* BENCH_FENS[] = {
    "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1",
    "r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1",
    "8/2p5/3p4/KP5r/1R3p1k/8/4P1P1/8 w - - 0 1",
    "r3k2r/Pppp1ppp/1b3nbN/nP6/BBP1P3/q4N2/Pp1P2PP/R2Q1RK1 w kq - 0 1",
    "rnbq1k1r/pp1Pbppp/2p5/8/2B5/8/PPP1NnPP/RNBQK2R w KQ - 1 8",
    "r4rk1/1pp1qppp/p1np1n2/2b1p1B1/2B1P1b1/P1NP1N2/1PP1QPPP/R4RK1 w - - 0 10",
    "r1bq1rk1/pp2bppp/2n1pn2/3p4/2PP4/2N1PN2/PP1B1PPP/R2QKB1R w KQ - 0 8",
    "2r3k1/pp3ppp/4p3/3pP3/3P2Q1/2q5/P4PPP/5RK1 b - - 0 24",
    "r1b2rk1/2q1bppp/p2p1n2/np2p3/3PP3/5N1P/PPBN1PP1/R1BQR1K1 b - - 0 13",
    "6k1/5pp1/7p/8/2R5/6P1/r4P1P/6K1 w - - 0 40",
    "8/8/4k3/3p4/3P4/4K3/8/8 w - - 0 1",
    "r2qr1k1/1p1b1pp1/p1np1n1p/2p1p3/4P3/2PP1NNP/PP1Q1PP1/R3R1K1 w - - 0 16",
};

void print_board(const Position& pos) {
    static const char* glyph = "PNBRQKpnbrqk.";
    std::ostringstream o;
    o << "\n +---+---+---+---+---+---+---+---+\n";
    for (int r = 7; r >= 0; --r) {
        for (int f = 0; f < 8; ++f) o << " | " << glyph[pos.piece_on(make_sq(f, r))];
        o << " | " << (r + 1) << "\n +---+---+---+---+---+---+---+---+\n";
    }
    o << "   a   b   c   d   e   f   g   h\n\nFen: " << pos.fen() << "\nKey: " << std::hex << std::uppercase
      << std::setw(16) << std::setfill('0') << pos.key() << std::dec << "\n";
    std::cout << o.str() << std::flush;
}

// Returns why the position can't be played (the board is then the start position), nullptr if all is well.
const char* cmd_position(Position& pos, std::istringstream& is) {
    std::string token, fen;
    is >> token;
    if (token == "startpos") {
        fen = STARTPOS_FEN;
        is >> token;  // optional "moves"
    } else if (token == "fen") {
        while (is >> token && token != "moves") fen += token + " ";
    } else {
        return nullptr;
    }
    pos.set_fen(fen);
    if (const char* why = pos.problem()) {  // searching it would capture a king: refuse instead of crashing
        std::cout << "info string illegal position: " << why << std::endl;
        pos.set_startpos();
        return why;
    }
    while (is >> token) {
        const Move m = pos.parse_uci_move(token);
        if (m == MOVE_NONE) {
            std::cout << "info string illegal move in position command: " << token << std::endl;
            break;
        }
        pos.do_move(m);
    }
    return nullptr;
}

void cmd_go(Engine& engine, const Position& pos, std::istringstream& is) {
    SearchLimits lim;
    std::string token;
    while (is >> token) {
        if (token == "wtime" || token == "btime") {
            // A clock that ran out can arrive as 0 or below: that means "move now", while -1 is our "no clock".
            int64_t ms = 0;
            is >> ms;
            lim.time[token == "wtime" ? WHITE : BLACK] = std::max<int64_t>(0, ms);
        }
        else if (token == "winc") is >> lim.inc[WHITE];
        else if (token == "binc") is >> lim.inc[BLACK];
        else if (token == "movestogo") is >> lim.movestogo;
        else if (token == "depth") is >> lim.depth;
        else if (token == "nodes") is >> lim.nodes;
        else if (token == "movetime") {
            is >> lim.movetime;
            lim.movetime = std::max<decltype(lim.movetime)>(1, lim.movetime);
        }
        else if (token == "infinite") lim.infinite = true;
        else if (token == "ponder") lim.ponder = true;
        else if (token == "perft") {
            int d = 1;
            is >> d;
            Position p = pos;
            auto t0 = std::chrono::steady_clock::now();
            uint64_t total = 0;
            MoveList ml;
            generate_legal(p, ml);
            for (Move m : ml) {
                p.do_move(m);
                const uint64_t n = d > 1 ? perft(p, d - 1) : 1;
                p.undo_move(m);
                total += n;
                std::cout << move_to_uci(m) << ": " << n << "\n";
            }
            const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            std::cout << "\nNodes searched: " << total << "\nnps " << uint64_t(total / std::max(s, 1e-9)) << "\n" << std::endl;
            return;
        } else if (token == "searchmoves") {
            while (is >> token) {
                const Move m = pos.parse_uci_move(token);
                if (m != MOVE_NONE) lim.searchmoves.push_back(m);
            }
        }
    }
    // Only one clock given: play both sides by it rather than without a limit.
    for (int c : {WHITE, BLACK})
        if (lim.time[c] < 0) lim.time[c] = lim.time[c ^ 1];
    // A bare "go" means analyse until told to stop; a bare "go ponder" until the ponderhit.
    if (!lim.ponder && lim.time[WHITE] < 0 && lim.time[BLACK] < 0 && !lim.depth && !lim.nodes && !lim.movetime) lim.infinite = true;
    engine.go(pos, lim);
}

void cmd_setoption(Engine& engine, std::istringstream& is) {
    std::string token, name, value;
    is >> token;  // "name"
    while (is >> token && token != "value") name += (name.empty() ? "" : " ") + token;
    while (is >> token) value += (value.empty() ? "" : " ") + token;
    auto num = [&](int lo, int hi) { return std::clamp(std::stoi(value), lo, hi); };

    EngineOptions& o = engine.options;
    try {
        if (name == "Hash") o.hash_mb = num(1, 65536);
        else if (name == "Threads") o.threads = num(1, 256);
        else if (name == "Familiar Scores") o.familiar_scores = (value == "true");
        else if (name == "MultiPV") o.multipv = num(1, 64);
        else if (name == "Move Overhead") o.move_overhead_ms = num(0, 5000);
        else if (name == "Flexible Movetime") o.flexible_movetime = value == "true";
        else if (name == "PlayMode") o.personality.play_mode = parse_play_mode(value);
        else if (name == "Sharpness") o.personality.sharpness = num(0, 100);
        else if (name == "InitiativeWeight") o.personality.initiative_weight = num(0, 200);
        else if (name == "SacrificeContempt") o.personality.sacrifice_contempt = num(0, 100);
        else if (name == "Contempt") o.personality.contempt = num(-100, 100);
        else if (name == "UseTRMBus") o.personality.use_trm_bus = (value == "true");
        else if (int* p = tune::find(name)) { *p = num(-1000000, 1000000); engine.fill_reductions(); return; }
        else if (name == "Clear Hash") { engine.new_game(); return; }
        else if (name == "EvalFile") {
            if (!value.empty() && value != "<empty>") {
                engine.stop();  // never swap the net under a running search...
                engine.wait();
                const bool ok = nnue::load_nnue(value);
                engine.new_game();  // ...and drop everything the old net had computed
                std::cout << "info string EvalFile " << value << (ok ? " loaded" : " FAILED to load, keeping current net") << std::endl;
            }
            return;
        } else if (name == "Ponder") {
            o.ponder = value == "true";
        } else {
            std::cout << "info string unknown option: " << name << std::endl;
            return;
        }
    } catch (const std::exception&) {
        std::cout << "info string bad value for option " << name << ": " << value << std::endl;
        return;
    }
    if (!engine.searching()) engine.apply_options();
}

void cmd_bench(int depth) {
    Engine engine;
    engine.silent = true;
    engine.options.hash_mb = 16;
    engine.options.personality.use_trm_bus = false;
    engine.apply_options();
    uint64_t nodes = 0;
    auto t0 = std::chrono::steady_clock::now();
    for (const char* fen : BENCH_FENS) {
        engine.new_game();
        Position p(fen);
        const SearchResult r = engine.search_sync(p, depth);
        nodes += r.nodes;
        std::cout << std::left << std::setw(78) << fen << " " << move_to_uci(r.best) << " " << score_to_uci(r.score)
                  << " nodes " << r.nodes << "\n";
    }
    const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::cout << "\n" << nodes << " nodes " << uint64_t(nodes / std::max(s, 1e-9)) << " nps" << std::endl;
}

void cmd_eval(const Position& pos) {
    nnue::EvalState es;
    const int cp = es.evaluate(pos, 0);
    const nnue::WDLProbs wdl = nnue::eval_to_wdl(cp, pos.game_phase());
    std::cout << std::fixed << std::setprecision(4) << "{\"fen\":\"" << pos.fen() << "\",\"eval_cp\":" << cp
              << ",\"wdl\":[" << wdl.w << "," << wdl.d << "," << wdl.l << "],\"sharpness\":" << es.compute_sharpness(pos)
              << ",\"phase\":" << pos.game_phase() << ",\"external_net\":" << (nnue::is_external_nnue_loaded() ? "true" : "false")
              << "}" << std::defaultfloat << std::endl;
}

}  // namespace

int main(int argc, char** argv) {
    init_bitboards();
    init_zobrist();
    nnue::init_nnue();

    // A trained net sitting next to the executable (arkis_engine[.exe] + arkis_engine.nnue) is used
    // automatically, so tools that just launch the engine (the arena's self-play and matches) can
    // run different nets side by side. ARKIS_EVALFILE overrides it.
    if (const char* env = std::getenv("ARKIS_EVALFILE"); env && *env) {
        nnue::load_nnue(env);
    } else if (argc >= 1) {
        std::error_code ec;
        std::filesystem::path side = std::filesystem::path(argv[0]).replace_extension(".nnue");
        if (std::filesystem::exists(side, ec)) nnue::load_nnue(side.string());
    }

    // `arkis_engine bench [depth]` for build checks and OpenBench-style signatures.
    if (argc >= 2 && std::string(argv[1]) == "bench") {
        cmd_bench(argc >= 3 ? std::atoi(argv[2]) : 11);
        return 0;
    }

    Engine engine;
    Position pos;
    pos.set_startpos();
    const char* bad_position = nullptr;
    std::string line;

    while (std::getline(std::cin, line)) {
        std::istringstream is(line);
        std::string cmd;
        is >> cmd;
        if (cmd == "uci") {
            std::cout << "id name " << ENGINE_NAME << "\nid author seane\n"
                      << "option name Hash type spin default 64 min 1 max 65536\n"
                      << "option name Threads type spin default 1 min 1 max 256\n"
                      << "option name MultiPV type spin default 1 min 1 max 64\n"
                      << "option name Move Overhead type spin default 30 min 0 max 5000\n"
                      << "option name Ponder type check default false\n"
                      << "option name Flexible Movetime type check default false\n"
                      << "option name PlayMode type combo default Auto var Auto var Bullet_1m var Blitz_3m_5m var Rapid_10m_Arena var Analysis\n"
                      << "option name Sharpness type spin default 65 min 0 max 100\n"
                      << "option name InitiativeWeight type spin default 200 min 0 max 200\n"
                      << "option name SacrificeContempt type spin default 50 min 0 max 100\n"
                      << "option name Contempt type spin default 25 min -100 max 100\n"
                      << "option name UseTRMBus type check default true\n"
                      << "option name Familiar Scores type check default false\n"
                      << "option name EvalFile type string default <empty>\n"
                      << "option name Clear Hash type button\n"
                      << "uciok" << std::endl;
        } else if (cmd == "isready") {
            if (!engine.searching()) engine.apply_options();
            engine.emit("readyok");  // same lock as search output, so lines never interleave
        } else if (cmd == "setoption") {
            cmd_setoption(engine, is);
        } else if (cmd == "ucinewgame") {
            engine.new_game();
        } else if (cmd == "position") {
            bad_position = cmd_position(pos, is);  // the running search owns its own copy of the board
        } else if (cmd == "go") {
            if (bad_position) {
                engine.stop();
                engine.wait();
                engine.emit(std::string("info string no move: illegal position, ") + bad_position);
                engine.emit("bestmove 0000");
            } else {
                cmd_go(engine, pos, is);
            }
        } else if (cmd == "stop") {
            engine.stop();
            engine.wait();
        } else if (cmd == "ponderhit") {
            engine.ponderhit();
        } else if (cmd == "quit") {
            break;
        } else if (cmd == "d") {
            print_board(pos);
        } else if (cmd == "eval") {
            cmd_eval(pos);
        } else if (cmd == "features") {  // NNUE input indices, side to move first (trainer cross-check)
            std::ostringstream o;
            o << "features";
            for (int persp : {pos.side_to_move(), pos.side_to_move() ^ 1}) {
                o << " |";
                for (int f : nnue::active_features(pos, persp)) o << ' ' << f;
            }
            std::cout << o.str() << std::endl;
        } else if (cmd == "params") {
            std::cout << tune::list() << "paramsok" << std::endl;
        } else if (cmd == "bench") {
            int d = 11;
            is >> d;
            cmd_bench(d);
        } else if (cmd == "perft") {
            std::istringstream ps("perft " + line.substr(line.find("perft") + 5));
            cmd_go(engine, pos, ps);
        } else if (!cmd.empty()) {
            std::cout << "info string unknown command: " << cmd << std::endl;
        }
    }
    engine.stop();
    engine.wait();
    return 0;
}
