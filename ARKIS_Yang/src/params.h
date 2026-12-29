// The search's numbers that games can improve. chess_engine/tools/tune_search.py moves them in a build with
// ARKIS_TUNE; in a normal build they are constants and cost nothing.
#pragma once
#include <string>

// X(name, value, lowest, highest, step). A step is what the tuner tries either way: small, but big enough to matter.
#define ARKIS_PARAMS(X)                  \
    X(RfpMargin, 67, 30, 160, 8)         \
    X(RazorBase, 234, 40, 500, 40)       \
    X(RazorSlope, 296, 100, 500, 30)     \
    X(NullBase, 166, 0, 350, 25)         \
    X(NullSlope, 23, 4, 40, 3)           \
    X(NullR, 4315, 2048, 6144, 256)      \
    X(NullDepth, 352, 180, 520, 25)      \
    X(NullEval, 190, 80, 400, 25)        \
    X(ProbBeta, 207, 90, 350, 18)        \
    X(ProbImproving, 55, 0, 130, 12)     \
    X(LmpBase, 636, 0, 900, 70)          \
    X(LmpSlope, 134, 40, 220, 10)        \
    X(FutBase, 75, 20, 300, 18)         \
    X(FutSlope, 90, 40, 220, 10)        \
    X(HistPrune, 2840, 800, 7000, 400)   \
    X(SeeQuiet, 30, 8, 60, 3)            \
    X(CapFutBase, 250, 60, 500, 30)      \
    X(CapFutSlope, 177, 80, 380, 20)     \
    X(SeeCapture, 95, 30, 180, 9)        \
    X(SingBeta, 76, 16, 160, 8)          \
    X(SingDouble, 25, 2, 60, 4)          \
    X(LmrBase, 95, 0, 180, 9)            \
    X(LmrDiv, 227, 150, 380, 10)         \
    X(LmrHist, 7552, 3000, 18000, 800)   \
    X(LmrCut, 1934, 256, 3840, 200)      \
    X(LmrPv, 1078, 0, 2560, 180)         \
    X(LmrImproving, 1118, 0, 2560, 180)  \
    X(LmrCheck, 484, 0, 2560, 180)      \
    X(LmrCapture, 889, 0, 2560, 180)    \
    X(LmrTtCapture, 1079, 0, 2560, 180)  \
    X(HistSlope, 224, 60, 360, 16)       \
    X(HistBase, 60, 0, 500, 35)         \
    X(HistTop, 1831, 600, 3600, 160)     \
    X(CorrPawn, 126, 16, 300, 18)        \
    X(CorrNonPawn, 98, 8, 180, 12)       \
    X(QsFut, 168, 60, 360, 20)           \
    X(AspBase, 15, 4, 32, 2)

namespace arkis::tune {

#ifdef ARKIS_TUNE
#define ARKIS_X(n, v, lo, hi, s) inline int n = v;
#else
#define ARKIS_X(n, v, lo, hi, s) constexpr int n = v;
#endif
ARKIS_PARAMS(ARKIS_X)
#undef ARKIS_X

inline int* find([[maybe_unused]] const std::string& name) {        // null in a normal build
#ifdef ARKIS_TUNE
#define ARKIS_X(n, v, lo, hi, s) if (name == #n) return &n;
    ARKIS_PARAMS(ARKIS_X)
#undef ARKIS_X
#endif
    return nullptr;
}

inline std::string list() {                                         // "param <name> <value> <lowest> <highest> <step>"
    std::string out;
#define ARKIS_X(n, v, lo, hi, s) out += "param " #n " " + std::to_string(n) + " " #lo " " #hi " " #s "\n";
    ARKIS_PARAMS(ARKIS_X)
#undef ARKIS_X
    return out;
}

}  // namespace arkis::tune
