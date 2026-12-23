# Dequake Studio

**Dequake Studio** is a visual, non-destructive modding suite and gameplay module for **Quake II** (compatible with **Quake II Remastered**, **Q2RTX**, **Q2PRO**, and **Yamagi Quake II**).

It lets you rework original campaign levels, bring in characters from other games in the series, customize NPC behavior, and build full RPG scenarios with branching dialogues, quests, and persistent world state—**without ever modifying a single original game file**.

---

## What You Can Achieve

### Map Viewer & Editor (`Ctrl+1`)
* **3D Level Inspection & Editing:** Fly freely through maps, use the toggleable center crosshair for precise object placement, and switch between the original and modified map in one click (`Ctrl+B`).
* **Non-Destructive Entity Edits:** Add, move (with automatic floor snapping), duplicate, delete, or change classnames, skins, weapons, skies (`sky`), and any entity properties. Everything is saved into a compact override file.
* **Campaign-Wide Remapping:** Use a single global rule table to replace enemy types or items across the entire campaign at once (for example, turning Strogg soldiers into hostile marines for an "Inverse Quake II" mode).
* **3D Logic Graph:** Visualize color-coded links between buttons, triggers, doors, patrol paths, and death targets (`target`, `deathtarget`, `pathtarget`, `team`). Immediately spot broken links before saving, and use the Link Helper to wire up new interactions safely.

### Model Studio (`Ctrl+2`)
* **Unified Asset Library:** Browse and preview characters and weapons directly from your installed copies of **Quake II / Remastered**, **Quake III Arena / Team Arena**, **Quake 4**, and **Return to Castle Wolfenstein** without manually extracting archives.
* **Assembly & Calibration:** Automatically assemble multi-part characters (legs, torso, head, weapon), switch skins, and scale/align any model to match the standard Quake II character hitbox.
* **Ready-to-Use Quake II Export (`Bake to MD2`):** Convert any assembled character into a Quake II-ready actor package with all 8 gameplay animation states (stand, walk, run, attack, 2 pain animations, 2 death animations) and **multi-skin** support—including both original skins and custom faction color tints with live 3D preview.
* **Dialogue Portrait Renderer:** Capture any close-up angle of a character's face with an optional metallic Quake II frame, ready to drop straight into dialogues.

### Dialogue Editor & RPG System (`Ctrl+3`)
* **Flexible NPC Behavior:** Set any monster or actor to **Passive** (peaceful), **Neutral** (fights back only if attacked), **Friendly** (fights Strogg alongside you), or **Hostile**, and optionally mark them as **Immortal**.
* **Visual Branching Dialogues:** Edit dialogue nodes, speaker names, portraits, voice sounds, conditional choices, and in-game actions (granting quests, items, or ammo, changing reputation, switching NPC skins or allegiances, and firing map triggers/doors) with built-in graph validation and live window preview.
* **In-Game RPG Interface:**
  * Full-width bottom dialogue panel with character portrait and a soft world pause (enemies, projectiles, and timers freeze while you read).
  * Full-screen **Quest Log & RPG Inventory** on `F1` with world pause.
  * **Unarmed / Holster Mode (`holster`)** to put away your weapon and crosshair when exploring peaceful areas.
  * **Persistent World Memory:** Flags, variables, quests, RPG inventory, and named NPC states (alive/dead, ally/enemy, current skin, and dialogue stage) carry over across map transitions and quick saves/loads (`F5`/`F9`).

---

## Initial Setup

1. Copy `config/resources.example.json` to `config/resources.json`.
2. Set `workspace_output_dir` to the folder where you want your mod saved, and list your installed game folders under `mounts` (all original game folders are accessed strictly read-only):

```json
{
  "workspace_output_dir": "D:/Mods/MyDequakeMod",
  "mounts": [
    {
      "id": "q2_remaster",
      "path": "C:/Games/Quake II/rerelease/baseq2",
      "kind": "game_dir",
      "read_only": true,
      "auto_mount_archives": [".pak", ".kpf"]
    },
    {
      "id": "q3_arena",
      "path": "C:/Games/Quake III Arena/baseq3",
      "kind": "game_dir",
      "read_only": true,
      "virtual_prefix": "q3/",
      "auto_mount_archives": [".pk3"]
    },
    {
      "id": "q4",
      "path": "C:/Games/Quake 4/q4base",
      "kind": "game_dir",
      "read_only": true,
      "virtual_prefix": "q4/",
      "auto_mount_archives": [".pk4"]
    },
    {
      "id": "rtcw",
      "path": "C:/Games/RTCW/Main",
      "kind": "game_dir",
      "read_only": true,
      "virtual_prefix": "rtcw/",
      "auto_mount_archives": [".pk3"]
    }
  ]
}
```
*(Only include the games you actually own and want to use. Your `workspace_output_dir` is mounted automatically with top priority.)*

