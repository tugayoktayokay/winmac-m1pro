# HANDOFF — M1 Pro (Berat's MacBook Pro, 16 GB)

State as of 2026-12-26 evening. Read this before touching the machine.

## Repositories

| Repo | What it is | Branch to work on |
| --- | --- | --- |
| https://github.com/tugayoktayokay/winmac-m1pro | WinMac engine fork (GPL-3.0-or-later), upstream `sahib453/WinMac` + M1 Pro branches | `m1pro-opt` (latest), `m1pro-turbo` |
| https://github.com/tugayoktayokay/hpnotiq | Hpnotiq launcher (Tauri 2 + Rust, GPL-3.0-or-later), the thing Berat actually double-clicks | `main` |
| https://github.com/tugayoktayokay/winmac-status | SSH poller + live status panel (http://localhost:8790) | `main` |

Branch map of `winmac-m1pro`: `master` = upstream WinMac 0.1.15 baseline, `m1pro` / `m1pro-fast` = earlier M1 profiles,
`m1pro-turbo` = v0.1.18 merge + mesh-pull bridge + frame pacing, `m1pro-opt` = the newest M1 Pro 16 GB optimisation branch.

## Target machine

- MacBook Pro M1 Pro, 16 GB, macOS 26.7.5. SSH `m@192.168.0.204` (key auth). Check it is awake and reachable first.
- **Power**: run `pmset -g adapter` and require 100 W before any launch. 30 W + 8 % battery drops the game to 3-5 FPS;
  with 100 W the same settings run 11-14 FPS.
- Game directory (auto-discovered): `winmac.toml game_dir` → `BareMetalVI/GamePath` → `Silvex/Library.json` → `~/Games/GTA6`.
- Saves: `~/Library/Application Support/WinMac/Saves/7952987A/saves`. Back up before every launch (`~/winmac/save-yedek-<ts>-<label>`).
- Clean shutdown: `taskkill /IM winmac.exe` (WM_CLOSE), or pgrep wineserver + winmac.exe → SIGTERM.

## What is installed on the machine

- Engine: `~/winmac/engine-0118` (`winmac-pull.exe`, sha `c598ab83`; bridge dylib sha `5bd0e89b`). Known-good baseline.
- Launchers in `~/winmac/`:
  - `engine-0118-run.command` — baseline-0118 (1080p, 45 % render = 864x480, Retina on, cap 15, FG 2x, launchctl into the desktop session, prewarm off). Previous: `engine-0118-run.command.stabil-15-metal3`.
  - `engine-0118-pull0.command` (mesh pull OFF) and `engine-0118-pull1.command` (mesh pull ON, `WINMAC_METAL_MESH_PULL=1`).
  - `engine-0118-run.command.candidate-720` (720p candidate, never measured).
  - Per-experiment plists `engine-0118-*.plist`.
- Hpnotiq: `~/Applications/Hpnotiq.app` (open). Config/logs `~/Library/Application Support/Hpnotiq`. `--paths`, `--preview <profile>`, `--mods`.
  Profiles: `dengeli` (= yuzey3), `gorsel` (yuzey2), `performans`, `ozel` (496-key catalogue), `clean`, `clean-nofg`, `akici` / `akici30`.
- Old `WinMac Launcher.app` (v0.2.0) in `/Users/m/Applications/` — superseded; delete when convenient.
- ZverDVD fallback engine in `~/ZverDVD` (`~/winmac-build/zv-play.sh`), ~15-19 FPS.
- Guard script `~/gta6-bekci.sh` (SIGTERM if GPU error / GPU > 11776 MB / free RAM < 10 %).
- Status panel LaunchAgent `com.tugay.winmac-status` runs on **Tugay's Mac**, not Berat's.

## Baseline numbers (engine-0118, M1 Pro 16 GB)

- `yuzey3` stable profile: drawable 2560x1440, shader cleanup ON, clean passes 31 → real 14.35 FPS, GPU 66.4 ms.
- Baseline-0118 (last 3 min): generated median 15.0 fps (~30 estimated displayed with FG 2x), GPU median 65.1 ms, q90 68.3,
  88/173 five-second windows over the 66.7 ms budget, frame p90 94.6 ms. Real 30 FPS needs 33 ms/frame.
- `akici30` (Akıcı 30) final: upscaler 44-50 %, drawable 1920x1080, FRAME_RATE 30, FG 2x, HITCH_SKIP 1, METAL_STATS=0, DISPLAY_SYNC=0.
  GPU ~65-70 ms **independent of output resolution**; GPU accounting: compute ≈ 2500 ms / 5 s (~420 encoder/frame ≈ 43 ms/frame),
  render ≈ 700 ms / 5 s. Real 12-15.4 FPS, FG 2x ≈ 25-30 shown.
