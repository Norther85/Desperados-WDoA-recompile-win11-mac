# Plan and status

The goal: Desperados: Wanted Dead or Alive (GOG 1.0.2) as native code, built
and installed in one step on Windows 11, the way the Commandos projects did
it; then the Mac port. This file is the state of that and what was learned.

## First pass (done)

1. **The game.** `cd/setup_desperados_wanted_dead_or_alive_1.0.2-thqn_(22409).exe`,
   unpacked with innoextract to `extract/gog/` (never run). The exe is the
   2018 THQ Nordic re-release: 32-bit, MSVC 2013 (`msvcr120`/`msvcp120`,
   DLL CRT), drawing with SDL2 + OpenGL 3.1, base 0x00400000. Its imports are
   few and modern: no DirectDraw, registry or CD checks to stand in for, so
   the host is much smaller than Commandos'.
2. **The catalogue.** 24,221 functions, 96.3% of the code range (Commandos:
   86.7%).
3. **The lift.** 24,230 functions in 61 files, 0 lift errors. Two
   unimplemented instructions remain (`bound`, `aaa`), most likely data
   decoded as code: MSVC 2013 never emits either.
4. **The build.** `build\desperados.exe`, 262 MB, ~4.5 min (generated C at /Od).
   The dry run maps the game and binds all 196 imports, none unresolved.
5. **Runs.** The boot menu, the intro movies, the loading screen and the
   start of the demo mission all show through the lifted code (SDL2 window,
   OpenGL, audio callback, the game's own log). Then it crashes (below).

## Pipeline improvements over the Commandos projects

- **`build.ps1`**: one command from nothing to an installed game:
  requirements checked (and installed with `-InstallMissing`), the game found
  (GOG registry, Steam libraries, or the installer in `cd\`), every stage
  skipped when its inputs have not changed (hash stamps in `work\*.stamp`, so
  a host change rebuilds in seconds), a dry-run self-test, then the install,
  with the original kept and `-Restore` putting it back byte-exact.
- **Drop-in host**: the recompiled exe *is* `desperados.exe`. It finds
  `desperados.recomp.img` beside itself and needs no flags, passes the game's
  own options through, is a Windows-subsystem program (no console window),
  carries the game's icon, logs to `desperados_recomp.log` and shows a
  message box on a crash.
- **CRT initializer tables found automatically** (`pcrecomp/tools/cpp/initterm.py`,
  run by `catalog.py`). The first run stopped at the first `_initterm_e`
  entry. Both Commandos projects had hand-written seeds for this; the tool
  finds those too (BCD's four, in its 47-entry inlined-loop table), so they
  can drop theirs.
- **SSE4.1/SSSE3 integer instructions in the lifter** (`lift32_sse.py`):
  `pmulld`, `pmin/pmax` (signed/unsigned b/w/d), `pabs*`, `pack*` (with
  saturation), `pmullw/pmulhw/pmulhuw`, the whole `pmovsx/pmovzx` family.
  MSVC 2013's auto-vectoriser emits them; Desperados had 88. All 38 forms were
  checked against this CPU, which ran the same bytes on the same inputs
  (scratch harness, MSVC `_emit`), and the cases are in `difftest.py` too.
- **Bisecting tools**: `--native` runs the original machine code in the host,
  `--lift-range LO HI` lifts only some functions inside it, and
  `tools/bisect_lift.py` halves the ranges automatically.

## The crash, found and fixed

The fully lifted build crashed 10-30 s in, always in the Vorbis decoder
(`sub_0042FC40`, `sub_00430760`, `sub_00418960`) with a junk object. The
chain: clicking Wanted Dead or Alive opens the intro movie; the movie
player's libvorbis rejected its sound track's setup header ("Error parsing
Vorbis stream headers; corrupt stream?"), and the player went on with the
half-made decoder.

The cause was not a lifted instruction but the bridge: MSVC 2013's
`/arch:SSE2` code calls `_libm_sse2_pow_precise` and its siblings with the
argument in `xmm0` (the exponent in `xmm1`) and the result in `xmm0`. The
bridge passes only stack arguments, and lifted code keeps XMM in `g_xmm[]`,
so `pow(entries, 1.0/dim)` in `_book_maptype1_quantvals` (`sub_004178B0`)
ran on whatever the host's XMM registers held. Fixed in pcrecomp's native32
(`x87crt.c`): the twelve `_libm_sse2_*_precise` imports now run inside the
lifted model, as `_CIpow` and friends already did.

What found it, after crash bisection stalled (the crash needed a click and
was too rare with part of the code lifted):
- `--vorbis-test FILE` in the host runs the game's own libvorbis on a
  movie's header packets (`tools/ogg_headers.py`), no game window: the
  original code returned 0, the lifted -133 (bad header), every time.
- With a deterministic failure, bisecting `--native --lift-range` on it took
  14 runs of a second each to name `sub_004178B0`.

Lesson for the next game: turn an intermittent crash into a deterministic
check of the subsystem it is in, then bisect that.

## Next

1. A longer hand-played session: a whole mission, save and load, Alt+Tab.
2. The crash at `0x0040E780` seen only in partly lifted (hybrid) runs: check
   whether it exists in the full build at all.
3. Then the Mac port.
