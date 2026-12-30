# ARKIS_Yin (The Grinder)

C++20 source code and NNUE weights (`frank++_atom.nnue`, shipped as `ARKIS_Yin.nnue`) of **ARKIS_Yin**, the patient, defensive sister of ARKIS_Yang. It has its own net and its own search settings.

## What is its own
- **Tighter pruning for its net** (`src/params.h`): `RfpMargin=50`, `FutBase=47`, `FutSlope=68`, `ProbBeta=189`.
- **Contempt 0**: it takes a fair draw.
- **Endgames**: the 50-move fade follows the real move count, a queen against two minor pieces counts as the win it usually is, and king steps inside a bucket update the net incrementally.
- **Mate scores** are never blurred by reverse futility or razoring.

## Search with many threads
All threads vote on the move, weighted by depth and score; a forced mate found by any thread is kept.

## What has been measured
- The pruning settings against the untuned ones: `+5.2 +/- 19.3 Elo` (400 games, 2+0.02).
- The build before them against the stock engine: `+10.4 +/- 20.3 Elo` (400 games, 2+0.02).
- The newest changes (thread voting, move ordering, endgame and mate fixes) have been checked for crashes, legal moves and false mates, but not yet for strength.

## Build and run
Needs `g++` (C++20) and Python 3, or CMake.

```bash
cd ARKIS_Yin
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release

# or, tuned to this PC:
python build_fast.py --out build/ARKIS_Yin.exe
```

Keep `ARKIS_Yin.nnue` beside the program, under the same name, and it loads by itself. The last command doesn't copy it: put it in `build/` yourself. In a chess GUI set `UseTRMBus = false`.