3. Launch `dequake_studio.exe`—it will automatically load `config/resources.json` and populate your maps and models.

---

## Step-by-Step Recipes

### Recipe 1: "Inverse Quake II" — Campaign-Wide Enemy Swap
Goal: Replace Strogg soldiers across the entire campaign with hostile human marines.

1. In **Map Viewer** (`Ctrl+1`), open `maps/base1.bsp`.
2. Click **Remap...** on the toolbar (or press `Ctrl+R`).
3. Add replacement rules:
   * `monster_soldier_light` → `misc_actor_male`, disposition **Hostile**
   * `monster_soldier` → `misc_actor_female`, disposition **Hostile**
   * `monster_soldier_ss` → `misc_actor_cyborg`, disposition **Hostile**
4. Click **OK**—Dequake Studio saves `remap_rules.json` to your mod folder and updates the 3D scene immediately.
5. Press `Ctrl+B` at any time to compare the original and modified layouts. When you launch the game, these rules apply automatically to every map.

---

### Recipe 2: Porting a Character from Quake III, Quake 4, or RTCW (with Multi-Skins)
Goal: Bring a soldier or scientist from another game into Quake II with multiple faction skins.

1. Switch to **Model Studio** (`Ctrl+2`) and make sure **Auto-Assemble** is checked.
2. Find a character in the left list (e.g., `q3/models/players/sarge/lower.md3`, `rtcw/models/players/deathshead1/body.mds`, or a marine from `q4/`) and double-click it. Body, head, and default skin assemble automatically. Optionally attach a weapon in the **Weapon** slot.
3. Open the **Bake / Export** tab on the right:
   * Enter a short **Actor ID** (e.g., `rtcw_officer`).
   * Click **Auto-Fit Q2 Box** to match the Quake II character height and floor alignment.
   * Click **Auto-Fill Clips** to map all 8 animation states and their playback speeds.
   * Preview each animation using the `▶` buttons.
4. *(Optional)* Add extra skins in **Multi-Skin Variants**:
   * **+ Capture Skin** saves the currently selected skin from the **Assembly** tab as variant `#1`.
   * **+ Tint...** creates color-graded faction variants (red guard, blue officer, medic, etc.) with live 3D preview.
5. Click **Bake to MD2...** and choose your mod folder.
6. Switch back to **Map Viewer** (`Ctrl+1`)—the new `misc_actor_rtcw_officer` class is immediately available in **+ Add Here** and **Remap...**, and you can pick its **Baked Skin** (`0`, `1`, `2`...) directly in the **Entity Inspector**.

---

### Recipe 3: Creating a Story NPC with Portrait, Dialogue, and Quest
Goal: Place a peaceful NPC near the level start who gives you a quest, opens a locked door, or joins your squad.

1. In **Model Studio** (`Ctrl+2`), frame the character's face in the 3D viewport, open **Bake / Export**, and click **Render Portrait...**:
   * Keep `64 x 64` and **Add Quake II metallic frame** enabled.
   * Set **Portrait ID** (e.g., `vance`) and save to your mod folder. This creates the portrait and ensures the dialogue panel texture is present.
2. In **Map Viewer** (`Ctrl+1`), aim the center crosshair at the floor where you want the NPC, open the **Patch** tab in **Entity Inspector**, pick the character class, and click **+ Add Here**.
3. Select the newly placed NPC and configure it in **Entity Inspector**:
   * **NPC:** `Passive` (or `Neutral`), optionally check **Immortal**.
   * **NPC ID:** `corp_vance` (unique persistent identifier).
   * Click **+New** next to **Dialogue:**—this creates `dialogues/corp_vance.dlg.json`, assigns it to the NPC, and opens it in the **Dialogue Editor** (`Ctrl+3`).
