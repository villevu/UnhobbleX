# UnhobbleX development and release guide

[README.md](README.md) is the complete user guide, including setup, supported games, modes and current limitations. Keep all public user-facing instructions there. This document covers source builds, tests, the release boundary and manual publication.

The public export deliberately contains exactly these two Markdown guides. Historical notes, individual audits, raw measurements and work-in-progress documents stay in the private working repository. License texts remain separate.

## Build

Use Windows with Visual Studio 2022 and the Desktop development with C++ workload. The loader is 32-bit native code; the WinForms panel targets .NET Framework 4.x and uses Windows PowerShell for its scene and setup scripts. Development and release validation have concentrated on Windows 11.

From the source root:

```bat
BuildAll.bat
```

For a noninteractive build use `BuildAll.bat --no-pause`. It builds the loader first, then the panel, and updates `dist/UnhobbleX.exe` only after both builds succeed. The panel requires the loader to embed it. To build a preview beside a running panel, first build `loader/build.bat`, then run `tools/UnhobbleX/build.bat UnhobbleX.preview.exe`.

No NVIDIA SDK or game binaries are needed to build the public application. The SDK-based simulator and game integration harnesses used during research are not included in this minimal export. Their absence means the public checks below do not certify every physics path.

### Building the loader on Linux

`loader/build.sh` cross-builds the same `PhysXLoader.dll` from the same sources and switches as `build.bat`, with clang-cl, lld-link and llvm-rc (LLVM 18 or newer) and Microsoft's CRT and Windows SDK laid out by [xwin](https://github.com/Jake-Shadle/xwin) (`xwin --accept-license --arch x86 splat --copy --output ~/.xwin`; `XWIN` overrides the location). `build.sh 0.0.1` sets the version resource as `tools/release.py` does. Release builds stay on Visual Studio: the clang build has been tested in games under Proton, but its physics hasn't been compared with the MSVC build's serial-reference results. Where clang needs different source, the change is guarded by `__clang__` (for example, clang treats only the registers an `__asm` block names as changed, so the blocks that call into PhysX clear the call-clobbered registers after the call), so MSVC compiles exactly what it did before.

## Source layout

| Path | Purpose |
| --- | --- |
| `loader/` | Native loader, core-specific hooks, scheduling, effects bridges, telemetry and overlay. |
| `tools/UnhobbleX/` | Panel, game discovery/setup, mode logic, scenes and benchmarks. |
| `tools/linux/` | Native Linux panel for Proton games (Python 3, GTK 4 and libadwaita): game discovery and setup (`installer.py`, a port of `Games.cs`) for Steam, Heroic, Lutris and Epic's app (every copy of a game, tested with made-up launcher folders in `tools/linux/tests`: `python3 -B -m unittest discover -s tests` from `tools/linux`), mode logic (`livemon.py`, a port of `Modes.cs`) and the Live monitor. Run `tools/linux/unhobblex --help`. |
| `SceneCatalog.json` and `scripts/` | Scene definitions, setup/launch helpers and recorded demo takes; the release ships them in `UnhobbleX-files` next to the panel, plus the few synthetic regression tests the release checks run. |
| `assets/` | Reviewed icon, logo and sound inputs. |
| `release/` | Explicit source allowlist and package verification helpers. |

Core identities and safeguards live in the native handlers and `tools/UnhobbleX/Games.cs`. An unrecognized PhysX build should stay on the original path. Keep original/Exact scheduling separate from cosmetic approximation and gameplay-changing modes. The panel/loader shared-memory offsets and version must stay synchronized. Under Wine the loader backs the block with a file, `Z:\dev\shm\UnhobbleX\PhysXParCtl_<pid>` (`par_ctl.c`), which the Linux panel maps; `tools/linux/unhobblex_linux/livemon.py` keeps its own copy of the offsets and `installer.py` its own copy of the game and core definitions, so keep both in step with `loader/par_ctl.h` and `Games.cs`.

The README's compatibility table is the public support statement. Update it when core coverage, validation status, modes, installation behavior or hotkeys change. Do not copy claims from older private audits into a release without reconciling later results.

## Where UnhobbleX keeps its files

The panel keeps everything of its own in `UnhobbleX-data` next to `UnhobbleX.exe` (`tools/UnhobbleX/DataFolder.cs`): panel settings, keyboard shortcuts, the custom game folder list, benchmark runs and test-scene backups. Deleting the UnhobbleX folder removes all of it. At startup the panel warns when it runs from the temp folder (straight from inside the ZIP) or from a folder it can't write to.

