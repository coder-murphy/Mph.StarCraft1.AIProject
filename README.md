# Murphy-s-SC-AI-Project

StarCraft: Brood War 1.16.1 AI project built on **BWAPI 4.4.0**: a data-driven block-plan runtime (`core/`), a schema/block contract + plans, a WPF configurator, and a planned web block editor.

License: **MIT + NO CLAUDE License (MITNC-1.0)** — MIT-style permissive terms for everyone except Anthropic, PBC. See [LICENSE](LICENSE).

## Repository layout

| Path | Contents |
| --- | --- |
| `core/` | C++ BWAPI `AIModule` DLL (`MurphyAIModule.vcxproj`, `Source/`). Runtime: decision tree + production tree, profile weights, 5 execution channels (train / build / expand / research / worker), read-only `PlayerState` snapshot, strict placement validation, resume-construction, black-box logging. |
| `contract/` | Single source of truth: `plan.schema.json`, `blocks.json` (block catalog: 35 blocks, 7 weights, presets), `runtime-contract.md` (semantics). |
| `plans/` | Example plans (`coop_terran.json`). |
| `configurator/` | WPF + MaterialDesignThemes desktop configurator (`net11.0-windows`): pick the StarCraft client directory, deploy core DLL + plan, launch Chaoslauncher, live status panel from `state.json` / `blackbox.json`. |
| `tools/` | PowerShell scripts: `build-core.ps1`, `deploy-core.ps1`. |
| *(local only, gitignored)* | `Runtime/BWAPI/Release_Binary/` (official BWAPI 4.4.0 package), `backup/`, `Versions/`, game assets, build outputs. |

## Build & deploy — core

Prerequisites:

1. Visual Studio 2022 Build Tools (`v143` toolset, C++ x86).
2. Official **BWAPI 4.4.0 Release_Binary** extracted to `Runtime/BWAPI/Release_Binary/` (provides `include/` headers and the `BWAPILIB` project referenced by the vcxproj).

```powershell
powershell -ExecutionPolicy Bypass -File tools\build-core.ps1
powershell -ExecutionPolicy Bypass -File tools\deploy-core.ps1 -ClientDir "C:\Path\To\Your\StarCraft"
```

The client directory must be a **StarCraft 1.16.1 + BWAPI** install containing `bwapi-data/` and `Chaoslauncher.exe`. The deploy script copies `core/Release/MurphyAIModule.dll` → `bwapi-data/AI/`, copies `plans/coop_terran.json` → `bwapi-data/AI/plans/`, and points `bwapi.ini` `[ai] ai` at the DLL (backup in `bwapi.ini.bak`).

Runtime files written by the module (under `bwapi-data/write/`):

- `murphy.log` — timestamped state/event log (plan load, mode/order changes, exec failures, cancellations, resumes)
- `state.json` — read-only snapshot (resources, supply, workers, unit census, tech/upgrades, unfinished buildings, pending builds, blocked tiles, channel states, expansion sites, enemies)
- `blackbox.json` — last 200 timestamped events + command trace
- `plan-errors.log` — plan parse errors / unknown blocks

In-game chat commands: `reload`, `plan <name>`; player orders: 进攻 / 防守 / 跟我 / 停 / 协防 (or `attack` / `defend` / `follow` / `hold` / `assist`).

## Configurator (WPF)

```powershell
dotnet build configurator\MurphyConfigurator.csproj -c Release
configurator\bin\Release\net11.0-windows\MurphyConfigurator.exe
```

- WPF + MaterialDesignThemes 5.4 (`net11.0-windows`, dark theme)
- UI background uses StarCraft 1 artwork: drop your own local images (`*.png / *.jpg / *.bmp / *.gif`) into `configurator/Assets/Background/`. These are **not committed** (Blizzard artwork stays out of the repo); if the folder is empty the UI falls back to its gradient background.
- Current features: client-directory picker, deploy core DLL + plan, launch Chaoslauncher, live state / blackbox panel.

## Web block editor (planned)

`editor/` will host a Vite + React block editor (React Flow / Blockly) reading `contract/blocks.json` and `plan.schema.json`, with Ajv validation and import/export of `plans/*.json`. Deployment and live telemetry go through the file channel (`bwapi-data/AI/plans/`, `bwapi-data/write/`).
