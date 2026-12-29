# ARKIS_Yang (The Magician)

Standalone C++20 source code and NNUE weights (`frank_1_apex_v3_final.nnue`, shipped as `ARKIS_Yang.nnue`) for **ARKIS_Yang**, the attack-first prime engine of ARKIS v2.

## Verified Improvements
- **`fix1_inc` (`src/time_mode.h`)**: Low-clock increment cap (safely uses up to 75% of increment without flagging).
- **`fix2_pool` (`src/search.h`, `src/search.cpp`)**: Persistent CV-parked worker pool (+8.7% NPS, preserves history and Finny tables across moves).
- **`fix5_loudness` (`src/params.h`)**: `RfpMargin=67`, `FutBase=75`, `FutSlope=90`.
- **Match result vs stock:** `+15.6 +/- 18.3 Elo` (`95.3% LOS`, `90W-238D-72L`, `0 TL` at `2+0.02`, 400 games).

## Build & Run
Requires `g++` (C++20) and Python 3 (or CMake).

```bash
cd ARKIS_Yang
python build_fast.py --portable   # AVX2/BMI2/FMA/POPCNT portable build
# or native PGO build tuned for this PC:
python build_fast.py --out build/ARKIS_Yang.exe
```

Place `ARKIS_Yang.nnue` beside `ARKIS_Yang.exe` (same stem) so the engine auto-loads it.

## Recommended UCI Defaults
- **Competitive:** `PlayMode = Auto`, `Sharpness = 65`, `Contempt = 0`
- **Analysis:** `PlayMode = Analysis`, `Sharpness = 50`, `Contempt = 0`
