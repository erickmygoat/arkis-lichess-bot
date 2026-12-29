# ARKIS 2 - C++20 UCI chess engine (no external dependencies)
# Legacy CUDA/MCTS build kept for reference in legacy_cuda/CMakeLists.legacy_cuda.txt
cmake_minimum_required(VERSION 3.20)
project(arkis_engine LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

add_executable(arkis_engine
  src/main.cpp src/search.cpp src/position.cpp src/movegen.cpp
  src/bitboard.cpp src/nnue_simd.cpp)
target_include_directories(arkis_engine PRIVATE src)

# ARKIS_NATIVE=ON tunes for this CPU; OFF builds a portable AVX2+BMI2 binary (for CCRL testers, Colab, Kaggle).
option(ARKIS_NATIVE "Optimise for the build machine's CPU" ON)
if(MSVC)
  target_compile_options(arkis_engine PRIVATE /O2 /arch:AVX2 /W4)
else()
  if(ARKIS_NATIVE)
    target_compile_options(arkis_engine PRIVATE -march=native)
  else()
    target_compile_options(arkis_engine PRIVATE -mavx2 -mbmi -mbmi2 -mpopcnt -mfma)
  endif()
  target_compile_options(arkis_engine PRIVATE -O3 -Wall -Wextra)
  if(MINGW)
    # Self-contained .exe: no libstdc++/winpthread DLLs needed next to it.
    target_link_options(arkis_engine PRIVATE -static -static-libgcc -static-libstdc++)
  endif()
endif()
find_package(Threads REQUIRED)
target_link_libraries(arkis_engine PRIVATE Threads::Threads)
