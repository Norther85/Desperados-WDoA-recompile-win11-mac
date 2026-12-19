# macOS: a lifted Win32 game as a native Mac app

A pcrecomp lift is C. On Windows, `runtime/native32` hosts it by handing its
imports to the real Win32. On a Mac the same C is compiled for Apple silicon
(or Intel) and `runtime/win32hle` answers the imports itself, on POSIX, SDL2
and ffmpeg. There is no Windows, Wine or emulator in between. A port is one small
file, `mac/port.c`; `tools/macport/macport.py` does the rest, one command a
step:

| Step | Command (from the project folder) | What it makes |
|---|---|---|
| 1 | `macport.py doctor [--fix]` | checks Xcode's tools, Homebrew (cmake ninja pkgconf sdl2 sdl2_ttf ffmpeg) and `pcrecomp/.venv` (pefile and capstone, as `requirements.txt` pins them) |
| 2 | `macport.py disc GAME.cue --out ../cd/disc` | the CD as a folder the game sees as drive D: |
| 3 | `macport.py census game/GAME.EXE` | every import, COM class and middleware the game wants, and which ones win32hle lacks |
| 4 | `macport.py init . --title "..." --exe GAME.EXE` | `mac/port.c`, a Mac branch in `CMakeLists.txt`, `mac/macport.json` |
| 5 | `macport.py build .` | `build-mac/<target>`, a native arm64 program |
| 6 | `macport.py smoke .` | a timed headless run: pictures, sound, and what failed (`build-mac/smoke/report.md`) |
| 7 | `macport.py run .` | the game, in a window |
| 8 | `macport.py app .` | `build-mac/<Title>.app`, opened with a double click |

`macport.py all .` runs census, build, smoke and app. Run it as
`python3 -I ../pcrecomp/tools/macport/macport.py ...`: it reads game files,
which are untrusted data. The lift itself (`tools/rebase.py`, `catalog.py`,
`run_lift.py`) is the project's own, the same as on Windows; the Mac steps begin
where `src/recomp/gen/` and `work/rebased/<exe>` exist.

Commandos: Behind Enemy Lines (`commandos-recomp/`) was the first game through
this pipeline. It plays its intro and mission movies, menus, briefings and
missions, with its music, speech and effects. For it, `build-mac.sh` at the top
of the repository does every step, from GOG's installer to the `.app`
(README.md).

## What the game sees

- **C:\\** is the game's folder (`--game`), and the current directory.
  **D:\\** is the CD (`--cd`, the folder `disc` made). It reports itself as a CD-ROM
  drive with the disc's own label and serial number, and its files are the disc's
  files. A file whose extent reaches past the data track (a copy-protection decoy)
  reads from the image, so a check that reads the decoy gets the bytes it
  expects. The audio tracks play through Miles' redbook calls and
  `hle_cd_*`. **Z:\\** is the Mac's `/`.
- **The registry** starts with what `port.c` lists (what the game's installer
  wrote), then what the game wrote itself in earlier runs.
- **`--data DIR`** takes every write (saves, settings, the registry, crash
  reports) and leaves the game's folder as it was. A `.app` sets it to
  `~/Library/Application Support/<the app's name>`.

## mac/port.c

```c
static const apphost_reg registry[] = {
    { APPHOST_HKLM, "SOFTWARE\\Pyro\\Commandos\\1.0", "DirCd", "$GAME" },
    { 0, NULL, NULL, NULL },
};
static void setup(int argc, char **argv) { hle_mss_waveout_only = 1; }
static const apphost_game game = {
    .title = "Commandos: Behind Enemy Lines", .id = "commandos", .exe = "Comandos.exe",
    .registry = registry, .setup = setup,
};
int main(int argc, char **argv) { return apphost_main(&game, argc, argv); }
```

`init` writes this skeleton and lists the `SOFTWARE\...` keys the exe names. What
else can go in it:

- `.shims`: the port's own answers to imports. They are registered before
  win32hle's, so the port's version wins.
