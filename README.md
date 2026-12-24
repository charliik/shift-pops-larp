# shift-pops-larp (`ShiftPopBang`)

Native exhaust pop & flame plugin for **Larp More Better (LMB) / VISE** (`ViceHook.dll` bridge), targeting **Xbox Series build `1.0.2.1`** (`COFF timestamp 0x6AF783D4`).

Triggers the game's **authentic native exhaust pop and flame event** (`0xD09AE492`) on **upshifts and downshifts**, **only on vehicles equipped with a compatible exhaust modification** (cars and motorcycles), while preserving 100% of native vehicle shift audio.

**New in v1.1.0:** deterministic RPM/throttle/gear gating (replacing the game's opaque RNG), built-in hot-reloadable presets (`realistic`, `subtle`, `aggressive`, `custom`), non-blocking downshift delay & rapid multi-shift debounce, and a lighter **2-hook** architecture (no vanilla shift event suppression needed).

No game files or `.rpf` archives are modified.

![shift-pops-larp demo](assets/demo.gif)

---

## Features

- **100% native mechanisms**: dispatches the game's own exhaust pop+flame event (`0xD09AE492` via `+0x008407B0`) and keeps native shift sounds completely untouched.
- **No opaque RNG**: hooks `audIfSound::EvaluateCondition` (`+0x00C3D200`) solely during plugin-dispatched events to bypass the game's hidden warmup, RPM, gear, and RNG gates, letting your INI preset/thresholds decide deterministically.
- **Built-in presets (`Mode=`)**:
  - **`realistic`** *(default)* — silent during relaxed cruising and slow stops; crisp pops under hard upshifts and spirited braking downshifts, with spaced multi-shift debounce.
  - **`subtle`** — OEM+ sport tuning (higher RPM thresholds, lower probabilities, skips `2→1`).
  - **`aggressive`** — arcade mode (`100%` pop+flame on every shift at any RPM).
  - **`custom`** — unlock every individual RPM, throttle, probability, `DownshiftMinGear`, delay, and cooldown parameter.
- **Anti-"machine-gun" downshifts**: non-blocking per-vehicle delay & reschedule timer (`DownshiftDelayMs`, `MultiShiftDelayMs`, `RapidShiftWindowMs`, `DownshiftCooldownMs`).
- **Compatible vehicles only**: filters by the game's native exhaust-mod attribute (`0x9D36F59D`) so stock vehicles and NPC traffic are unaffected.
- **Cars & motorcycles**: tested in-game on LMB 0.8.x (build `1.0.2.1`).
- **Hot-reloadable config**: edits to `ShiftPopBang.ini` apply within 1 second without restarting the game.
- **Minimal & safe**: patches only **2 functions** (`+0x00837590` and `+0x00C3D200`), verifies exact prologues (including `+0x008407B0` and `+0x00837B30`), guards calls with SEH and an atomic in-flight counter, and restores original bytes on unload.

## Compatibility

- **Target build**: Xbox Series `1.0.2.1` (`COFF timestamp 0x6AF783D4`)
- **Loader**: LMB / VISE with `ViceHook.dll` compatibility bridge
- **Platform**: Windows x64 (static CRT `/MT`, zero extra dependencies)

> If a future build changes the verified prologue bytes at `+0x00837590`, `+0x008407B0`, `+0x00C3D200`, or `+0x00837B30`, the plugin safely logs an error to `vise.log` and does not patch memory.

## Installation

1. Download `ShiftPopBang-v1.1.0.zip` from [**Releases**](https://github.com/charliik/shift-pops-larp/releases).
2. Copy `ShiftPopBang.asi` and `ShiftPopBang.ini` into your LMB `bin/plugins/` folder.
3. Launch the game via LMB.

### Uninstall

Delete `ShiftPopBang.asi` and `ShiftPopBang.ini` from `bin/plugins/`.

## Presets (`Mode=`)

| Preset | Upshift | Downshift | Delays / Cooldowns |
|---|---|---|---|
| `realistic` *(default)* | RPM `≥ 0.55`, thr `≥ 0.50` · `25%` (`0.55–0.72`) / `65%` (`≥ 0.72`) | RPM `≥ 0.55`, gear `≥ 1` · `50%` (`0.55–0.65`) / `85%` (`≥ 0.65`) | Up `0 ms` / `250 ms` CD · Down `150/180 ms` / `700 ms` CD |
| `subtle` | RPM `≥ 0.65`, thr `≥ 0.70` · `15%` (`0.65–0.78`) / `40%` (`≥ 0.78`) | RPM `≥ 0.60`, gear `≥ 2` (skips `2→1`) · `25%` / `55%` | Up `0 ms` / `400 ms` CD · Down `160/200 ms` / `900 ms` CD |
| `aggressive` | Any RPM, any throttle · `100%` | Any RPM, gear `≥ 1` · `100%` | Up `0 ms` / `80 ms` CD · Down `80/120 ms` / `300 ms` CD |
| `custom` | Configured via INI keys below | Configured via INI keys below | Configured via INI keys below |

## Configuration (`ShiftPopBang.ini`)

Changes are automatically reloaded every second while the game is running.

| Option | Default | Description |
|---|---|---|
| `Enabled` | `1` | Enable (`1`) or disable (`0`) the plugin. |
| `Mode` | `realistic` | Preset: `realistic`, `subtle`, `aggressive`, or `custom`. |
| `Upshift` | `1` | Trigger on upshifts. |
| `Downshift` | `1` | Trigger on downshifts. |
| `EventHash` | `0xD09AE492` | Native event hash (`0xD09AE492` = overrun pop+flame; `0x4F40F76C` = alternate trigger sharing the same graph). |
| `Intensity` | `1.0` | Value sent to native parameter `0xEFCD993D` (`intensity`). |
| `OverrideIntensity` | `1` | Send `Intensity` in event parameters. |
| `UpshiftMinRpm` | `0.55` | *(custom)* Minimum normalized RPM (`0.0–1.0`) for upshift pops. |
| `UpshiftMinThrottle` | `0.50` | *(custom)* Minimum normalized throttle (`0.0–1.0`) for upshift pops. |
| `UpshiftHighRpm` | `0.72` | *(custom)* RPM threshold switching from low to high upshift chance. |
| `UpshiftLowChancePercent` | `25` | *(custom)* Chance (`0–100`) between `UpshiftMinRpm` and `UpshiftHighRpm`. |
| `UpshiftHighChancePercent` | `65` | *(custom)* Chance (`0–100`) at or above `UpshiftHighRpm`. |
| `DownshiftMinRpm` | `0.55` | *(custom)* Minimum normalized RPM at shift time for downshift pops. |
| `DownshiftHighRpm` | `0.65` | *(custom)* RPM threshold switching from low to high downshift chance. |
| `DownshiftLowChancePercent` | `50` | *(custom)* Chance (`0–100`) between `DownshiftMinRpm` and `DownshiftHighRpm`. |
| `DownshiftHighChancePercent` | `85` | *(custom)* Chance (`0–100`) at or above `DownshiftHighRpm`. |
| `DownshiftMinGear` | `1` | *(custom)* Minimum destination gear (`2` skips `2→1` downshifts). |
| `UpshiftDelayMs` | `0` | *(custom)* Non-blocking delay (ms) before upshift pop. |
| `DownshiftDelayMs` | `150` | *(custom)* Non-blocking delay (ms) before downshift pop. |
| `MultiShiftDelayMs` | `180` | *(custom)* Delay (ms) applied to rapid or multi-gear shifts. |
| `RapidShiftWindowMs` | `450` | *(custom)* Window (ms) used to detect consecutive rapid shifts. |
| `RescheduleOnRapidShift` | `1` | *(custom)* Debounce rapid bursts into a single pop after settling. |
| `UpshiftCooldownMs` | `250` | *(custom)* Cooldown (ms) after an upshift pop fires. |
| `DownshiftCooldownMs` | `700` | *(custom)* Cooldown (ms) after a downshift pop fires. |
| `MinCooldownMs` | `35` | Global floor cooldown (ms) between consecutive triggers. |
| `BypassInternalCooldown` | `1` | Bypass the game's 61 ms internal cooldown on genuine gear changes. |
| `ForceEveryPop` | `1` | Bypass native warmup/RNG gates inside `0xD09AE492` during plugin triggers. |
| `IgnoreMinRpm` | `1` | Bypass native min-RPM and min-gear gates inside `0xD09AE492` during plugin triggers. |
| `RequireMask` | `1` | `1` = only vehicles with `0x9D36F59D` (compatible exhaust mod, no NPC traffic). `0` = any native flag. |
| `ForceAllVehicles` | `0` | Force on all vehicles regardless of exhaust mod. |
| `LogShifts` | `0` | Write detailed shift diagnostics to `ShiftPopBang.log`. |

> All RPM/throttle checks are evaluated at the **exact shift frame** (even for delayed downshifts). Filtered shifts (`SKIP_RPM`, `SKIP_THR`, `SKIP_GEAR`, `SKIP_RNG`) never consume cooldown.

## Building from Source

Requires **Visual Studio 2022 Build Tools** (Desktop development with C++, x64).

```bat
build.bat
```

Outputs `build\ShiftPopBang.asi`. No game binaries or proprietary SDK files are required (`src/ViceHook.def` generates the import library at build time).

## Français (résumé)

**shift-pops-larp** (`ShiftPopBang` v1.1.0) est un plugin `.asi` compatible **LMB / VISE** (build Xbox Series `1.0.2.1`) qui déclenche les **pops et flammes natifs du jeu** (`0xD09AE492`) **uniquement sur les véhicules (voitures et motos) équipés d'une modification d'échappement compatible**, tout en conservant 100 % des sons natifs.

- **Nouveautés v1.1.0** : bypass propre du RNG natif, **4 presets** à chaud (`Mode=realistic`, `subtle`, `aggressive`, `custom`), seuils RPM/gaz/rapport (`DownshiftMinGear`), délai/cooldown anti-mitraillette en descente, et architecture allégée à **2 hooks**.
- **Installation** : copier `ShiftPopBang.asi` et `ShiftPopBang.ini` dans `bin/plugins/`.
- **Réglages** : modifiables à chaud toutes les 1 seconde dans `ShiftPopBang.ini` (sans relancer le jeu).
- **Désinstallation** : supprimer les deux fichiers de `bin/plugins/`.

## Credits & AI Disclosure

**Transparency:** All reverse engineering, C++ source code, configuration design, build tooling, and documentation in this repository were **100% created by AI (Antigravity, Google DeepMind)** under the direction of **[charliik](https://github.com/charliik)**, who has no programming background and handled concept, requirements, and all in-game testing/validation.

## Disclaimer

This repository contains only original clean-room plugin source code and configuration. It does **not** include any game binaries, assets, `.rpf` archives, or third-party DLLs.

## License

[MIT](LICENSE)
