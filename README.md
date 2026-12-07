# SplatPC Offline Battle

Standalone native C++ mod for **SplatPC** (Splatoon v288) adding full local offline multiplayer matches against intelligent AI bots — **plug-and-play**, with the **official 900-match trained AI built directly into the mod** so every player gets the exact same AI out of the box :>

---

## Features

- **All 4 Battle Modes**: Turf War, Splat Zones, Tower Control, and Rainmaker across all **16 official stages** (or Random Stage).
- **Flexible Team Formats**: `4v4 Standard` (You + 3 AI vs 4 AI), `3v3 Skirmish`, `2v2 Duo`, `1v1 Duel`, and `1v4 Challenge` (solo vs 4 AI).
- **Built-In Official Trained AI**:
  - Ships with the 900-match self-play + human-hybrid model (`data/offline_battle_learned.bin`) **embedded directly inside `offline_battle.dll` / `.so`**. Everyone shares the exact same AI automatically, with zero extra setup.
- **Next-Level Navigation, Team Roles & Combat**:
  - **Real 3D KCL Walkable NavGrid (48×48) & LOS**: Parses compressed `.szs`/`.kcl` geometry for wall-free A* pathfinding, string-pulled smoothing, ledge/water/pit avoidance, corner-peeking, cover use, grate detection, and wall climbing.
  - **Distinct Player Archetypes**: Teams field a dedicated **Mid Slayer (`MidSkirmisher`)**, **Base Inker → Mid Defender (`TurfPainter`)**, **Flanker**, and **Anchor**.
  - **Wingman & "C'mon! / To Me!" Rally**: One teammate pushes alongside you once you head out; press **D-pad Up ("C'mon! / To Me!")** in-game to call two teammates to your position for 10 seconds.
  - **Splatoon 1 Weapon, Sub & Special Kits**: Class-specific playbooks across 26 curated kits (Shooters, Rollers, Brushes, Chargers, Sloshers, Blasters, Splatlings — excluding TouchPad-only Inkstrike), including Burst Bomb escapes, Bomb Rush, Kraken, Killer Wail, and Inkzooka.
  - **Match Phase & Objective Awareness**: Bots respect the opening `"Ready? GO!"` countdown and freeze on `"GAME!"` / results screens; full Rainmaker, Splat Zones, and Tower Control objective playbooks.
- **UI & Quality-of-Life**:
  - Controller-friendly **Offline Battle Setup Menu** (`ESC → Mods → Offline Battle`, or press **A** in Deca Tower Lobby).
  - **Match Timer Presets**: Default (`3:00` Turf / `5:00` Ranked), `1:30 Blitz`, `2:00 Short`, `3:00 Standard`, and `5:00 Extended`.
  - **Bot Overrides**: Weapon Pool filters (`All`, `Shooters`, `Rollers & Brushes`, `Chargers`, `Sloshers & Blasters`, `Splatlings`, `Mirror Player`), Forced Weapon selector, and custom per-bot names (`bot_name_1`..`bot_name_7`).
  - **Live Match Scoreboard & Early Quit**: Inspect per-player stats or quit cleanly back to Lobby.

---

## Installation

1. Copy `offline_battle.dll` (Windows) or `offline_battle.so` (Linux) into the `mods/` folder next to `Splatoon.exe` / `Splatoon` (or set `RBREW_MODS_DIR`).
2. Launch SplatPC and enter **Deca Tower Lobby** (or press **ESC → Mods → Offline Battle**).
3. Pick your Mode, Bot Difficulty, Stage, Match Options, and press **START BATTLE**.

*(Optional)* The official trained AI is already embedded inside the plugin, so you do **not** need any extra files. Configuration saves to `mods/offline_battle.ini`.

---

## Recording & Sharing Your Games

Recording is enabled by default (`Record My Gameplay`), and **playing matches never overwrites the official bundled AI** — your matches are stored safely in `mods/offline_battle_demos/human_demos.bin` ready to share:

1. **Play matches normally:** Your Slot 0 gameplay is automatically saved to `mods/offline_battle_demos/human_demos.bin`.
2. **Export to share:** Open **AI Training** in the Offline Battle menu and click **Export My Demos** (copies the `.splatdemo` file path to your clipboard!), then click **Open Exports Folder** to grab your `.splatdemo` pack + `.json` summary from `mods/offline_battle_exports/`.
3. **Import community games:** Drop any friend's `.splatdemo` or `.bin` files into `mods/offline_battle_demos/` (duplicates are skipped automatically) and click **Import & Train All Demos** to build a custom local model (`mods/offline_battle_learned.bin`).
4. **Switch back anytime:** Click **Restore Bundled AI** in the AI Training menu to return to the official embedded AI without deleting your recorded demos.

**CLI Tool (`tools/offline_battle_ai_tool.exe`):**
- `offline_battle_ai_tool.exe inspect mods/offline_battle_demos --json report.json`
- `offline_battle_ai_tool.exe merge playerA.splatdemo playerB.splatdemo -o community_pack.splatdemo --json report.json`
- `offline_battle_ai_tool.exe train mods/offline_battle_demos -o mods/offline_battle_learned.bin`

---

## Headless Self-Play Training (Advanced / Contributors)

You can train or benchmark the AI at high tick speed against real Splatoon mechanics using headless `Splatoon-headless.exe` instances (`--headless --fast-tick`):

```powershell
# Resumable multi-stage, multi-mode curriculum trainer (with memory guard & rolling checkpoints)
.\scripts\train_ai_curriculum.ps1 -Workers 2 -BatchMatches 2 -MatchesPerPair 15

# Quick targeted self-play run
.\scripts\train_ai_fast.ps1 -Matches 20 -Ticks 5400 -Rule all -Stage all
```

- Uses momentum Evolution Strategies across Alpha (`champion + sigma*eps`) vs Bravo (`champion - sigma*eps`) with mirrored weapons, updating `mods/offline_battle_learned.bin` and logging metrics to `mods/offline_battle_selfplay.csv`.

---

## Building from Source

Requires CMake 3.18+ and a C++20 compiler (MSVC, LLVM-MinGW, GCC, or Clang):

```powershell
cmake -S . -B build
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
```

The build automatically embeds `data/offline_battle_learned.bin` into the plugin and outputs `build/Release/offline_battle.dll` (or `build/offline_battle.so` on Linux).

### Automatic Releases
Every push to `main` automatically builds Windows + Linux binaries, bumps the SemVer tag from the latest `vX.Y.Z` tag, pushes the new tag, and publishes a GitHub Release (`patch` by default; prefix your commit with `feat:` or include `[minor]` for a minor bump, `[major]`/`BREAKING CHANGE` for a major bump, or `[skip release]` to skip creating a release).

To verify or sync `include/splat_mod_api.h` and `include/splat_cpu_state.h` against a sibling `SplatPC-Splatoon-Native-PC-Port` checkout:

```powershell
cmake -DMODE=check -P scripts/sync_mod_api.cmake
cmake -DMODE=sync -P scripts/sync_mod_api.cmake
```
