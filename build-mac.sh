#!/bin/bash
# build-mac.sh - Desperados: Wanted Dead or Alive, static recompilation, start
# to finish on a Mac (Apple silicon, or Intel). build.ps1's Mac twin.
#
#   1. Checks what the build needs: the Xcode command line tools, Homebrew
#      with cmake, ninja, pkgconf, sdl2 and sdl2_ttf (and innoextract, to
#      unpack the installer), and a Python 3.10+ with pefile and capstone in
#      pcrecomp/.venv. What Homebrew and pip can get, it gets (--check: it
#      only says; --no-deps: it stops instead).
#   2. Finds your game: --game DIR, else desperados-recomp/game, else
#      extract/gog, else the GOG installer in cd/ (setup_desperados_*.exe)
#      unpacked there with innoextract (never run).
#   3. Recompiles desperados.exe to C and builds the native program:
#      rebase -> catalog -> lift -> build. A stage whose inputs have not
#      changed since its last run is skipped (--force redoes them all).
#   4. Checks the program: it maps the game and answers every import.
#   5. Makes "Desperados - Wanted Dead or Alive.app" in
#      desperados-recomp/build-mac, the game inside it; --install copies it
#      to /Applications (--install-dir DIR: elsewhere).
#
# Nothing of the game is downloaded or uploaded: the C is made from your copy
# and stays on this Mac. Homebrew and pip fetch only the build tools.
#
#   ./build-mac.sh                     find or unpack the game, build, make the .app
#   ./build-mac.sh --check             what is there and what is missing, nothing else
#   ./build-mac.sh --game DIR          the game's folder (desperados.exe and data/)
#   ./build-mac.sh --installer FILE    a GOG setup_desperados_*.exe to unpack
#   ./build-mac.sh --install           also copy the .app into /Applications
#   ./build-mac.sh --install-dir DIR   ...or into DIR
#   ./build-mac.sh --link              the .app links the game's folder instead of holding a copy
#   ./build-mac.sh --run               start the game when it is built
#   ./build-mac.sh --force             redo every stage
#   ./build-mac.sh --debug             a Debug build
#   ./build-mac.sh --no-deps           install nothing; stop if something is missing
#   ./build-mac.sh --allow-unknown-exe build from an exe that is not the known GOG 1.0.2 one
#
# (macOS's own bash is 3.2: this script keeps to it.)
set -euo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
PROJ="$ROOT/desperados-recomp"
PCRECOMP="$ROOT/pcrecomp"
WORK="$PROJ/work"
LOGS="$WORK/logs"
BUILD_DIR="$PROJ/build-mac"
VENV="$PCRECOMP/.venv"
EXE_NAME=desperados.exe
KNOWN_SHA=30ca9b806318a3fee99b28529bd502f4a87b5699b7bc5f3422ffd6b0d9221b06   # GOG 1.0.2 (22409)
APP_NAME="Desperados - Wanted Dead or Alive"
APP="$BUILD_DIR/$APP_NAME.app"
FORMULAS="cmake ninja pkgconf sdl2 sdl2_ttf"
MIN_FREE_GB=6           # the unpacked game (2 GB), the C (0.3 GB), the build (1 GB), room

GAME_ARG="" INSTALLER_ARG="" CHECK_ONLY=0 NO_DEPS=0 FORCE=0 BUILD_TYPE=RelWithDebInfo
INSTALL=0 INSTALL_DIR=/Applications LINK=0 RUN=0 ALLOW_UNKNOWN=0

usage() { sed -n '2,/^# (macOS/p' "$0" | sed -e 's/^# \{0,1\}//' -e '$d'; }
while [ $# -gt 0 ]; do
    case "$1" in
        --game) GAME_ARG="${2:?--game needs a folder}"; shift ;;
        --installer) INSTALLER_ARG="${2:?--installer needs a file}"; shift ;;
        --check) CHECK_ONLY=1 ;;
        --no-deps) NO_DEPS=1 ;;
        --force) FORCE=1 ;;
        --debug) BUILD_TYPE=Debug ;;
        --install) INSTALL=1 ;;
        --install-dir) INSTALL=1; INSTALL_DIR="${2:?--install-dir needs a folder}"; shift ;;
        --link) LINK=1 ;;
        --run) RUN=1 ;;
        --allow-unknown-exe) ALLOW_UNKNOWN=1 ;;
        -h|--help) usage; exit 0 ;;
        *) echo "build-mac.sh: unknown option $1 (--help lists them)" >&2; exit 2 ;;
    esac
    shift
