# Desperados: Wanted Dead or Alive — static recompilation

Desperados: Wanted Dead or Alive (Spellbound, 2001; THQ Nordic's 2018
re-release, the one GOG and Steam sell) **statically recompiled to C**, so it
runs as native code on Windows 11. One script checks what the build needs,
recompiles the game from your copy, and puts the recompiled exe in place of
the original. The Mac port comes later.

It is the third project built this way, after the Commandos: Behind Enemy
Lines and Beyond the Call of Duty recompilations. It uses the same toolkit
([sp00nznet/pcrecomp](https://github.com/sp00nznet/pcrecomp), MIT, kept in
`pcrecomp/`), and adds a one-step build and install (`build.ps1`).

> **No game files are included, and none are downloaded for you.** You need
> your own copy. The recompiled C is generated on your machine from your copy
> and stays there: it is gitignored, like the game itself.

## Status

| | Status |
|---|---|
| Game exe identified | `desperados.exe`, GOG 1.0.2 (THQ Nordic build 22409), MSVC 2013, SDL2 + OpenGL |
| Recompiled to C | 24,230 functions, 0 lift errors, 96.3% of the code catalogued |
| Host builds | Yes, through `build.ps1` (about 9 min the first time) |
| Install / restore | Yes: drop-in `desperados.exe`, original kept, `-Restore` checked byte-exact |
| Runs | **Playable**: the menus and the movies with sound, played by hand. Not yet checked: a whole mission, save and load |
| Picture | The game draws at 1024x768, scaled like the Commandos ports: F12 scaling, F9 vivid, F11 fullscreen |
| Mac port | Next. The runtime has POSIX backends (`ntposix.c`, `w32kposix.c`); SDL2 and OpenGL are already the game's own |

## Which version of the game

The **GOG release 1.0.2** (THQ Nordic build 22409), installer
`setup_desperados_wanted_dead_or_alive_1.0.2-thqn_(22409).exe` (game id
1207658926). Its exe is `desperados.exe` (linked 2018-07-19, MSVC 2013,
32-bit), beside `SDL2.dll` and the `data`, `localisation` and `shaders`
folders. If you have 1.0.1, apply GOG's 1.0.1 → 1.0.2 patch first. The Steam
release (app 260730) is found too, but only the GOG exe's checksum is known;
`-AllowUnknownExe` tries another build.

## Build and install

From a PowerShell terminal in this folder (or double-click `build.cmd`):

```powershell
.\build.ps1
```

It goes through these steps:

1. **Checks the requirements** and says how to get anything missing:
   Windows 10/11 64-bit, 4 GB free, Python 3.10+ with `pefile` and
   `capstone`, Visual Studio 2022 or its Build Tools with *Desktop development
   with C++* (CMake and Ninja come with it), and the Visual C++ 2013 x86
   runtime (the game needs it anyway). `-InstallMissing` installs these with
   winget and pip.
2. **Finds the game**: `-GameDir` if given, else the GOG install (registry),
   else the Steam install, else a GOG installer in `cd\`, which it unpacks with
   innoextract (it never runs the installer).
3. **Recompiles**: rebase → catalog → lift → build. These take about
   3 + 5 + 15 minutes the first time. A stage whose inputs have not changed is
   skipped, so a rerun after editing the host only rebuilds. `-Force` redoes all
   of them. Each stage's log is in `desperados-recomp\work\logs\`.
4. **Checks** that the new exe maps the game and binds every import.
5. **Installs**: `desperados.exe` in the game folder becomes the recompiled
   one, the original is kept as `desperados.original.exe`, and the game's
   image goes beside it as `desperados.recomp.img`. The game starts as before
   (GOG Galaxy, the shortcut, or the exe), and its own options still work
   (`desperados.exe NOSMOOTHMOUSE MOUSEFACTOR 0.5`).

Options:

| | |
|---|---|
| `-CheckOnly` | check the requirements, nothing else |
| `-InstallMissing` | winget/pip what is missing, then go on |
| `-GameDir DIR` | the folder with `desperados.exe` |
| `-Installer FILE` | a GOG `setup_desperados_*.exe` to unpack |
| `-NoInstall` | build only; run it with `desperados-recomp\build\desperados.exe --run --game DIR` |
| `-Restore` | put the original exe back and remove what the install added |
| `-Force` | redo every stage |
| `-BuildType` | `RelWithDebInfo` (default), `Release`, `Debug` |

A game in `Program Files` needs a terminal opened as administrator for the
install step. If the game is running, quit it first.

The picture works like the Commandos recompilations' (pcrecomp's presenter):
the game draws at its original 1024x768 and the recompiled exe scales that
into the window.

| Key | |
|---|---|
| F12 | scaling: sharp (default), smooth, CRT, nearest, integer |
| F9 | color: natural or vivid |
| F11, left Alt+Enter | fullscreen and back (F11 is handed to the game as its own Alt+Enter) |

The choice is kept in `desperados_recomp.ini` beside the exe, `[display]`:
`scale`, `vivid`, and `resolution`: the size the game draws at (`1024x768`,
or e.g. `1280x960`), or `native` for the window's own size, as the game does
without the recompilation (a wider view in missions; then only vivid applies).
The command line wins: `--scale NAME`, `--look natural|vivid`,
`--resolution WxH|native`.

## If something goes wrong

The installed exe writes `desperados_recomp.log` in the game folder. A crash
shows a message and writes `desperados_crash.log` there; it names the lifted
function and the generated C line. `.\build.ps1 -Restore` always gets the
original game back.

For development, run the build in place with its diagnostics:

```powershell
cd desperados-recomp
.\build\desperados.exe --run --game game --watchdog 60 --shot 20 work\menu.bmp
```

`--key S VK` and `--click S X Y` send input at S seconds, `--profile S N`
samples where the game spends its time, and anything after `--` goes to the
game. `--native` runs the original machine code in the same host (the
reference when hunting a lift bug), `--lift-range LO HI` puts lifted code
back for a range, and `--vorbis-test FILE` runs the game's own Vorbis
decoder on a movie's headers with no window. `docs/plan.md` has how the
crash that kept the game from being playable was found that way.

## Layout

```
build.ps1, build.cmd   the one-step build: requirements, recompile, install, restore
pcrecomp/              the recompiler toolkit and the native32 runtime (from the Commandos projects)
desperados-recomp/     this game's project: lifting scripts, the Windows host
docs/                  findings and the plan
cd/                    your installer (gitignored)
extract/               the unpacked installer (gitignored)
```

## Tools

| | |
|---|---|
| `desperados-recomp/tools/rebase.py` | copies the exe to `work/rebased/`, checks it is the known GOG build |
| `desperados-recomp/tools/catalog.py` | finds every function (pcrecomp's disasm32 + RTTI) |
| `desperados-recomp/run_lift.py` | lifts the catalogue to C in `src/recomp/gen/` |
| `desperados-recomp/tools/resources.py` | the game's icon, for the recompiled exe |
| `desperados-recomp/tools/bisect_lift.py` | runs the original code with halves of the lift put back (`--native --lift-range`) to find a function that crashes |
| `desperados-recomp/tools/bisect_marker.py` | the same, on a line the game prints instead of a crash |
| `desperados-recomp/tools/difftest_all.py`, `difftest_filter.py` | pcrecomp's differential test (Unicorn vs the lifted C) over every function, in parallel, and its real mismatches. Needs `pip install unicorn` and LLVM clang |
| `desperados-recomp/tools/ogg_headers.py` | a movie's Vorbis header packets, for the host's `--vorbis-test` |

## Credits and licence

- Recompilation toolkit: **sp00nz**
  ([pcrecomp](https://github.com/sp00nznet/pcrecomp)), MIT. See
  `pcrecomp/NOTICE` and `pcrecomp/LICENSES/`.
- The host and scripts come from the Commandos recompilations, under the same
  MIT licence.
- Desperados: Wanted Dead or Alive is © THQ Nordic (originally Spellbound
  Entertainment / Infogrames). This repository contains none of its code or
  data.
