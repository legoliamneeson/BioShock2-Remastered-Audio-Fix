# BioShock 2 Remastered Audio Fix (`dsound.dll`)

Runtime in-memory audio fix for **BioShock 2 Remastered** (`Build\Final\Bioshock2HD.exe`). No game files are modified.

## v1.4.0 — Zero-Latency Steam Audio 4.8.1 & Dolby Atmos Stream Hardening

- **Zero-Latency Steam Audio 4.8.1 (`OutputMode=SteamHRTF`):** Direct 256-frame block fast path (0 ms added FIFO delay), thread-safe voice reset on slot reuse, NaN/Inf auto-recovery, AVX2 SIMD, smoothstep near-field blend (`0.25..0.75` m), spherical head-turn smoothing, 64 voice slots, calibrated MIT KEMAR diffuse-field air-shelf (`SteamHRTFAirShelf=1`), and linked master stereo limiter + C1-continuous soft clip (eliminating the `tanh(0.95)` cliff pop).
- **Hardened Windows Spatial Audio (`spatial_atmos.c`):** MMCSS `Pro Audio` scheduling + SSE FTZ/DAZ, automatic stream recovery on `AUDCLNT_E_DEVICE_INVALIDATED` / `SPTLAUDCLNT_E_RESOURCES_INVALIDATED` with instant FMOD unmuting, `IsActive()` checks, thread-safe `pending_reset`, 30 ms FMOD-aligned priming, 2nd-order Butterworth 350 Hz HPF overhead ambience, linked 8-ch bed & 4-ch overhead limiters, unit-sphere Home Theater positioning + below-floor elevation clamp, and optional `DynamicGainDb`/`BedGainDb`/`TurnSmoothingMs` controls.
- **BioShock 2 Fixes:** Fixed `ReverbFix` INI fallback default (`1`) and preserved initial `ChannelGroup` gain in `playSound` 3D slot acquisition.

[Mix settings and routing](Mix-notes.md) cover smoother turns, height ambience, center recovery and the 72-voice pool. To build the 32-bit proxy, run `build_clang.bat` from an x86 Visual Studio developer prompt with Clang and the Windows SDK installed.

## Features
- **Surround & Dolby Atmos Rear-Bleed Fix (`SurroundFrontFix=1`):** Keeps 2D sounds strictly on Front Left/Right and snaps player-origin 3D sounds (`dist < 45`, like your Rivet Gun/Drill/Shotgun) forward so gunshots never bleed into rear speakers in 5.1 / 7.1 / Atmos.
- **Windows Spatial Audio / Dolby Atmos 3D Objects (`SpatialAtmos=1`):** Routes up to 16 simultaneous 3D mono sounds as real `(x, y, z)` dynamic Atmos objects (with vertical height for up-firing soundbar/AVR drivers) plus a 7.1 static bed. Auto-falls back to normal FMOD 7.1 if Windows Spatial Sound isn't active.
- **Per-Source 3D Spherical HRTF (`HRTF=1`):** Woodworth ITD + Brown-Duda head-shadow ILD + KEMAR vertical elevation cues for headphones.
- **Reverb Persistence Fix (`ReverbFix=1`):** Hooks `fmod_event.dll` (`EventSystem::setReverbProperties`) to prevent room reverb from getting wiped/stuck off after opening pause/map menus or vending machines.
- **Quiet-Guns Boost & Channel Cap Bump (`WeaponBoost`, `MinChannels=256`):** Optional weapon-category volume boost and bumped virtual channel count to prevent audio dropouts in heavy Big Daddy fights.

## Installation
1. Copy `dsound.dll` (and optionally `Bioshock2AudioFix.ini`) into `BioShock 2 Remastered\Build\Final\` alongside `Bioshock2HD.exe`.
2. Edit `Bioshock2AudioFix.ini` to choose your mode (`SpatialAtmos=1` for Dolby Atmos soundbars/AVRs, `HRTF=1` for headphones, or leave both `0` for standard 5.1/7.1 with `SurroundFrontFix=1`).
3. To uninstall, delete `dsound.dll`.