done

# ----------------------------------------------------------------- output
if [ -t 1 ]; then C_STEP=$'\033[36m' C_OK=$'\033[32m' C_WARN=$'\033[33m' C_BAD=$'\033[31m' C_DIM=$'\033[90m' C_END=$'\033[0m'
else C_STEP="" C_OK="" C_WARN="" C_BAD="" C_DIM="" C_END=""; fi
step() { printf '\n%s== %s%s\n' "$C_STEP" "$1" "$C_END"; }
ok()   { printf '  %s[ ok ]%s %s\n' "$C_OK" "$C_END" "$1"; }
warn() { printf '  %s[warn]%s %s\n' "$C_WARN" "$C_END" "$1"; }
bad()  { printf '  %s[MISS]%s %s\n' "$C_BAD" "$C_END" "$1"; }
info() { printf '         %s%s%s\n' "$C_DIM" "$1" "$C_END"; }
die()  { printf '\n%serror:%s %s\n' "$C_BAD" "$C_END" "$1" >&2; exit 1; }

sha256() { shasum -a 256 "$1" | cut -d' ' -f1; }

# --------------------------------------------------------- the game folder
valid_game() { [ -n "$1" ] && [ -f "$1/$EXE_NAME" ] && [ -d "$1/data" ]; }

find_installer() {
    if [ -n "$INSTALLER_ARG" ]; then
        [ -f "$INSTALLER_ARG" ] || die "$INSTALLER_ARG: no such file"
        (cd "$(dirname "$INSTALLER_ARG")" && printf '%s/%s\n' "$(pwd)" "$(basename "$INSTALLER_ARG")")
        return 0
    fi
    local f
    for f in "$ROOT"/cd/setup_desperados_*.exe; do
        [ -f "$f" ] && { printf '%s\n' "$f"; return 0; }
    done
    return 1
}

GAME=""
resolve_game() {
    if [ -n "$GAME_ARG" ]; then
        [ -d "$GAME_ARG" ] || die "$GAME_ARG: no such folder"
        GAME="$(cd "$GAME_ARG" && pwd)"
        valid_game "$GAME" || die "$GAME has no $EXE_NAME and data/ folder"
        return 0
    fi
    local d
    for d in "$PROJ/game" "$ROOT/extract/gog" "$ROOT/extract/gog/app"; do
        if valid_game "$d"; then GAME="$(cd "$d" && pwd)"; info "the game: $GAME"; return 0; fi
    done
    return 1
}

# ---------------------------------------------------------------- the tools
BREW=""
find_brew() {
    local b
    for b in "$(command -v brew 2>/dev/null || true)" /opt/homebrew/bin/brew /usr/local/bin/brew; do
        if [ -n "$b" ] && [ -x "$b" ]; then BREW="$b"; eval "$("$BREW" shellenv)"; return 0; fi
    done
    return 1
}

# A Python 3.10+ to make the venv with (not the venv's own).
BASE_PY=""
find_python() {
    local c p
    for c in python3.13 python3.12 python3.11 python3.10 python3 /opt/homebrew/bin/python3 /usr/local/bin/python3; do
        p="$(command -v "$c" 2>/dev/null || true)"
        [ -n "$p" ] || continue
        if "$p" -c 'import sys; sys.exit(sys.version_info < (3, 10))' >/dev/null 2>&1; then BASE_PY="$p"; return 0; fi
    done
    return 1
}
venv_ok() { [ -x "$VENV/bin/python" ] && "$VENV/bin/python" -c 'import sys, pefile, capstone; sys.exit(sys.version_info < (3, 10))' >/dev/null 2>&1; }

