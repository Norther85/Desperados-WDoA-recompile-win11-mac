# Desperados: Wanted Dead or Alive — static recompilation

Desperados: Wanted Dead or Alive (Spellbound, 2001; THQ Nordic's 2018
re-release, the one GOG and Steam sell) **statically recompiled to C**, so it
runs as native code on Windows 11, and as a native Apple silicon app on
macOS. One script per system checks what the build needs and recompiles the
game from your copy: on Windows it puts the recompiled exe in place of the
original (`build.ps1`), on a Mac it makes a `.app` (`build-mac.sh`).

It is the third project built this way, after the Commandos: Behind Enemy
Lines and Beyond the Call of Duty recompilations. It uses the same toolkit
([sp00nznet/pcrecomp](https://github.com/sp00nznet/pcrecomp), MIT, kept in
`pcrecomp/`), and adds a one-step build and install (`build.ps1`,
`build-mac.sh`).

> **No game files are included, and none are downloaded for you.** You need
> your own copy. The recompiled C is generated on your machine from your copy
> and stays there: it is gitignored, like the game itself.

## Screenshots

<p align="center">
  <img src="screenshots/1.png" width="49%" alt="The main menu, in the Mac app's window">
  <img src="screenshots/2.png" width="49%" alt="The first mission, in the Mac app's window">
</p>

The Mac app on Apple silicon: the main menu and the first mission, with the
nearest scaling and the vivid look.

## Status

| | Status |
|---|---|
| Game exe identified | `desperados.exe`, GOG 1.0.2 (THQ Nordic build 22409), MSVC 2013, SDL2 + OpenGL |
| Recompiled to C | 24,230 functions, 0 lift errors, 96.3% of the code catalogued |
| Host builds | Yes, through `build.ps1` (about 9 min the first time) |
| Install / restore | Yes: drop-in `desperados.exe`, original kept, `-Restore` checked byte-exact |
| Runs | **Playable**: the menus and the movies with sound, played by hand. Not yet checked: a whole mission, save and load |
| Picture | The game draws at 1024x768, scaled like the Commandos ports: F12 scaling, F9 vivid, F11 fullscreen |
| Mac port | **Playable** on Apple silicon: a native arm64 `.app` from `build-mac.sh`, the same lifted C on pcrecomp's win32hle (SDL2, macOS's OpenGL). Menus, movies with sound and the first mission checked; F12/F9/F11 as on Windows. Not yet checked: a whole mission, save and load |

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

## macOS (Apple silicon)

The same recompiled C, built for arm64: pcrecomp's win32hle answers the
game's Windows imports (its `SDL2.dll`, `OPENGL32.dll` and Visual C++ 2013
runtime among them) on Homebrew's SDL2 and the Mac's own libc, and the game's
OpenGL 3.1 draws through macOS's OpenGL. From Terminal in this folder:

```bash
./build-mac.sh
```

It goes through the same steps as `build.ps1`:

