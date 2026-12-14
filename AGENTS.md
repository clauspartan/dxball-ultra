# Working on DX-Ball Ultra

DX-Ball Ultra is a modernized fork of `N0zoM1z0/dx-ball` (reconstructed English
DX-Ball v1.07) adding a native **Direct3D 11 + DXGI Flip-Model** backend,
**hardware VSync**, **60 Hz fixed-timestep physics**, and **high-refresh-rate
(240Hz+) sub-pixel interpolated rendering** on Windows.

## Repository layout & boundaries

- **Keep upstream `src/` untouched** whenever possible. All 270 reconstructed
  DX-Ball v1.07 functions live directly in `src/` and remain compatible with
  `upstream` (`N0zoM1z0/dx-ball`).
- Put all DX-Ball Ultra platform, renderer, timing, and interpolation code in
  `src/ultra/` and wire it through the `dxball_ultra` target in
  `CMakeLists.txt`.
- **Never commit copyrighted game assets or binaries.** Keep `game/` (original
  `.pcx`, `.sbk`, `.wav`, `.mds`, `.bds`, `DXBALL.EXE`), `original/`, `build/`,
  `*.exe`, and `*.dll` gitignored and untracked.

## Build & verification (Windows)

- Build the 32-bit (`i686`) Windows executable with **LLVM-MinGW (UCRT)**,
  **CMake**, and **Ninja**:
  ```powershell
  cmake -S . -B build/ultra -G Ninja `
    -DCMAKE_C_COMPILER=i686-w64-mingw32-clang.exe `
    -DCMAKE_CXX_COMPILER=i686-w64-mingw32-clang++.exe `
    -DCMAKE_BUILD_TYPE=Release
  cmake --build build/ultra --target dxball_ultra --parallel 1
  ```
- Keep `dxball_ultra.exe` statically linked (`-static`) with zero `ddraw.dll`
  or third-party runtime DLL dependencies—only built-in Windows system DLLs
  (`d3d11.dll`, `dsound.dll`, `winmm.dll`, `user32.dll`, `gdi32.dll`, UCRT).
- After rebuilding, copy `build/ultra/dxball_ultra.exe` to
  `game/dxball_ultra.exe` (when local assets are present) and smoke-test
  startup cleanly.

## Rendering & gameplay invariants

- Preserve exact **60.000 Hz** simulation pacing (`SIM_DT = 1.0 / 60.0`) so
  ball speeds, bounce geometry, timers, and fades remain faithful to 1996
  DX-Ball v1.07 regardless of monitor refresh rate.
- Keep palette lookups exact on the GPU (point-sampled `R8_UNORM` indices into
  the live 256-entry `RGBA8_UNORM` palette texture) and preserve 4:3 aspect
  ratio scaling and mouse coordinate mapping.
- Maintain latched mouse click handling so short clicks are never dropped
  between 60 Hz ticks on high-refresh-rate displays.

## Git & remotes

- `origin` points to `clauspartan/dxball-ultra`.
- `upstream` points to `N0zoM1z0/dx-ball`.
- Write clear, concise English commit messages describing the change (do not
  use upstream's `gpt-6.1-sol:` prefix).