MISSING_FORMULAS=""
NEED_VENV=0
BLOCKED=0
check_requirements() {
    step 'Requirements'
    MISSING_FORMULAS="" NEED_VENV=0 BLOCKED=0

    if [ "$(uname -s)" != Darwin ]; then die "this is the Mac build; on Windows use build.ps1"; fi
    ok "macOS $(sw_vers -productVersion) on $(uname -m)"

    if xcrun --find clang >/dev/null 2>&1; then ok "Xcode command line tools ($(xcrun --find clang))"
    else bad 'Xcode command line tools'; info 'fix: xcode-select --install   (then run this again)'; BLOCKED=1; fi

    if find_brew; then ok "Homebrew ($BREW)"
    else bad 'Homebrew'; info 'fix: install it from https://brew.sh   (then run this again)'; BLOCKED=1; fi

    # the build: cmake, ninja, pkg-config, SDL2 and SDL2_ttf
    local what kind formula
    while read -r what kind formula; do
        if [ "$kind" = cmd ]; then
            if command -v "$what" >/dev/null 2>&1; then ok "$what"; continue; fi
        elif command -v pkg-config >/dev/null 2>&1 && pkg-config --exists "$what" 2>/dev/null; then
            ok "$what $(pkg-config --modversion "$what")"; continue
        fi
        bad "$what"; MISSING_FORMULAS="$MISSING_FORMULAS $formula"
    done <<'EOF'
cmake cmd cmake
ninja cmd ninja
pkg-config cmd pkgconf
sdl2 pc sdl2
SDL2_ttf pc sdl2_ttf
EOF

    # the lift: Python 3.10+ with pefile and capstone, in pcrecomp/.venv
    if venv_ok; then ok "pcrecomp/.venv: $("$VENV/bin/python" --version 2>&1), pefile, capstone"
    else
        NEED_VENV=1
        if find_python; then warn "pcrecomp/.venv with pefile and capstone: not yet (made from $BASE_PY, $("$BASE_PY" --version 2>&1))"
        else bad 'Python 3.10 or later'; MISSING_FORMULAS="$MISSING_FORMULAS python@3.12"; fi
    fi

    # the game
    if resolve_game; then
        check_exe "$GAME/$EXE_NAME"
    else
        local inst
        if inst="$(find_installer)"; then
            if command -v innoextract >/dev/null 2>&1; then ok "GOG installer $(basename "$inst") (unpacked with innoextract)"
            else ok "GOG installer $(basename "$inst")"; bad 'innoextract, to unpack it'; MISSING_FORMULAS="$MISSING_FORMULAS innoextract"; fi
        else
            bad "the game: no desperados-recomp/game, no extract/gog, no installer in cd/"
            info 'fix: --game "<folder with desperados.exe>", or put setup_desperados_*.exe in cd/'
            BLOCKED=1
        fi
    fi

    # room for the C and the build, and the game if it is still to be unpacked
    local free_kb need_gb=$MIN_FREE_GB
    [ -n "$GAME" ] && need_gb=$((MIN_FREE_GB - 2))
    free_kb=$(df -k "$ROOT" | awk 'NR == 2 { print $4 }')
    if [ "$free_kb" -ge $((need_gb * 1024 * 1024)) ]; then ok "$((free_kb / 1024 / 1024)) GB free beside the project"
    else bad "$need_gb GB free beside the project for the C and the build (have $((free_kb / 1024 / 1024)) GB)"; BLOCKED=1; fi

    MISSING_FORMULAS="${MISSING_FORMULAS# }"
    if [ "$BLOCKED" = 1 ] || [ -n "$MISSING_FORMULAS" ]; then
        printf '\n'
        [ -n "$MISSING_FORMULAS" ] && info "Homebrew gets: brew install $MISSING_FORMULAS"
        return 1
    fi
    printf '\n  %severything needed is here.%s\n' "$C_OK" "$C_END"
    return 0
}