- `.option` and `.usage`: options of the game's own.
- `setup()`: win32hle knobs set before the game starts (`hle_mss_waveout_only`).
- The bodies `run_lift.py` leaves out (`HOST_BODIES`, written by hand in the
  Windows host's `src/runtime/`): the Mac port needs them too, as files beside
  `port.c` added to `SOURCES`. `init` warns when a project has any.

## mac/macport.json

```json
{ "game": "game", "cd": "../cd/disc",
  "smoke": { "seconds": 66, "shots": [6, 30, 62],
             "input": ["--key", "3", "esc", "--click", "7", "316", "160", "--key", "12", "enter"] } }
```

The paths are relative to the project. `input` is the script that gets the
game past its intro and menus: `--key S KEY` (esc, enter, space, a letter, f1...),
`--click S X Y` in the game's own pixels, `--quit S`. `smoke` runs the game
headless for `seconds`, with `--shot` at each of `shots`.

## The smoke test

```
- imports: all answered
- run: ran the whole 66 s (at the end: in lifted sub_005C6850, last import PeekMessageA)
- files it looked for and did not find (2; many are only probes): OUTPUT\QLOAD.SAV, ...
- sound: sound in 61 of 63 s (0-6 s, 7-10 s, 11-63 s), loudest -8 dBFS at 2 s: sound.wav
- picture at 62 s: a picture, 640x480, 748 colours: build-mac/smoke/shot_062s.png
```

It captures what reaches the sound device (SDL's disk driver) as
`smoke/sound.wav`, and calls a screenshot BLANK when it has 4 colours or fewer.
It also lists imports that are unanswered or that the game called anyway (`FATAL`),
COM classes this host lacks (with the class's name when it knows it),
GetProcAddress misses, and the crash, if there was one. The run's log
(`smoke/run.log`) traces every file open (`HLE_FILETRACE=1`).

## The program's options

| Option | |
|---|---|
| `--game DIR`, `--cd DIR`, `--data DIR` | the drives and where writes go (above) |
| `--rebased DIR` | where `tools/rebase.py` put the exe (default `work/rebased`) |
| `--fullscreen`, `--scale MODE` | F11 toggles full screen, F12 the scaling; Ctrl+Cmd lets go of the mouse |
| `--headless` | no window: for tests |
| `--dry` | bind the imports, list what is not answered, stop |
| `--strict` | stop at the bind if anything is not answered (by default a stub names itself when called) |
| `--watchdog S` | after S seconds, say where the game is and stop (exit code 4) |
| `--shot S FILE`, `--key S KEY`, `--click S X Y`, `--move S DX DY`, `--quit S` | the test script, at S seconds (`--move`: an SDL game's mouse moved by DX,DY points, as relative mouse mode gives it) |
| `--trace` | every import call |

Variables: `HLE_FILETRACE=1` logs file opens (`2` also logs reads and seeks),
`HLE_MSSTRACE=1` logs Miles, `HLE_MOVIETRACE=1` logs ActiveMovie,
`HLE_MSGTRACE=1` logs the messages a window procedure gets, and
`HLE_PACETRACE=1` logs how a game holds its frames back (below).

## When a game stops

- `[bind] not answered: X` (from `--dry` or the census): an import nothing answers.
  Write it in win32hle, in the module for its DLL (`user32.c`, `kernel32_ext.c`,
  ...), or in the port's own `.shims` if only this game needs it.
- `[win32hle] FATAL: unimplemented import X ... called from guest 0x...`: the
  game called one of those.
- `CoCreateInstance({...}): no such class on this host`: a COM class to write
  (`hle_com_register_class`). A game can report this as something else entirely:
  Commandos shows "insert the CD" when a movie won't open.
- A crash prints the signal, the guest address (`si_addr` minus the memory base),
  the registers, the last import, the last indirect calls and a native backtrace,
  and writes `<id>_crash.log`. A fault at a small guest address is usually a
  game reading a middleware structure the host doesn't fill in.
- `[watchdog] N s: in lifted sub_X, last import Y` says where a game that hangs
  is stuck.
- A crash whose last indirect call went to an address with no lifted function
  (`ICALL: unresolved VA`): the catalog missed a function that is only reached
  through a pointer, such as a C++ virtual method. Such a call returns without
  taking its arguments off the stack, and the game crashes a little later.
  `tools/macport/liftcheck.py <rebased exe> <entries.json> <gen dir>` (with the
  .venv's Python) lists the pointers into the code that no lifted function
  covers. Lift again with the real ones as extra entries. Commandos'
  `run_lift.py` keeps them in `extra-entries.json`, under the sha256 of the exe
  they belong to, and also reads `work/<exe>.extra-entries.json`
  (`{"exe_sha256": "...", "entries": ["0x..."]}`) for a list being tried out.

## When a game runs too fast or too slow

`HLE_PACETRACE=1` prints, every 5 s and for each thread, the Sleeps the game
makes: how many a second, how long it asked for, how late they woke, and how far
apart they came. A game that sleeps out each frame makes one a frame, so that is
its frame rate. It also prints its waits for the vertical blank and how often the
screen changed. Find the game's own target before changing anything: Commandos'
1998 pre-release sleeps each frame out to 40 ms (25 a second), and its 2009
release to 50 ms (20 a second).

Sleep wakes on time: macOS's timer coalescing woke a plain `usleep` 3.6 to
4.8 ms late at any QoS, so the host sleeps on a kqueue timer marked critical
(`hle_sleep_us`, 0.03 ms late). `WaitForVerticalBlank` waits for the next blank
of a 59.94 Hz display.

## The .app

```
Commandos - Behind Enemy Lines.app/Contents/
  MacOS/commandos              the program
  Resources/game/              the game's folder
  Resources/rebased/           the exe, mapped at its own base
  Resources/commandos.icns     the exe's own icon
```

A game played from its CD also has `Resources/disc/`, the CD folder, and
`Resources/game` is then a link to the CD's own folder in it, so the files are
not stored twice.

Started from a `.app`, the program takes these as its defaults. Its writes and
its log go to `~/Library/Application Support/<name>`. On an APFS volume the game's
files are cloned in, so they take no extra space; `--link` links them instead.
The bundle is signed ad hoc. It uses Homebrew's SDL2 and ffmpeg in `/opt/homebrew`,
so it runs on Macs that have them. It holds your copy of the game's files: it's
for you, not for sharing.

## What Commandos needed

The census found 51 imports missing. Once they were written, these four were
what stopped the game:

1. **The registry.** `SOFTWARE\Pyro\Commandos\1.0` `DirCd`/`DirIns`. Without them it
   stops at start-up with "DIRECTX 5 NOT FOUND".
2. **Miles' insides.** Given DirectSound, Commandos reads Miles' SAMPLE and
   driver structures (the sample's DirectSound buffer at +0x8B0) and faults.
   `hle_mss_waveout_only = 1` makes the first `AIL_waveOutOpen` fail, so the game
   asks for waveOut and uses only Miles' API. Its music streams from WARGAME.DIR
   through `AIL_open_stream("\\\\<handle>")`. Miles opens the .wav at that file
   handle's position, as `mss.c` now does.
3. **The CD.** At the start of a mission the game looks for a CD-ROM drive
   holding TBTP.AFP and reads four bytes from four decoy files whose extents
   reach the disc's second data track. `disc.json`'s `partial` list serves those
   reads from the image.
4. **The movies.** Its movies are Cinepak .avi files played through ActiveMovie's
   multimedia streams (`amstream.c`, on ffmpeg). A movie that fails to open
   makes the game show "insert the CD".

It has redbook code, but this version never opens the CD with it: its music is
the WARGAME.DIR streams, as on Windows.

That CD turned out to hold a pre-release build, with saving switched off. The
port now plays the 2009 release (the GOG copy), which needs no CD. Its newer
runtime asked for 9 more imports, among them `SHGetFolderPathA`: it keeps
settings and saves in `My Documents\Pyro Studios\Commandos\OUTPUT`. The host
gives the user's folders a drive of their own, `U:`, in `User/` under the data
folder (`hle_set_profile`). Its shortcut keys (C to lie down, S to stand up)
needed `MapVirtualKeyA(vk, MAPVK_VK_TO_CHAR)` to give a letter as its capital,
as Windows does. Its men run to a place double-clicked: its window class has
`CS_DBLCLKS`, so it waits for `WM_LBUTTONDBLCLK`, which `hle_input_mouse` now
makes as Windows does (the same button again within 500 ms and 4 by 4 pixels).

## What Desperados needed

Desperados: Wanted Dead or Alive (GOG 1.0.2, THQ Nordic's 2018 re-release)
brings its own `SDL2.dll` and draws with OpenGL 3.1. It was the first port to
need these:

1. **SDL2 and OpenGL answered**: `sdl2.c` on the host's SDL2, `opengl.c`, and
   `glthunks.c` (made by `tools/macport/glthunks.py`) for every function the
   game gets from `SDL_GL_GetProcAddress`. The game opens its own window
   (`own_window` in its `apphost_game`), so the host opens none. The port's
   presenter (`desperados-recomp/mac/glpresent.c`) stands between the game and
   its window through `hle_sdl_*_hook`.
2. **The picture in a framebuffer.** The game draws into what it takes for the
   window. `hle_gl_framebuffer_hook` turns its binding of framebuffer 0 into
   the presenter's 1024x768 one, and at each swap the presenter scales that
   into the window.
3. **The swap with framebuffer 0 bound.** macOS's OpenGL (on Metal) presents
   the window's back buffer only if the window's framebuffer is the one bound
   at `SDL_GL_SwapWindow`. With the game's bound, the window stayed black,
   though the picture could be read back from it. The presenter makes the swap
   itself and then gives the game its bindings back.
4. **A window the picture's size.** The game asks for a fullscreen window at
   the desktop's size. It gets a resizable one the size of its picture, and
   its own Alt+Enter (F11, Cmd+F) switches to the desktop's fullscreen.
5. **The C runtime's printf.** A bare `%d` read on past its spec, so the
   quicksave's name and the main menu's button labels came out wrong.
6. **`SDL_GetPrefPath`.** The game keeps its profiles, saves and language
   there. `U:` is made and mapped when the game asks for it.
7. **The mouse at the Mac's speed.** The game keeps its own cursor, in the
   pixels of its 1920x1080 picture, and moves it by the mouse's movement
   alone (relative mode); it clicks where that cursor is. The Mac gives the
   movement in points with its pointer acceleration in, so the presenter turns
   it into picture pixels per point on the screen, and the cursor goes as far
   as the Mac's pointer would. One step per point had made it about half as
   fast in the 1024-wide window and in full screen.

## Still to do in win32hle

Miles' MIDI/XMIDI sequences and 3D providers, Smacker, DirectPlay, Direct3D
before 6, DirectDraw 7, DirectMusic, OpenGL in a window the host made (an SDL2
game's own OpenGL is answered), Glide. Run the census on a game first: it
lists which of these that game needs.
