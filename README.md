<p align="center"><img src="assets/readme/banner-dark.webp" width="100%" alt="UnhobbleX: the UnhobbleX box sends work down eight lanes to eight busy CPU cores. Multithreaded CPU PhysX, up to 32 threads."></p>

<p align="center"><img src="https://img.shields.io/badge/licence-MIT-2ea043?style=flat-square&labelColor=1f2328" alt="Licence: MIT"> <img src="https://img.shields.io/badge/platform-Windows-2ea043?style=flat-square&labelColor=1f2328" alt="Platform: Windows"> <img src="https://img.shields.io/badge/physics-CPU%20only-2ea043?style=flat-square&labelColor=1f2328" alt="Physics: CPU only"></p>

<p align="center"><a href="#install">Install</a> · <a href="#supported-games">Supported games</a> · <a href="#modes-and-controls">Modes and controls</a> · <a href="#faq">FAQ</a> · <a href="#troubleshooting">Troubleshooting</a></p>

<p align="center"><img src="assets/readme/results.webp" width="100%" alt="Frame rates at the same moment of the same scene, Original PhysX against UnhobbleX. Metro: Last Light 16 against 245 fps (NVIDIA GPU PhysX 228). Metro 2033 15 against 133. Mafia II Classic 16 against 60 (UnhobbleX+ 90). Borderlands 2 37 against 73 (UnhobbleX+ 111). Cryostasis 11 against 125 (UnhobbleX+ 145)."></p>

<p align="center"><a href="https://www.youtube.com/watch?v=Ij-DpQiO3Fw"><img src="assets/readme/video.webp" width="100%" alt="Watch the video on YouTube: Fixing the single core problem in PhysX"></a></p>