check_exe() {
    local h
    h="$(sha256 "$1")"
    if [ "$h" = "$KNOWN_SHA" ]; then ok "$EXE_NAME is the known GOG 1.0.2 build"
    elif [ "$ALLOW_UNKNOWN" = 1 ]; then warn "$EXE_NAME is not the known build (sha256 $h); --allow-unknown-exe given"
    else
        bad "$EXE_NAME is not the known GOG 1.0.2 (22409) build (sha256 $h)"
        info 'this project was made with that build; --allow-unknown-exe tries anyway (addresses may differ)'
        BLOCKED=1
    fi
}

install_missing() {
    step 'Getting what is missing'
    if [ -n "$MISSING_FORMULAS" ]; then
        info "brew install $MISSING_FORMULAS"
        # shellcheck disable=SC2086  # a list of formulas
        "$BREW" install $MISSING_FORMULAS || die 'brew install failed (above)'
        hash -r
    fi
}

make_venv() {
    find_python || die 'no Python 3.10+ (brew install python@3.12)'
    step 'The Python tools (pcrecomp/.venv)'
    if [ ! -x "$VENV/bin/python" ]; then
        info "$BASE_PY -m venv pcrecomp/.venv"
        "$BASE_PY" -m venv "$VENV" || die "could not make $VENV"
    fi
    info 'pip install -r pcrecomp/requirements.txt (pefile, capstone)'
    "$VENV/bin/python" -m pip install --disable-pip-version-check -q -r "$PCRECOMP/requirements.txt" ||
        die 'pip install failed (above)'
    venv_ok || die "$VENV still has no pefile and capstone"
    ok "pcrecomp/.venv: $("$VENV/bin/python" --version 2>&1), pefile, capstone"
}

unpack_installer() {
    local inst out
    inst="$(find_installer)" || die 'no installer'
    out="$ROOT/extract/gog"
    step "Unpacking $(basename "$inst")"
    mkdir -p "$ROOT/extract"
    rm -rf "$out.partial"
    info "innoextract -> extract/gog (log: extract/innoextract.log)"
    innoextract --language en-US --exclude-temp -d "$out.partial" "$inst" > "$ROOT/extract/innoextract.log" 2>&1 ||
        { tail -15 "$ROOT/extract/innoextract.log"; die 'innoextract failed; see extract/innoextract.log'; }
    rm -rf "$out"
    mv "$out.partial" "$out"
    resolve_game || die "the installer held no $EXE_NAME and data/ (see extract/innoextract.log)"
    printf '%s en-US\n' "$(basename "$inst")" > "$ROOT/extract/gog.unpacked-from"
    ok "unpacked to $GAME"
    check_exe "$GAME/$EXE_NAME"
    [ "$BLOCKED" = 0 ] || die "the installer's $EXE_NAME is not the known build"
}

# --------------------------------------------------------------- the stages
# A stage is skipped when its stamp holds the same key as now: the hashes of
# its inputs. The keys chain (each stage's key holds the one before), so a new
# exe or a new toolkit redoes everything after it.
tree_key() {
    local p
    {
        for p in "$@"; do
            if [ -d "$p" ]; then
                find "$p" -type f \( -name '*.py' -o -name '*.c' -o -name '*.h' -o -name '*.cmake' \
                    -o -name '*.json' -o -name '*.txt' -o -name '*.m' \) \
                    -not -path '*/__pycache__/*' -not -path '*/.venv/*' -print0
            elif [ -f "$p" ]; then
                printf '%s\0' "$p"
            fi
        done
    } | LC_ALL=C sort -z | xargs -0 shasum -a 256 |
        sed -e "s#  $ROOT/#  #" -e 's#  /.*/#  #' | shasum -a 256 | cut -d' ' -f1   # the game's exe: its name, not where it is
}