4. In **Dialogue Editor** (`Ctrl+3`):
   * Select `dequake/portraits/vance` in **Portrait** (a thumbnail preview appears immediately).
   * Set **Speaker** to the display name you want shown in-game (e.g., `Corp. Vance`).
   * Write the NPC's lines and player choices.
   * Click **Actions...** on a choice to add effects such as:
     * `set_quest` — adds or updates an entry in the `F1` Quest Log;
     * `fire_target` — opens a door or triggers a map event by `targetname`;
     * `set_disposition` (`friendly` / `hostile`) — turns the NPC into an ally or enemy;
     * `set_skin` — swaps the NPC's skin mid-conversation;
     * `set_node` — sets which greeting node the NPC will use next time you talk;
     * `give_q2_item` — gives the player weapons, ammo, or health.
   * Check **Graph Validation** for any broken links and press `Ctrl+S`.
5. Return to **Map Viewer** (`Ctrl+1`) and press `Ctrl+S` to save the map override.

---

### Recipe 4: Dynamic World & Conditional Spawns
Goal: Make an NPC, squad, or item appear on a map only when specific story conditions are met.

1. Set flags, variables, or quests through dialogue actions (or console commands), for example:
   * `set_flag`: `power_restored = true`
   * `set_var`: `rep_marines = 10`
2. In **Map Viewer**, select any entity and enter an expression in **Spawn If** (`dequake_spawn_if`):
   * `flag:power_restored` — spawns only if the flag is true.
   * `flag:power_restored && !npc_dead:corp_vance` — spawns only if the flag is true and Corp. Vance is alive.
   * `var:rep_marines >= 10 || item:vip_pass > 0` — checks numeric reputation or RPG inventory items.
   * `quest:q_reactor >= 2` — checks quest stage.
3. Supported prefixes: `flag:`, `var:`, `item:`, `quest:`, `quest_status:`, `npc_dead:`, `npc_disp:`. Supported operators: `&&`, `||`, `!`, `()`, `==`, `!=`, `>=`, `<=`, `>`, `<`.

---

### Recipe 5: Safe Map Editing Without Breaking Level Scripts
Goal: Reposition enemies or wire up new doors without breaking map progression.

1. Select an enemy or door on the map—with **Links: Selected** active, all incoming and outgoing logic connections appear in 3D.
2. In **Entity Inspector → Links**, double-click any entry to fly straight to the connected trigger or target.
3. If you delete an enemy that opens a door on death (`deathtarget`), either move that `deathtarget` to another enemy or trigger the door from a dialogue action (`fire_target`).
4. To connect two new objects, use **Link Helper** on the **Links** tab: click **New ID** to generate a unique channel name, then apply it as `targetname` on the receiver and `target` on the activator.

---

## Mod Folder Structure

A finished mod is a standard Quake II mod directory placed next to `baseq2` (for example, `dequake/`):

```text
dequake/
├── game_x64.dll                         # Game library for Quake II Remastered
│   (or gamex86_64.dll / game.dll)       # (for Q2RTX/Q2PRO or Yamagi Quake II)
├── remap_rules.json                     # [Optional] Campaign-wide entity replacement rules
├── maps/
│   ├── base1.override.json              # Per-map entity overrides (matches the .bsp name)
│   └── base2.override.json
├── dialogues/
│   └── corp_vance.dlg.json              # Dialogue files (matches the NPC's Dialogue field)
├── models/
│   └── dequake/
│       └── rtcw_officer/                # Each baked custom actor (misc_actor_<id>)
│           ├── tris.md2                 # Character model
│           ├── weapon.md2               # [Optional] Separate weapon model
│           ├── skin.png / skin.pcx      # Base skin (HD + classic fallback)
│           ├── skin_1.png / skin_1.pcx  # [Optional] Additional multi-skins
│           └── actor.dqmodel.json       # Animation ranges and skin list
└── pics/
    └── dequake/
        ├── dlg_panel.png / .pcx         # Bottom dialogue panel (auto-generated)
        └── portraits/
            └── vance.png / .pcx         # NPC dialogue portraits
```

---

## Installing & Running Your Mod