Many PhysX games from around 2010 run almost all their CPU physics effects (debris, fluids, cloth) on a single core. In heavy scenes that one core holds the whole game back. UnhobbleX spreads that work across your other cores, aiming for the same effects. [Watch the video](https://www.youtube.com/watch?v=Ij-DpQiO3Fw) for more.

**[Download the latest release](https://github.com/villevu/UnhobbleX/releases/latest)** (Windows 10/11)

This tool is a work in progress. I've been testing it on my main Ryzen 7 3700X + Nvidia desktop, an R9 280X + FX-6300 desktop, an Intel iGPU laptop and a very old AMD desktop (Phenom X3 + HD 4650) on Windows 10 and 11.

## What's new in 0.0.2

- **New games:** Alice: Madness Returns (Steam) and the full Cryostasis (GOG) with further improved performance. The newer PhysX that GOG's Metro 2033 installs is now also recognized.
- **Higher frame rates:** UnhobbleX+ lifts Alice's 30 FPS limit to 144, and also lifts the limits in Mirror's Edge and Borderlands 2. You can set your own limit for each game. For Alice, I'd also recommend MadnessPatch for more fixes.
- **Faster physics** in Mirror's Edge, Alice, Cryostasis and Arkham Asylum's big debris piles.
- **Fixes:** a crash when fluids empty in Alice, Arkham City and Borderlands 2, and the overlay not showing in Metro: Last Light on some PCs.
- **Easier setup:** pick a game by its EXE, and better Steam detection for Mirror's Edge.
- **Experimental:** a unified physics core for particle effects, and mode and thread control for scripts (the script control hasn't been tested with real Proton games or on Steam Deck yet though).

**Known issues:** Mirror's Edge can freeze when you Alt+Tab out of full screen (even without UnhobbleX, so it's probably the game itself), and its test scenes can open full screen instead of in a window. Metro: Last Light's Venice test scene can crash while closing. The end of Arkham Asylum's second Scarecrow nightmare is faster but still slow. Further improvements are in testing currently.

**Updating?** Close the games, extract the new ZIP over your UnhobbleX folder and click **Update all** on the Games page.

## Install

1. Download the ZIP from the [Releases page](https://github.com/villevu/UnhobbleX/releases), extract it and run **UnhobbleX.exe**. Keep the `UnhobbleX-files` folder next to it.
2. **On an NVIDIA card, set the PhysX processor to CPU** in NVIDIA Control Panel. UnhobbleX can't speed up GPU PhysX. **For AMD / Intel users,** this step is not needed.
3. Close any running games and open **Games / install**. Steam games are found automatically. GOG and Epic ones should be too, but I haven't tested that yet. If a game is missing, use **Browse for Game Folder...** or **Browse for Game EXE...**.
4. Pick the setup action for each game, or setup all at once. Setup backs up the original loader and turns on PhysX effects if it can find the game's settings.
5. Make sure PhysX effects are on in the game, then hit **Play** or launch it normally. **Working** means parallel physics has been detected.

Currently the tool still needs .NET Framework 4.x and Windows PowerShell, both normally included in Windows 10 and 11.

## Linux (Steam Proton)

The games run under Proton as usual and load the same Windows PhysX loader. The control panel runs natively on Linux instead: the Windows panel can't do its job inside a Proton prefix, where it has no administrator rights and can't run the Windows tools setup uses. The Linux panel is in `tools/linux` and has a Games page and a Live monitor; the keyboard shortcut editor, test scenes, benchmarks and the mini-game are Windows-only for now.

1. Install GTK 4, libadwaita and msitools (Ubuntu and Debian: `sudo apt install python3-gi gir1.2-gtk-4.0 gir1.2-adw-1 msitools`). msitools unpacks the PhysX copy for the games that need one; nothing is installed into the prefix.
2. Get this repository, then put the `UnhobbleX-files` folder from the Windows ZIP next to `tools/linux/unhobblex` (or point `UNHOBBLEX_FILES` at it). It holds the loader the games load.
3. Close your games and run `tools/linux/unhobblex`. Steam libraries and their Proton prefixes are found automatically, and so are Heroic (GOG, Epic), Lutris and Epic's own Linux app, plus games that a store app such as the EA app installed inside one of their prefixes. A game you have more than once, for example on Steam and on GOG, is listed once per copy. Set games up from the Games page as on Windows.
4. Start each game from Steam as usual. The Live monitor connects to the running game through the loader's live interface (see [DEVELOPMENT.md](DEVELOPMENT.md), "Live controls for scripts"), so the mode and the thread count can be switched from the panel while you play.

`tools/linux/unhobblex --help` lists the command-line options (`--list`, `--plan`, `--install`, `--remove` and more) for doing the same without the window.

**Things that differ on Linux:**

- Borderlands 2 and Metro: Last Light also come as native Linux builds, which UnhobbleX can't speed up. Choose a Proton version in the game's Steam **Properties → Compatibility** so Steam installs the Windows build.
- Mirror's Edge uses the PhysX that Steam installs into its prefix on the first start. Start the game once, to the main menu, before you set it up.
- Some games stop drawing while another window has the focus, so to compare modes in the same spot, use F5 / F6 in the game rather than the panel.

## Supported games

UnhobbleX only patches PhysX builds it recognizes and leaves others untouched. Editions and patches can differ, so check the Games tab for your install.

| Game | Status |
| --- | --- |
| Alice: Madness Returns (Steam) | Particles and fluids. |
| Borderlands 2 (Steam) | Mostly done, cloth still needs some work. |
| Metro 2033 (original, Steam or GOG) | Works. Redux isn't supported yet. I haven't tested the GOG version myself yet. |
| Metro: Last Light (original) | Works. Redux isn't supported yet. |
| Batman: Arkham Asylum GOTY (Steam) | Particles, fluids and cloth. Minor frame spikes remain. |
| Batman: Arkham City GOTY (Steam) | Particles, fluids and cloth. Minor frame spikes remain. |
| Mafia II Classic and Public Demo (Steam) | Particles and cloth. |
| Mirror's Edge (Steam) | Very fast now overall, let me know if you find any slow spots still. |
| Cryostasis (Full game + Tech Demo) | Particles and fluids. Start the full game from UnhobbleX. |

## Modes and controls

<p align="center"><img src="assets/readme/panel.webp" width="100%" alt="The UnhobbleX control panel. Live monitor: Metro: Last Light in UnhobbleX mode at about 200 fps, dropping to about 15 fps while switched to Original PhysX, with every CPU core busy and the physics step time. Games / install: eight supported games, each ready with Play and Details buttons. Test scenes: a list of Borderlands 2 scenes with a launch button. Mini-game: a physics arena with its menu for choosing single-threaded or multithreaded physics."></p>

| Mode | What it does |
| --- | --- |
| **1 · Original PhysX** | Stock single-threaded PhysX, unmodified. |
| **2 · UnhobbleX** | Multithreaded CPU PhysX that aims to match the original physics. |
| **3 · UnhobbleX+** | Experimental, different per game: cheaper fluids, more optimized particles and cloth, and higher frame rate limits in some games. |
| **4 · UnhobbleX Max** | Borderlands 2 and Mirror's Edge only for now. Mainly for testing. Extra effects and flight, plus unlimited ammo and grenades in Borderlands 2. Best kept to single-player. |

| Key | Action |
| --- | --- |
| F5 / F6 | Previous / next mode |
| F8 | Show or hide the overlay |
| F7 | Switch the overlay between simple and full |

<details>
<summary><b>Shortcuts, flight, frame rate and threads</b></summary>

* **Shortcuts:** change or turn them off in **Live monitor → Extra settings → Keyboard shortcuts**. They also work with the panel closed. An empty `par_nokeys.txt` next to the installed loader turns off the in-game keys. The game still sees the keys too: F5 is also Quick Save in Metro 2033.
* **Flight (Max only):** hold Space for a second to take off and rise, C to go down, Shift to boost, Ctrl to land, WASD to move.
* **Frame rate limit:** set it per game in Live monitor. It applies to UnhobbleX+ and Max unless you tick **Also apply to Original and UnhobbleX**. VSync and some games' own limits can still apply.
* **Threads:** 12 on an 8-core / 16-thread CPU and 8 on others. The Metro games, Mirror's Edge and Cryostasis start at 12 if your CPU has that many. You can choose up to 32, or as many as your CPU has if that's fewer.
* **Comparing modes:** repeat the same scene with the same settings a few times, because frame rates vary a lot between fights.
* Files and logs call the modes `off`, `exact`, `enhanced` and `promax`.

</details>

<details>
<summary><b>Notes for each game, test scenes and the mini-game</b></summary>

* **Alice:** her hair and dress shake slightly above 30 FPS, so I recommend also installing [MadnessPatch](https://github.com/Wemino/MadnessPatch/releases/latest) by Wemino. It fixes that and much more. Its own limit then applies in every mode (`MaxFPS` in `MadnessPatch.ini`).
* **Borderlands 2:** pick UnhobbleX+ or Max once you're in a level.
* **Both Arkham games:** for faster smoke and fog, enable **Experimental: unified physics core** under Extra settings and pick UnhobbleX+ before loading a level. It can look slightly different.
* **Arkham Asylum:** UnhobbleX wakes cloth that the game leaves frozen in mid-air (`par_noclothwake.txt` next to the loader turns that off). Threaded cloth can still differ from the original; `par_noclothsplit.txt` gives a conservative comparison. Both are empty files, and the game needs a restart.
* **Mirror's Edge:** if Steam keeps the original loader in `Binaries\PhysXLocal`, leave it there. Setup adds its own beside `MirrorsEdge.exe`.
* **Cryostasis (GOG):** needs NVIDIA's PhysX System Software, and Shader Model 4 for the PhysX water. Its **Details** can switch it to windowed or let it use 4 GB of memory.
* **Test scenes and Benchmarks:** you don't need these to play. They swap game files and settings and restore them on exit, so let a run finish before starting another. Mirror's Edge needs one normal start first. Recording video needs ffmpeg.
* **Mini-game:** a small physics playground I first built years ago for [my first video about the problems with PhysX](https://www.youtube.com/watch?v=WtfTqV2ZPO0), now much improved. It runs on Jolt Physics, so it doesn't need PhysX.

</details>

## FAQ

**Does it change how my games look?** Not in **UnhobbleX** mode, which aims to match the original. Effects can still land a bit differently, because a higher frame rate changes the time steps. **UnhobbleX+** and **Max** can look different.

**Do I need an NVIDIA card?** No. It speeds up PhysX on the CPU, so any graphics card works.

**What does it change on my PC?** Setup puts its own PhysX loader in the game's folder, backs up the original and adds a private copy of the game's PhysX where needed. Nothing is installed system-wide. Settings and benchmark runs stay in `UnhobbleX-data` next to UnhobbleX.exe.

**Is it safe to use online?** As far as I know, none of these older games use competitive anti-cheat. Max gives you unlimited ammo and flight, so maybe don't use it in co-op with other people.

**Was AI used to make this?** Yep, a lot. At this scale it wouldn't have been possible without coding agents (Claude, Codex and Gemini, with Qwen+Gemma only for minor analysis). I coordinated, designed and tested it all. There isn't much testing on other PCs yet though, so maybe back up your saves, especially if you use the test scenes or benchmarks.

**Why does Windows warn about the download?** The builds aren't signed (I'm cheap). Download only from the Releases page and check the ZIP with `Get-FileHash -Algorithm SHA256` against `SHA256SUMS.txt`. If it matches, click **More info**, then **Run anyway**.

## Remove

Close the game and choose **Details → Remove UnhobbleX**, or **Remove all** for every game. This restores the original loader and leaves your other mods alone. Then you can delete the UnhobbleX folder. Only the backups (`PhysXLoader.dll.orig` and `.unhobblex.bak` settings copies) stay in the game folders. PhysX effects that setup turned on stay on.

Steam's Verify can replace the loader with the original. Just run setup again afterwards.

## Troubleshooting

| Problem | Try this |
| --- | --- |
| Windows won't let it write to the game folder | Close the game, accept the offer to restart as administrator, and retry. |
| Effects show as off, or the game was just installed | Start the game once, close it and press **Rescan Games**. Otherwise turn PhysX on in the game: Medium or High in Borderlands 2 and Mafia II, Advanced PhysX in Metro, Normal or High in the Arkham games. |
| Borderlands 2's PhysX option is greyed out | The game locks it on CPU PhysX. Close it and press **Turn effects on**, or set `PhysXLevel=2` in `Documents\My Games\Borderlands 2\WillowGame\Config\WillowEngine.ini`. |
| Panel says "NVIDIA GPU PhysX" | Set the PhysX processor to CPU in NVIDIA Control Panel and restart the game. |
| No speed-up | Check that PhysX effects are on, PhysX runs on the CPU, and the scene actually uses them. |
| Missing `PhysXLoader.dll` or unsupported build | Verify the game files and press **Rescan Games**. Don't copy PhysX files from another game. |
| An effect is waiting or stopped | Update the game's setup and restart it. Use mode 2 in the meantime. |
| Setup failed | The original backups are kept. Read the error, then retry or remove. |

When reporting a problem, include the UnhobbleX version, game and edition, mode, the error text and steps to reproduce. `physx_loader.log` next to the installed loader helps too. Check logs and screenshots for local paths or names before sharing, and don't upload saves or game files.

## Thanks

- [MadnessPatch](https://github.com/Wemino/MadnessPatch) by Wemino found the fluid crash in Alice, and showed that its loading screens need care at high frame rates. Our fix is our own work and contains no MadnessPatch code.
- [haknuza](https://github.com/haknuza): choosing a game by its EXE, Steam detection for Mirror's Edge and two panel fixes ([#23](https://github.com/villevu/UnhobbleX/pull/23), [#24](https://github.com/villevu/UnhobbleX/pull/24), [#25](https://github.com/villevu/UnhobbleX/pull/25), [#26](https://github.com/villevu/UnhobbleX/pull/26)).
- [darknetcs](https://github.com/darknetcs): finding what slows down the Scarecrow nightmare ([#49](https://github.com/villevu/UnhobbleX/issues/49)) and checking GOG's Metro 2033 ([#33](https://github.com/villevu/UnhobbleX/issues/33)).
- [mazillka](https://github.com/mazillka): checksums that also work on Linux ([#22](https://github.com/villevu/UnhobbleX/pull/22)).
- David Kanter's 2010 article [PhysX87: Software Deficiency](https://www.realworldtech.com/physx87/), which called PhysX "hobbled" on the CPU.

## Contributing, building and license

Want to help? See the [contributing guide](https://github.com/villevu/UnhobbleX/blob/main/CONTRIBUTING.md) for test reports, bug reports and pull requests. [DEVELOPMENT.md](DEVELOPMENT.md) covers building, tests and releases.

The project's code is MIT-licensed: [LICENSE](LICENSE). Third-party notices (overlay font, Stanford Bunny, Jolt Physics) are in [one file](loader/par_overlay_font.LICENSE.txt). UnhobbleX isn't affiliated with NVIDIA or any game publisher. It patches your own installed PhysX in memory; no NVIDIA SDK or game files are included.