- `UNHOBBLEX_DATA` overrides the location. The panel sets it for itself, so every script it starts writes to the same folder. Scripts run on their own fall back to `%LOCALAPPDATA%\UnhobbleX`; set `UNHOBBLEX_DATA` to that folder to share one data folder between a development panel and standalone scripts.
- The in-game loader and the mini-game read custom keys from `unhobblex_shortcuts.txt` in their own folder (`loader/par_shortcuts.h`). The panel copies it into every game with UnhobbleX set up when the keys change, at setup and when it refreshes the game list; Remove deletes it.
- The panel embeds only its icon and sounds. It never writes programs or scripts out of itself, because Windows Defender's machine-learning detection flagged a build that did (a "dropper" pattern). The loader, the scene scripts and the mini-game ship as plain files in `UnhobbleX-files` next to the exe, in this repository's own layout (`loader/`, `scripts/`, `tools/`, `playground/build/`, `assets/`). `AppFiles` in `DataFolder.cs` finds that folder, or, for a panel built in a checkout (`tools/UnhobbleX` or `dist`), the repository root above it. `tools/release.py` builds the folder: the scene files are the `SceneFiles` list in `Scenes.cs` plus `scripts/takes/*.json`, and the mini-game files are `MINIGAME_FILES`.
- `tools/me_quick_launch.ps1` is in this repository but not in either download (`REPOSITORY_ONLY` in `tools/release.py`): it starts Mirror's Edge suspended and edits its start-up code in memory so the game accepts a starting map, and antivirus heuristics flag a script that does that. The panel lists it in `OptionalSceneFiles`. Without it the Mirror's Edge scenes start at the main menu (`ME_TestMode3.ps1` sets the window size in `TdEngine.ini` for the run instead) and the flyby benchmark is unavailable; dropping it into `UnhobbleX-files\tools` turns both back on.
- A panel running as administrator copies the scene scripts into an administrators-only `%ProgramData%\UnhobbleX` and runs them from there, so another program can't swap them, and deletes that copy when it closes.

## Mini-game tab

The panel's fifth tab, **Mini-game**, hosts a native OpenGL physics playground as a child of the tab or in its own window. It runs on [Jolt](https://github.com/jrouwe/JoltPhysics) for rigid bodies and collision. Water and cloth use this project's own CPU code. The mini-game runs without PhysX or another installed game. The source is in `playground/standalone/`, with the build files and shared water solver in `playground/independent/`. To build it, use CMake, Ninja and Visual Studio. CMake fetches Jolt at the pinned commit. The Windows build links the Visual C++ runtime statically so the mini-game can launch without a separate Visual C++ Redistributable installation.

The tab shows one state at a time: ready, starting, playing (in the tab or in a separate window), closing, closed, or the reason it cannot start (not included in this build, not built yet in a checkout, or another install, test scene or benchmark is running).

It runs in one of two ways.

