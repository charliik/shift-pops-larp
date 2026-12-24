# shift-pops-larp (`ShiftPopBang`)

Native exhaust pop & flame plugin for **Larp More Better (LMB) / VISE** (`ViceHook.dll` bridge), targeting **Xbox Series build `1.0.2.1`** (`COFF timestamp 0x6AF783D4`).

Triggers the game's **authentic native exhaust pop and flame event** (`0xD09AE492`) on **every upshift and downshift**, even at **low RPM**, **only on vehicles equipped with a compatible exhaust modification** (cars and motorcycles).

No game files or `.rpf` archives are modified.

![shift-pops-larp demo](assets/demo.gif)

---

## Features

- **100% native mechanisms**: dispatches the game's own exhaust sound and flame event (`0xD09AE492` via `+0x008407B0`).
- **Upshifts & downshifts at any RPM**: passes one-shot event RPM parameters (`0x21D13057` / `0x5B924509`) without altering real engine audio or RPM.
- **Compatible vehicles only**: uses the game's native exhaust-mod attribute (`0x9D36F59D`) so stock vehicles and NPC traffic are unaffected.
- **Cars & motorcycles**: tested in-game on LMB 0.8.x (build `1.0.2.1`).
- **No double audio**: suppresses duplicate vanilla `UPSHIFT`/`DOWNSHIFT` calls on eligible vehicles.
- **Hot-reloadable config**: edits to `ShiftPopBang.ini` apply within 1 second without restarting the game.
- **Safe & removable**: verifies exact 17-byte function prologues before patching, guards calls with SEH and an atomic in-flight counter, and restores original bytes on unload.

## Compatibility

- **Target build**: Xbox Series `1.0.2.1` (`COFF timestamp 0x6AF783D4`)
- **Loader**: LMB / VISE with `ViceHook.dll` compatibility bridge
- **Platform**: Windows x64 (static CRT `/MT`, zero extra dependencies)

> If a future build changes the prologue bytes at `+0x00837590`, `+0x008407B0`, or `+0x00837B30`, the plugin safely logs an error to `vise.log` and does not patch memory.

## Installation

1. Download `ShiftPopBang-v1.0.1.zip` from [**Releases**](https://github.com/charliik/shift-pops-larp/releases).
2. Copy `ShiftPopBang.asi` and `ShiftPopBang.ini` into your LMB `bin/plugins/` folder.
3. Launch the game via LMB.

### Uninstall

Delete `ShiftPopBang.asi` and `ShiftPopBang.ini` from `bin/plugins/`.

## Configuration (`ShiftPopBang.ini`)

Changes are automatically reloaded every second while the game is running.

| Option | Default | Description |
|---|---|---|
| `Enabled` | `1` | Enable (`1`) or disable (`0`) the mod. |
| `Upshift` | `1` | Trigger on upshifts. |
| `Downshift` | `1` | Trigger on downshifts. |
| `EventHash` | `0xD09AE492` | Native event hash (`0xD09AE492` = overrun pop+flame, `0x5F6B9093` = backfire, `0x461E92AF` = variant). |
| `Intensity` | `1.0` | Value sent to native parameter `0xEFCD993D` (`intensity`). Most vehicles clamp this around `1.0`. |
| `OverrideIntensity` | `1` | Send `Intensity` in event parameters. |
| `FakeEventRpm` | `0.0` | Optional one-shot RPM passed only to the pop event (`0x21D13057` & `0x5B924509`). Default `0.0` (disabled) ensures compatibility across vehicles — values like `0.95` may help low-RPM pops on some models, but silence `0xD09AE492` on others. |
| `FakeEventThrottle` | `0.0` | One-shot throttle (`0x918028C4`). Keep at `0.0` with `0xD09AE492` (`1.0` cancels overrun pops). |
| `MinCooldownMs` | `35` | Minimum delay in ms between triggers on the same vehicle. |
| `BypassInternalCooldown` | `1` | Bypass the game's 61 ms internal cooldown on genuine gear changes. |
| `RequireMask` | `1` | `1` = only vehicles with `0x9D36F59D` (compatible exhaust mod, no NPC traffic). `0` = any native flag. |
| `ForceAllVehicles` | `0` | Force on all vehicles regardless of exhaust mod. |
| `SuppressVanillaShiftEvents` | `1` | Suppress vanilla `UPSHIFT`/`DOWNSHIFT` events on eligible vehicles to avoid double audio. |
| `LogShifts` | `0` | Write detailed shift diagnostics to `ShiftPopBang.log`. |
| `LogVanillaEvents` | `0` | Write vanilla `+0x008407B0` calls on eligible vehicles to `ShiftPopBang.log`. |

## Building from Source

Requires **Visual Studio 2022 Build Tools** (Desktop development with C++, x64).

```bat
build.bat
```

Outputs `build\ShiftPopBang.asi`. No game binaries or proprietary SDK files are required (`src/ViceHook.def` generates the import library at build time).

## Français (résumé)

**shift-pops-larp** (`ShiftPopBang`) est un plugin `.asi` compatible **LMB / VISE** (build Xbox Series `1.0.2.1`) qui déclenche les **pops et flammes natifs du jeu** (`0xD09AE492`) à **chaque montée et descente de rapport**, même **bas dans les tours**, **uniquement sur les véhicules (voitures et motos) équipés d'une modification d'échappement compatible**.

- **Installation** : copier `ShiftPopBang.asi` et `ShiftPopBang.ini` dans `bin/plugins/`.
- **Réglages** : modifiables à chaud toutes les 1 seconde dans `ShiftPopBang.ini` (sans relancer le jeu).
- **Désinstallation** : supprimer les deux fichiers de `bin/plugins/`.

## Credits & AI Disclosure

**Transparency:** All reverse engineering, C++ source code, configuration design, build tooling, and documentation in this repository were **100% created by AI (Antigravity, Google DeepMind)** under the direction of **[charliik](https://github.com/charliik)**, who has no programming background and handled concept, requirements, and all in-game testing/validation.

## Disclaimer

This repository contains only original clean-room plugin source code and configuration. It does **not** include any game binaries, assets, `.rpf` archives, or third-party DLLs.

## License

[MIT](LICENSE)