You can run your mod in two ways:
* **Standalone Mod (recommended for playing & sharing):** Place `maps/`, `dialogues/`, `models/`, `pics/`, and `remap_rules.json` directly inside the `dequake/` folder next to the `.dll`. Setting `workspace_output_dir` in `resources.json` directly to that `dequake/` folder lets you edit and test without copying files.
* **Development Override Folder:** Keep only the `.dll` in `dequake/` and point the game to an external working folder using `+set dequake_overrides "D:/Mods/MyDequakeMod"`. Save edits in Dequake Studio (`Ctrl+S`), run `map base1` in the game console, and see changes immediately. *(Note: custom `.md2` models and `.png`/`.pcx` pictures must still reside inside the game's `dequake/` folder so the engine can load them.)*

### Quake II Remastered
1. Open the `rerelease` folder inside your Quake II installation (next to `baseq2`).
2. Create a `dequake` folder and copy **`game_x64.dll`** (and your mod files) into it.
3. Launch the game via shortcut, PowerShell, or Steam Launch Options:

```powershell
# Standalone mod (all mod files inside rerelease\dequake\)
quake2ex_steam.exe +set game dequake +map base1

# Development mode (overrides & dialogues loaded from an external folder)
quake2ex_steam.exe +set game dequake +set dequake_overrides "D:/Mods/MyDequakeMod" +map base1
```

### Q2RTX & Q2PRO
1. Create a `dequake` folder next to `baseq2` in your Q2RTX / Q2PRO directory.
2. Copy **`gamex86_64.dll`** (and your mod files) into it.
3. Launch:

```powershell
q2rtx.exe +set game dequake +map base1
# or with an external working folder:
q2rtx.exe +set game dequake +set dequake_overrides "D:/Mods/MyDequakeMod" +map base1
```

### Yamagi Quake II
1. Create a `dequake` folder next to `baseq2` in your Yamagi Quake II directory.
2. Copy **`game.dll`** (and your mod files) into it.
3. Launch:

```powershell
quake2.exe +set game dequake +map base1
```

> **Quick Check:** Open the in-game console (`~`). You should see `[Dequake] ... adapter initialized` and `[Dequake] Applied .../maps/base1.override.json` with no errors.

---

## Controls & Commands

### Recommended In-Game Keybinds
Open the console (`~`) once and bind:
```text
bind e talk
bind h holster
```
*(The `F1` key opens the Quest Log out of the box.)*

| Context | Key / Command | Action |
| :--- | :--- | :--- |
| **Exploration** | `E` (`talk`) | Start a conversation with the NPC under your crosshair (`[...] Name`) |
| | `F1` (`journal`) | Open / close the full-screen Quest Log & RPG Inventory |
| | `H` (`holster`) | Holster / draw your weapon (unarmed mode hides hands, crosshair, and blocks firing) |
| **In Dialogue** | `1`–`5` | Pick the corresponding dialogue choice immediately |
| | `Mouse Wheel` / `W` / `S` | Move selection up / down |
| | `Enter` / `Space` | Confirm selected choice |
| | `Tab` / `E` / `F1` | Close dialogue |
| **In Journal (`F1`)** | `1` / `2`, `A` / `D`, `Wheel` | Switch pages (**1: Quest Log** ↔ **2: Inventory & Stats**) |
| | `F1` / `Tab` | Close journal |

### Console Commands for Testing RPG Scenarios
```text
dq_rpg status                                             # Print all flags, vars, items, and quests
dq_rpg setflag power_on 1                                 # Set a flag (1 or 0)
dq_rpg setvar rep_marines 15                              # Set a numeric variable
dq_rpg addvar rep_marines -5                              # Add/subtract from a variable
dq_rpg give data_chip 1                                   # Give an RPG item (negative to remove)
dq_rpg quest q_core 1 active "Reactor" "Find power cell"  # Add/update a quest (active / completed / failed)
dq_rpg eval flag:power_on && var:rep_marines >= 10        # Test any condition expression live
dq_rpg reset                                              # Reset campaign RPG state
talk <dialogue_id>                                        # Open any dialogue directly for testing
```

### Dequake Studio Shortcuts

| Shortcut | Action |
| :--- | :--- |
| `Ctrl+1` / `Ctrl+2` / `Ctrl+3` | Switch tabs: **Map Viewer** / **Model Studio** / **Dialogue Editor** |
| `RMB + WASD / Q / E(Space)` | Fly camera in Map Viewer (`Shift` to boost, mouse wheel to adjust speed) |
| `LMB` / `F` / `Esc` | Pick entity / Focus camera on entity / Clear selection |
| `Ctrl+R` | Open Global Remap Rules (`remap_rules.json`) |
| `Ctrl+B` | Toggle Original / Patched map preview |
| `Ctrl+S` | Save current map override patch or active dialogue |
| `Space` / `←` / `→` | In Model Studio: Play/Pause and step animation frames |