# SplatPC Offline Battle

A  native C++ mod for **SplatPC (Splatoon v288)** that adds fully playable offline multiplayer matches against AI-controlled bots.

The mod comes with a built-in AI model trained on 900 self-play and human-hybrid matches. The model is embedded directly into the plugin, so no additional downloads or setup is required.

---

## Features

### Battle Modes & Match Setup

- **All four battle modes:** Turf War, Splat Zones, Tower Control, and Rainmaker.
- **All 16 official stages**, with an option to select a random stage.
- **Multiple team formats:**
  - `4v4 Standard` – You + 3 bots vs. 4 bots
  - `3v3 Skirmish`
  - `2v2 Duo`
  - `1v1 Duel`
  - `1v4 Challenge` – Solo against four bots

### AI & Gameplay

- **Built-in trained AI:** Includes the 900 match trained ai
- **Terrain awareness:** Bots can use cover, peek around corners, detect grates and climb walls.
- **Team roles:** Bots have distinct roles, including Mid Slayer, Turf Painter, Flanker and Anchor.
- **Team coordination:** One teammate can push alongside the player. Using coms two teammates can come to the players position for 10 seconds.

### Menu & Match Options

- **Offline Battle menu:** Accessible through `ESC -> Mods -> Offline Battle` or by pressing `A` in Deca Tower Lobby.
- **Match timer presets:**
  - Default: 3:00 Turf War / 5:00 Ranked
  - 1:30 Blitz
  - 2:00 Short
  - 3:00 Standard
  - 5:00 Extended
- **Weapon restrictions:** Filter bot weapons by category or use `Mirror Player` to match the players weapon.
- **Forced weapons:** Set a specific weapon for bots.
- **Early exit:** Leave a match and return to the lobby cleanly.

---

## Installation

1. Download the appropriate plugin:
   - Windows: `offline_battle.dll`
   - Linux: `offline_battle.so`
2. Place the file in the `mods/` directory next to `Splatoon.exe` / `Splatoon`.
   - Alternatively, set the `RBREW_MODS_DIR` environment variable.
3. Launch SplatPC and enter Deca Tower Lobby.
4. Open `ESC → Mods → Offline Battle` if the setup menu doesn't open automatically.
5. Configure the match and select **START BATTLE**.

The trained AI is already included in the plugin. No additional model files are needed.

Configuration is saved to:

`mods/offline_battle.ini`

---

## Recording & Sharing Matches

Gameplay recording is enabled by default through the `Record My Gameplay` option.

Recorded matches are stored separately from the bundled AI, so playing or recording matches will never overwrite the original model.

### Recording and Exporting

1. Play matches normally. Your Slot 0 gameplay is automatically recorded to:

   `mods/offline_battle_demos/human_demos.bin`

2. Open the **AI Training** section in the Offline Battle menu.
3. Select **Export My Demos** to export your recordings. The resulting `.splatdemo` file path is copied to your clipboard.
4. Select **Open Exports Folder** to access the exported `.splatdemo` files and their `.json` summaries.

### Importing Community Demos

1. Place `.splatdemo` or `.bin` files in:

   `mods/offline_battle_demos/`

2. Open the AI Training menu.
3. Select **Import & Train All Demos** to combine the recordings and train a custom local model.

The resulting model is saved to:

`mods/offline_battle_learned.bin`

Duplicate recordings are skipped automatically.

To switch back to the original bundled model, select **Restore Bundled AI**. Your recorded demos are kept.

### AI Command-Line Tool

The repository includes `tools/offline_battle_ai_tool.exe` for inspecting, merging and training from demo files.

```powershell
# Inspect recorded demos
offline_battle_ai_tool.exe inspect mods/offline_battle_demos --json report.json

# Merge demo files
offline_battle_ai_tool.exe merge playerA.splatdemo playerB.splatdemo -o community_pack.splatdemo --json report.json

# Train a model from recorded demos
offline_battle_ai_tool.exe train mods/offline_battle_demos -o mods/offline_battle_learned.bin
```

## Building from Source

### Requirements

- CMake 3.18 or newer
- A C++20-compatible compiler:
  - MSVC
  - LLVM-MinGW
  - GCC
  - Clang

### Build

```bash
cmake -S . -B build
cmake --build build --config Release --parallel
```

### Run Tests

```bash
ctest --test-dir build -C Release --output-on-failure
```

The build automatically embeds `data/offline_battle_learned.bin` into the plugin.

Build outputs:

- Windows: `build/Release/offline_battle.dll`
- Linux: `build/offline_battle.so`

---