- Bottleneck is the GPU; swap 7.2 GB full but no active swapping, CPU ~600 %, free RAM ~12 %.

## What was done (and reverted)

1. macOS 26.7.5 + WinMac under Wine (wine-cx prefix + D3DMetal 3.0 in `target/wine-cx/lib`), engine-0118 working.
2. Per-experiment launchd plists; every `.command` bootstraps itself into `gui/501`. Pitfall: by default they all reuse
   `engine-0118-keskin1.plist` with KeepAlive, which silently resets settings ~1 s after every exit — give each experiment
   its own plist copy (unique label + ProgramArguments).
3. Mesh-pull (`WINMAC_METAL_MESH_PULL=1`, shadow cascades) opened in-game for the first time on 2026-12-26 05:44 with
   `engine-0118-pull1.command`. Draws do go through mesh pull, no GPU errors in the first minutes. **Gain not measured yet**
   (first run is warm-up).
4. Hpnotiq launcher built, installed, verified (profiles, 496-key catalogue, mods, D3DMetal import, launch fix).
5. M2-built engine `dd0a7d46` (newer Rust: MESH_PULL/THREAD_PRIORITY/FRAME_BUDGET) is UNTESTED on Berat and risks a mismatch
   with engine-0118's older/newer C bridge (engine-0118 source is not identical to any current branch: older Rust, newer mtl4-fx.h).
6. Native "BareMetalVI" fork: 16.6 GB footprint, kernel panics, not playable — **project deleted by owner's decision**
   ("go back to Wine"). Do not revive; archive patch only on Tugay's M2 (~/apps/_arsiv/).

## Dead ends — do NOT repeat

- `WINMAC_FG_MULTIPLIER=3`: activates ("Projected 3x Frame Generation active") but 39 Metal 4 GPU errors, real FPS 1.5-5 → reverted.
- FG off: not faster (street: FG off 10-12 FPS / 63-73 ms; FG on 12-15 FPS / 62-81 ms).
- `MESH_PULL=0` + `GOVERNOR_GB=11.5` + `RAM_FREE=0.10`: 8.3 FPS (regression). `MESH_PULL=0` alone: 10.5 FPS (regression). Keep mesh pull on.
- `WINMAC_SHADER_CLEAN_PASSES=64`: corrupts shaders in family 7 (6 FPS, black screen). Keep 31.
- `WINMAC_METAL_DIRECT_INDIRECT_COMPUTE=1`: no gain (70.2 vs 70.3 ms).
- `UI_SPLIT=1`: no effect on the Metal 4 path.
- `WINMAC_METAL_GPU_TIMES=1`: measurement launcher caused 34 GPU hangs (iogpu=3) — never play with it.
- `WINMAC_FRAME_BUDGET=adaptive`: only 58 %↔50 % steps, tuned on M5 Pro; useless on M1 Pro.
- `WINMAC_METAL_BOUNDS=0` is a suspect for GPU page faults; all current launchers set `WINMAC_METAL_BOUNDS=1`.
- fg-multi 3x/4x deliberately not wired in the bridge (standard MetalFX 2x only).
- Small surface (`WINMAC_METAL_DRAWABLE=game`, 2752x1556) helps GPU but the owner rejected the soft/upscaled picture.
- `sis1` (PRESET_KEEP including `volumetrics`) was queued for the cloud look; not finalised.
- Log parsing: strip ANSI first (`s/\e\[[0-9;]*m//g`).

## Next steps (in order)

1. **Measure** mesh pull in-game: second `pull1` run after warm-up, same street route, compare to pull0 (baseline median 12.0 FPS / 74.2 ms).
2. **Plan first, no code**: real 30 FPS is still open — GPU 65-90 ms vs 33 ms budget, cost is resolution-independent,
   compute ≈ 43 ms/frame dominates, governor is too coarse on M1 Pro, mesh pull is the remaining untested lever.
3. Decide whether to bring a newer engine to Berat (requires a matched exe + bridge rebuild; owner approval).
4. Open visual issues: cloud artifacts cause unknown; residual FG artifacts (clean / clean-nofg as mitigation).
5. Give `sshd` Full Disk Access on Berat's Mac: Desktop is unreachable from SSH/launchd jobs, and `screencapture` is blocked.
6. Housekeeping: retire old WinMac Launcher v0.2.0, keep `pytest tools/macos` green, keep `/tmp` and temp launchd services clean.

## Working rules

- Never launch the game or change settings on Berat's Mac without the owner's explicit "start/launch" approval.
- One experiment per change, with a revert path and a save backup.
- Ask for a plan before new engine work; the owner asked for plan-before-change.
- Do not install the M1Pro-Motor-Optimize package or new engine builds on Berat unless told.
