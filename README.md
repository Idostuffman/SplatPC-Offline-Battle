# SplatPC Offline Battle

Standalone native C++ mod for **SplatPC** (Splatoon v288) adding full local offline multiplayer matches against intelligent AI bots, no network or online matchmaking required :>

---

## Features

- **All 4 Battle Modes**: Turf War, Splat Zones, Tower Control, and Rainmaker across all **16 official stages** (or Random Stage).
- **Flexible Team Formats**: `4v4 Standard` (You + 3 AI vs 4 AI), `3v3 Skirmish`, `2v2 Duo`, `1v1 Duel`, and `1v4 Challenge` (solo vs 4 AI).
- **Next-Level Bot Intelligence**:
  - **Native Stage Collision (KCL) & 3D Line-of-Sight**: Parses compressed `.szs`/`.kcl` geometry for pre-collision wall/ledge/water avoidance, corner-peeking, cover use, grate detection, and wall climbing.
  - **Weapon-Class Combat & Movement**: Class-specific behavior across all 26 curated kits (Shooters, Rollers, Brushes, Chargers, Sloshers, Blasters, Splatlings — excluding TouchPad-only Inkstrike), smart squid swimming, ink management, Super Jumps, and Specials.
  - **Ranked Objective Playbooks**: Barrier popping/carrying/escort in Rainmaker, interior-first zone capture + choke holds in Splat Zones, and deck riding/contesting in Tower Control.
- **UI & Quality-of-Life**:
  - Multi-screen controller-friendly **Offline Battle Setup Menu** (`ESC → Mods → Offline Battle`, or press **A** in Deca Tower Lobby).
  - Cleaned-up Deca Tower Lobby sidebar showing your configured mode, stage, format, difficulty, and timer instead of Nintendo's offline fallback text.
  - **Match Timer Presets**: Default (`3:00` Turf / `5:00` Ranked), `1:30 Blitz`, `2:00 Short`, `3:00 Standard`, and `5:00 Extended`.
  - **Bot Overrides**: Weapon Pool filters (`All`, `Shooters`, `Rollers & Brushes`, `Chargers`, `Sloshers & Blasters`, `Splatlings`, `Mirror Player`), exact Forced Weapon selector, and custom per-bot names (`bot_name_1`..`bot_name_7`).
  - **AI Training & Learning**: Record your own offline match gameplay (`mods/offline_battle_demos/human_demos.bin`), train a lightweight imitation model (`mods/offline_battle_learned.bin`) after each match or on demand via `Train AI Now`, adjust Imitation Strength (`25%`–`100%`), or reset learned data cleanly from the in-game menu.
  - **Live Match Scoreboard & Early Quit**: Inspect live/last-match telemetry per player or end an Offline Battle early to return cleanly to the Lobby.

---

## Installation

1. Copy `offline_battle.dll` (and optional `offline_battle.ini`) into the `mods/` folder next to `Splatoon.exe` / `Splatoon-modapi.exe` (or set `RBREW_MODS_DIR`).
2. Launch SplatPC and enter **Deca Tower Lobby** (or press **ESC -> Mods -> Offline Battle**).
3. Choose your Mode, Bot Difficulty, Stage, Match Options (Format, Timer, Weapon Pool, Overrides), and press **START BATTLE**.

Configuration persists automatically to `mods/offline_battle.ini`, recorded demos save to `mods/offline_battle_demos/human_demos.bin`, exports save to `mods/offline_battle_exports/`, and the trained imitation policy saves to `mods/offline_battle_learned.bin`.

---

## Sharing & Community AI Training

1. **Share your own matches:** In-game open **AI Training & Learning** and click **Export My Demos (.splatdemo)**. Share both generated files from `mods/offline_battle_exports/` (`.splatdemo` binary pack + `.json` summary report).
2. **Train from friends / testers:** Drop any number of `.splatdemo` or `.bin` files into `mods/offline_battle_demos/` (duplicates are automatically skipped) and click **Import & Train All Demos** in-game.
3. **Merge & inspect via CLI:** Use the bundled `tools/offline_battle_ai_tool.exe`:
   - `offline_battle_ai_tool.exe inspect mods/offline_battle_demos --json report.json`
   - `offline_battle_ai_tool.exe merge testerA.splatdemo testerB.splatdemo -o community_pack.splatdemo --json report.json`
   - `offline_battle_ai_tool.exe train mods/offline_battle_demos -o mods/offline_battle_learned.bin`

---

## Building from Source

Requires CMake 3.18+ and a C++20 compiler (MSVC, LLVM-MinGW, GCC, or Clang):

```powershell
cmake -S . -B build
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
```

The built plugin lands at `build/Release/offline_battle.dll` (or `build/offline_battle.so` on Linux).

To verify or sync `include/splat_mod_api.h` and `include/splat_cpu_state.h` against a sibling `SplatPC-Splatoon-Native-PC-Port` checkout:

```powershell
cmake -DMODE=check -P scripts/sync_mod_api.cmake
cmake -DMODE=sync -P scripts/sync_mod_api.cmake
```