1. **Checks the requirements**: the Xcode command line tools
   (`xcode-select --install`), [Homebrew](https://brew.sh), and through it
   cmake, ninja, pkgconf, sdl2 and sdl2_ttf (and innoextract to unpack the
   installer), and a Python 3.10+. It installs the missing Homebrew formulas
   and makes `pcrecomp/.venv` with `pefile` and `capstone` (pip).
   `--check` only reports; `--no-deps` stops instead of installing.
2. **Finds the game**: `--game DIR` if given, else `desperados-recomp/game`,
   else `extract/gog`, else the GOG installer in `cd/`, which it unpacks into
   `extract/gog` with innoextract (it never runs the installer). The exe must
   be the GOG 1.0.2 one (its checksum), unless `--allow-unknown-exe`.
3. **Recompiles**: rebase → catalog → lift → build. On an Apple M4 the
   whole first run, from a fresh clone and the installer to the app, takes
   about 4 minutes (the catalog 2, the lift 1, the build under 1). A stage
   whose inputs have not changed is skipped (`--force` redoes them all), and
   the build itself is incremental. Logs are in `desperados-recomp/work/logs/`.
4. **Checks** that the program maps the game and answers every import.
5. **Makes the app**: `desperados-recomp/build-mac/Desperados - Wanted Dead
   or Alive.app`, with the game inside it (an APFS clone, so on the same disk
   it takes no extra space). `--install` copies it into `/Applications`
   (`--install-dir DIR` elsewhere; `--link` makes a small app that points at
   the game's folder instead).

| | |
|---|---|
| `--check` | check the requirements, nothing else |
| `--no-deps` | install nothing; stop if something is missing |
| `--game DIR` | the folder with `desperados.exe` and `data/` |
| `--installer FILE` | a GOG `setup_desperados_*.exe` to unpack |
| `--install`, `--install-dir DIR` | also copy the app into `/Applications`, or DIR |
| `--link` | the app links the game's folder instead of holding a copy |
| `--run` | start the game when it is built |
| `--force` | redo every stage |
| `--debug` | a Debug build |

Open the app as any other. It is signed ad hoc on this Mac and loads
Homebrew's SDL2 libraries at run time, so it is for the Mac that built it, not
for sharing. The game's saves, its profiles and the log go to
`~/Library/Application Support/Desperados - Wanted Dead or Alive/`.

The window is the size of the picture the game draws (1024x768) and can be
resized; the picture is scaled into it with the same scalings and look as on
Windows:

| Key | |
|---|---|
| F12, or Cmd+1 … Cmd+5 | scaling: sharp (default), smooth, CRT, nearest, integer |
| F9, or Cmd+0 | color: natural or vivid |
| F11, or Cmd+F | fullscreen (the desktop's, no mode change) and back |

On a Mac keyboard the F keys may need fn, and macOS may keep F11 for itself;
the Cmd keys always work. The game's cursor goes as far as the Mac's pointer
would, with its acceleration, in a window or full screen. The choice is kept
in `desperados_recomp.ini` in that folder, `[display]`: `scale`, `vivid`,
`fullscreen` and `resolution` (as on Windows), and `mouse_speed` (1 is the
Mac's pointer; 1.5 is half again as fast). The command line wins:
`--scale NAME`, `--look natural|vivid`, `--fullscreen`, `--window`,
`--resolution WxH|native`, `--mouse-speed X`.

For development, run it in place:

```bash
cd desperados-recomp
build-mac/desperados --game game --data work/data
build-mac/desperados --game game --data work/data --window --move 8 -376 97 --click 9 0 0 --shot 40 work/menu.png --quit 42
```

`--shot S FILE`, `--key S KEY`, `--click S X Y`, `--move S DX DY` and
`--quit S` script a run. The game clicks where its own cursor is, which starts
at the top middle of the launcher, so the second line moves it onto the
English flag (in points, for the 1024x768 window) before clicking; the main
menu is up by 40 s. Leave the mouse alone meanwhile: the game takes it.
`--dry` only maps the game and binds its imports, `HLE_FILETRACE=1` logs
every file the game opens and `GLP_LOG_MOUSE=1` every mouse movement. A crash
writes `desperados_crash.log` in the data folder, naming the lifted function.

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
build.ps1, build.cmd   the one-step build on Windows: requirements, recompile, install, restore
build-mac.sh           the one-step build on a Mac: requirements, recompile, the .app
pcrecomp/              the recompiler toolkit, the native32 runtime and win32hle (from the Commandos projects)
desperados-recomp/     this game's project: lifting scripts, the Windows host, the Mac port (mac/)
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
| `desperados-recomp/mac/port.c`, `mac/glpresent.c` | the Mac port: the game on pcrecomp's apphost, and the presenter that scales its OpenGL picture into the window |
| `pcrecomp/tools/macport/macport.py` | pcrecomp's Mac steps (doctor, build, smoke, run, app); `build-mac.sh` uses its `app`. See `pcrecomp/docs/MACOS.md` |

## Credits and licence

- Recompilation toolkit: **sp00nz**
  ([pcrecomp](https://github.com/sp00nznet/pcrecomp)), MIT. See
  `pcrecomp/NOTICE` and `pcrecomp/LICENSES/`.
- The host and scripts come from the Commandos recompilations, under the same
  MIT licence.
- Desperados: Wanted Dead or Alive is © THQ Nordic (originally Spellbound
  Entertainment / Infogrames). This repository contains none of its code or
  data.