stage() {               # name key output command...
    local name=$1 key=$2 out=$3 stamp log t0
    shift 3
    stamp="$WORK/mac-$name.stamp" log="$LOGS/$name.log"
    if [ "$FORCE" = 0 ] && [ -e "$out" ] && [ -f "$stamp" ] && [ "$(cat "$stamp")" = "$key" ]; then
        ok "$name: up to date, skipped"
        return 0
    fi
    info "$name ... (log: ${log#$ROOT/})"
    t0=$SECONDS
    if ! "$@" > "$log" 2>&1; then
        tail -25 "$log" | sed 's/^/         /'
        die "$name failed; the whole log is $log"
    fi
    [ -e "$out" ] || die "$name made no $out; see $log"
    printf '%s\n' "$key" > "$stamp"
    ok "$name: done in $((SECONDS - t0)) s"
}

PY="$VENV/bin/python"
run_rebase()  { cd "$PROJ" && DESPERADOS_GAME="$GAME" PCRECOMP="$PCRECOMP" "$PY" -I tools/rebase.py; }
run_catalog() { cd "$PROJ" && PCRECOMP="$PCRECOMP" "$PY" -I tools/catalog.py --force; }
run_lift()    { cd "$PROJ" && PCRECOMP="$PCRECOMP" "$PY" -I run_lift.py; }
run_build() {
    cd "$PROJ"
    # a new build type needs a fresh configure
    if [ -f "$BUILD_DIR/CMakeCache.txt" ] && ! grep -q "^CMAKE_BUILD_TYPE:STRING=$BUILD_TYPE\$" "$BUILD_DIR/CMakeCache.txt"; then
        rm -f "$BUILD_DIR/CMakeCache.txt" "$BUILD_DIR/build.ninja"
    fi
    cmake -S "$PROJ" -B "$BUILD_DIR" -G Ninja -DCMAKE_BUILD_TYPE="$BUILD_TYPE" && cmake --build "$BUILD_DIR"
}

build_all() {
    step 'Recompiling'
    mkdir -p "$LOGS"
    local toolkit k_rebase k_catalog k_lift
    toolkit="$(tree_key "$PCRECOMP/tools")"
    k_rebase="$(tree_key "$GAME/$EXE_NAME" "$PROJ/tools/rebase.py")"
    k_catalog="$k_rebase$(tree_key "$PROJ/tools/catalog.py" "$PROJ/tools/seeds")$toolkit"
    k_lift="$k_catalog$(tree_key "$PROJ/run_lift.py")"
    stage rebase "$k_rebase" "$WORK/rebased/$EXE_NAME" run_rebase
    stage catalog "$k_catalog" "$WORK/$EXE_NAME.functions.json" run_catalog
    stage lift "$k_lift" "$PROJ/src/recomp/gen/recomp_dispatch.c" run_lift
    # the build is always run: ninja does only what changed
    local log="$LOGS/build.log" t0=$SECONDS
    info "build ($BUILD_TYPE) ... (log: ${log#$ROOT/})"
    if ! (run_build) > "$log" 2>&1; then
        grep -E 'error|Error' "$log" | head -20 | sed 's/^/         /'
        tail -10 "$log" | sed 's/^/         /'
        die "the build failed; the whole log is $log"
    fi
    [ -x "$BUILD_DIR/desperados" ] || die "the build made no $BUILD_DIR/desperados; see $log"
    ok "build: done in $((SECONDS - t0)) s ($(du -h "$BUILD_DIR/desperados" | cut -f1) program)"
    if [ -f "$WORK/lift_stats.json" ]; then
        info "$("$PY" -I -c 'import json, sys; s = json.load(open(sys.argv[1]))[sys.argv[2]]; print("lifted %s functions, %s lift errors, %s files" % (s.get("lifted"), s.get("errors"), s.get("files")))' "$WORK/lift_stats.json" "$EXE_NAME" 2>/dev/null || true)"
    fi
}

check_program() {
    step 'Checking the program'
    local out
    if ! out="$("$BUILD_DIR/desperados" --dry --strict --game "$GAME" --rebased "$WORK/rebased" --data "$WORK/data" 2>&1)"; then
        printf '%s\n' "$out" | sed 's/^/         /'
        die 'the program did not map the game and answer every import (above)'
    fi
    printf '%s\n' "$out" | grep -E 'mapped at|imports' | sed -e 's/^/         /' || true
    ok 'it maps the game and answers every import'
}