- **End users:** the game and its content ship in `UnhobbleX-files` (`playground\build\` for the exe and its models, `assets\` for the arena, icon and Jolt's licence). `MiniGamePackage` (`tools/UnhobbleX/MiniGame.cs`) starts the game where it is, with no PowerShell and no source checkout. Its log and shortcut file go next to its exe.
- **Development checkout:** when `playground\independent\build.bat` is found near the exe, the panel runs `playground\build\StandalonePlayground.exe` if it exists, so it is always the code you just built. Set `UNHOBBLEX_MINIGAME_EMBEDDED=1` to force the end-user path.

Build the game with `playground\independent\build.bat`. It writes `playground\build\StandalonePlayground.exe`, and the same CMake project builds the self-tests (`--self-test` and `--graphics-test` on the exe, and `ctest` in `playground\build\independent-ninja`). The game finds its art relative to its own folder, so it runs from `playground\build`.

An older PhysX-based version of the game is no longer part of this repository. It lives in a git-ignored `physx-playground/` folder, as its own local project, and is not in the panel or in releases.

The arena and its sky and grass textures live in `assets/minigame/arena/`. The weapon rig and bunny mesh live in `assets/3d/`. The prebuilt game executable is a binary input to the release command, because building it needs a network fetch (Jolt). Pass it with `--standalone-exe`, as shown below. The packager scans it, embeds it and records its SHA-256 in `release.json`. A panel built without it still works and reports the mini-game as not included. Jolt's MIT licence is kept in `assets/licenses/Jolt.LICENSE.txt` and ships both next to the game and inside `THIRD_PARTY_NOTICES.txt`.

## Public checks

Install Python 3.10 or newer and Git for these development checks. Neither is required for ordinary end-user play.

```bat
python -B -m unittest discover -s scripts -p test_release.py
python -B -m unittest discover -s scripts -p test_release_privacy.py
powershell -NoProfile -ExecutionPolicy Bypass -File release/run_checks.ps1
```

The Python tests check publication boundaries, the two-doc policy, source snapshot identity, missing inputs, broken links, failed builds, privacy redaction and archives. Windows checks exercise synthetic game discovery and mode/protocol behavior. They do not launch or modify real games. Temporary fixtures stay under ignored test results.

After building, shortcut regressions can be checked with `powershell -NoProfile -ExecutionPolicy Bypass -File scripts/test_shortcuts.ps1` and `scripts/build_shortcuts_test.bat`. They use isolated settings files and synthetic key states, covering key capture, duplicate rejection, enable/reset controls, persistence, modifier matching and native configuration reloads. They do not send desktop keyboard input or modify game settings. The panel and loader share the IDs and file format documented in `tools/UnhobbleX/Shortcuts.cs` and `loader/par_shortcuts.h`; keep their defaults synchronized. Existing loaders need updating and games restarting before configurable shortcuts apply.

In the larger private development checkout, do not run unrestricted test discovery as a substitute for these checks: some historical test scripts require proprietary runtimes or perform integration work at import time.

Physics equivalence requires serial-reference state comparisons on the appropriate runtime/workload. Live performance also needs repeated matching scenes: faster frame rates change inputs/timesteps, and combat varies between runs. Keep diagnostics separate from timing, and verify that hooks actually performed parallel work. The known Arkham cloth exactness gap remains a release limitation until resolved or conservatively gated.

## Prepare a local release candidate

Commit the reviewed changes, choose the version, then run:

```bat
python tools/release.py --version 0.1.0-preview.1 --ref HEAD
```

The version is an example; choose the actual release version before publication. For an explicit review of uncommitted allowed files:

```bat
python tools/release.py --version 0.1.0-preview.1 --working-tree
```

To embed the mini-game, add `--standalone-exe playground/build/StandalonePlayground.exe`, or the path of another prebuilt copy, to either command. Without it, the release panel's Mini-game tab says the mini-game is not included.

A working-tree candidate is marked as requiring review. It does not imply the current changes were committed. The committed form reads the allowlist and every file from the selected commit, even if unrelated working files have changed.

The command creates a new `dist/releases/<version>/` directory and refuses to reuse existing output. Use `--output <new-directory>` for another local candidate. It performs no uploads, pushes, history rewrites, downloads or game installation.

It performs these steps:

1. Read the exact paths in [release/source-files.txt](release/source-files.txt). No folder globs or Git history are exported.
2. Require exactly `README.md` and `DEVELOPMENT.md` as public Markdown docs, and check their local links and heading targets.
3. Freeze and hash allowed source bytes, then run the privacy guard on the actual export.
4. Build the native loader and versioned panel from a separate fresh copy, stopping on failure.
5. Derive expected embedded resources (icon and sounds only; programs and scripts are refused) from the panel build command. Extract them without executing the panel, compare their hashes to the build inputs, and check executable version/product metadata.
6. Scan the binaries/resources and run the public checks.
7. Create source and Windows ZIPs with checksums, scan those archives, and expose the final upload folder only after all steps pass.

The Windows ZIP contains the executable, the `UnhobbleX-files` folder (loader, scene scripts and takes, mini-game), user guide, project license, third-party notice, release identity and checksums. It contains no source tools or SDKs. ffmpeg video capture remains a separate feature-specific dependency.

Release identity records the requested version, an aggregate source hash and executable hash. The executable's product/file version identifies the package; its informational version includes the source fingerprint. A source build is not promised to reproduce byte-identical executables across compiler/toolchain versions.

## Review the output and publish manually

| Output | Intended use |
| --- | --- |
| `source/` | Reviewed files for the new public repository. No Git database or old refs are copied. |
| `artifacts/` | Only the named source ZIP, Windows ZIP and their checksum file, ready for manual upload after review. |
| `private/` | Build copies, logs, extracted resources and audit evidence. Keep this directory local. |

A failed candidate has no final `artifacts/` upload directory. Inspect its local logs, fix the source and use a new output directory. Do not upload the entire parent directory or older contents of `dist/`.

Before publication, inspect the two guides and final file lists, use an independent secret scanner, review any media visibly, and test the exact packaged EXE outside the checkout. At minimum cover fresh game settings, missing system PhysX, standard-user/protected folders, elevation retry, interrupted or failed setup, offline optional downloads, existing mods, Steam Verify, update and removal. Broader GPU, overlay, display and path compatibility needs recorded outcomes. Packaging checks do not substitute for that matrix.

To check a downloaded ZIP with Windows PowerShell, compare `Get-FileHash -Algorithm SHA256 <archive.zip>` with `SHA256SUMS.txt`. The Windows ZIP also contains checksums for its individual files.

The private working history contains material outside the publication boundary. Initialize the new public repository from `source/` with a new root commit and the intended public author identity. Do not mirror old branches/tags, push all refs, or make the working repository public. This tooling never performs those operations.

## Maintain the boundary

Add/remove individual paths in `release/source-files.txt` when real dependencies change. Keep the two public guides canonical; do not export the private `docs/` folder or concatenate old notes automatically. If an optional tool becomes part of the public workflow, explicitly include its dependencies and document it in one of these guides.

The privacy guard detects common private paths, tokens, account identifiers and forbidden outputs. It does not prove the absence of arbitrary private data or unknown secrets. Commit/index scans also do not cover unstaged or untracked bytes; the release command scans the frozen export instead. Logs and source hash inventories stay in local release evidence.

Project code uses [LICENSE](LICENSE). Preserve the [third-party notices (overlay glyph font, Stanford Bunny credit)](loader/par_overlay_font.LICENSE.txt) in source and in the Windows package. Additional third-party dependencies require their own review before being added to the distribution.