make_app() {
    step 'The app'
    local args
    args=(app "$PROJ" --game "$GAME")
    [ "$LINK" = 1 ] && args+=(--link)
    "$PY" -I "$PCRECOMP/tools/macport/macport.py" "${args[@]}" > "$LOGS/app.log" 2>&1 ||
        { cat "$LOGS/app.log"; die 'making the .app failed (above)'; }
    [ -x "$APP/Contents/MacOS/desperados" ] || die "no $APP; see $LOGS/app.log"
    ok "$APP"
    grep -E 'icon:|its saves' "$LOGS/app.log" | sed 's/^ */         /' || true
    if [ "$LINK" = 1 ]; then info "it links the game at $GAME: keep that folder where it is"; fi
}

install_app() {
    step "Installing into $INSTALL_DIR"
    local dest="$INSTALL_DIR/$APP_NAME.app" need_kb free_kb
    mkdir -p "$INSTALL_DIR" 2>/dev/null || die "cannot make $INSTALL_DIR"
    if [ -e "$dest" ] && [ ! -x "$dest/Contents/MacOS/desperados" ]; then
        die "$dest is there and is not this build's .app: not touching it"
    fi
    if pgrep -f "$dest/Contents/MacOS/desperados" >/dev/null 2>&1; then die 'the game is running from there; quit it first'; fi
    if [ "$(stat -f %d "$APP")" = "$(stat -f %d "$INSTALL_DIR")" ]; then
        # the same disk: an APFS clone, which takes no space
        rm -rf "$dest"
        cp -c -R "$APP" "$dest" 2>/dev/null || { rm -rf "$dest"; ditto "$APP" "$dest"; } || die "copying to $dest failed"
    else
        need_kb=$(du -sk "$APP" | cut -f1)
        free_kb=$(df -k "$INSTALL_DIR" | awk 'NR == 2 { print $4 }')
        if [ -e "$dest" ]; then free_kb=$((free_kb + $(du -sk "$dest" | cut -f1))); fi
        if [ "$free_kb" -lt $((need_kb + 1024 * 1024)) ]; then
            die "$INSTALL_DIR has $((free_kb / 1024)) MB free; the .app needs $((need_kb / 1024)) MB and 1 GB to spare (--link makes a small one)"
        fi
        rm -rf "$dest"
        info "copying $((need_kb / 1024)) MB ..."
        ditto "$APP" "$dest" || die "copying to $dest failed"
    fi
    ok "$dest"
}

# ------------------------------------------------------------------- main
printf 'Desperados: Wanted Dead or Alive - static recompilation for macOS\n'

if ! check_requirements; then
    [ "$CHECK_ONLY" = 1 ] && exit 1
    [ "$BLOCKED" = 1 ] && die 'requirements missing (above) that this script cannot get by itself'
    [ "$NO_DEPS" = 1 ] && die 'requirements missing (above); --no-deps given'
    install_missing
    check_requirements || die 'still missing something (above)'
fi
[ "$CHECK_ONLY" = 1 ] && exit 0

if [ "$NEED_VENV" = 1 ]; then
    [ "$NO_DEPS" = 1 ] && die 'pcrecomp/.venv is missing; --no-deps given'
    make_venv
fi
[ -n "$GAME" ] || unpack_installer

build_all
check_program
make_app
[ "$INSTALL" = 1 ] && install_app

step 'Done'
TARGET_APP="$APP"
[ "$INSTALL" = 1 ] && TARGET_APP="$INSTALL_DIR/$APP_NAME.app"
info "play:      open \"$TARGET_APP\""
info "in place:  cd desperados-recomp && build-mac/desperados --game \"$GAME\" --data work/data"
info "keys:      F12 or Cmd+1..5 scaling, F9 or Cmd+0 colors, F11 or Cmd+F fullscreen"
info "settings:  ~/Library/Application Support/$APP_NAME/desperados_recomp.ini"
if [ "$RUN" = 1 ]; then open "$TARGET_APP"; fi
exit 0
