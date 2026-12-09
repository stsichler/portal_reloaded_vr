#!/usr/bin/env bash
# Runs Portal Reloaded with the mod headless on Linux: Proton, no SteamVR, no window on the
# desktop. See tools/headless/README.md.
#
#   run.sh install [Configuration]   copy the build into the game folder (default RelWithDebInfo)
#   run.sh start [game options...]   start the game headless, wait for the control connection
#   run.sh stop                      end the game, put Stefan's config and saves back
#   run.sh log                       show the mod's and the headless runtime's logs
#   run.sh screen [file.png]         capture the invisible desktop (message boxes of the game)
#
# The game folder keeps working the usual way: started from Steam (without L4D2VR_HEADLESS),
# the headless openvr_api.dll passes everything on to the real one and dxvk presents as usual.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/../.." && pwd)
STEAM=${STEAM:-$HOME/.local/share/Steam}
[ -d "$STEAM" ] || STEAM=/home/stefan/.local/share/Steam
GAME=${GAME:-$STEAM/steamapps/common/Portal Reloaded}
PROTON=${PROTON:-$STEAM/steamapps/common/Proton 11.0}
RUNTIME=${RUNTIME:-$STEAM/steamapps/common/SteamLinuxRuntime_4}
PRIVATE=${PRIVATE:-$ROOT/../portal_reloaded_vr_private}
APPID=1255980
DISPLAY_NUM=${HEADLESS_DISPLAY:-:99}
PORT=${L4D2VR_HEADLESS_PORT:-29540}
NETCON_PORT=${NETCON_PORT:-29541}
STATE=$GAME/headless
LOG=$STATE/run.log
# Own Proton prefix: the game asks the registry there whether Steam Cloud is on for it, and the
# tests say no. Players' and Stefan's prefix (compatdata/1255980) stays untouched.
PREFIX=$STEAM/steamapps/compatdata/$APPID-headless
# Stefan plays from the same folder: start saves these, stop puts them back. A `map` command
# empties SAVE (his own saves were lost that way on 2026-12-09).
KEEP=("VR/config.txt" "portalreloaded/cfg/config.cfg" "portalreloaded/cfg/video.txt" "portalreloaded/SAVE")
BACKUP=$STATE/backup

save_files() {
    rm -rf "$BACKUP"
    for item in "${KEEP[@]}"; do
        if [ -e "$GAME/$item" ]; then
            mkdir -p "$BACKUP/$(dirname "$item")"
            cp -a "$GAME/$item" "$BACKUP/$item"
        fi
    done
    touch "$BACKUP/complete"
}

restore_files() {
    [ -d "$BACKUP" ] || return 0
    # Without the mark the backup broke off before the game started: nothing to put back.
    if [ -f "$BACKUP/complete" ]; then
        for item in "${KEEP[@]}"; do
            rm -rf "${GAME:?}/$item"
            if [ -e "$BACKUP/$item" ]; then cp -a "$BACKUP/$item" "$GAME/$item"; fi
        done
        echo "put back: ${KEEP[*]}"
    fi
    rm -rf "$BACKUP"
}

port_open() { (exec 3<>"/dev/tcp/127.0.0.1/$1") 2>/dev/null; }

install() {
    local config=${1:-RelWithDebInfo}
    cd "$ROOT"
    mkdir -p "$GAME/bin" "$GAME/VR"
    cp "$config/d3d9.dll" "$GAME/bin/"
    [ -f "$config/d3d9.pdb" ] && cp "$config/d3d9.pdb" "$GAME/bin/"
    cp "$config/headless/openvr_api.dll" "$GAME/bin/openvr_api.dll"
    cp thirdparty/openvr/bin/win32/openvr_api.dll "$GAME/bin/openvr_api_real.dll"
    cp L4D2VR/manifest.vrmanifest L4D2VR/portal_reloaded_vr_capsule_main.png "$GAME/VR/"
    cp L4D2VR/config.txt "$GAME/VR/config.default.txt"
    cp -r L4D2VR/SteamVRActionManifest "$GAME/VR/"
    if [ ! -d "$GAME/portal2_dlc3" ] && [ -d "$PRIVATE/portal2_dlc3" ]; then
        cp -r "$PRIVATE/portal2_dlc3" "$GAME/"
    fi
    echo "installed $config into $GAME"
}

start() {
    if pgrep -f 'Portal Reloaded/portal2.exe' >/dev/null; then
        echo "the game is already running"; exit 1
    fi
    # Without Steam the game stops at an (invisible) message box "Steam is not running".
    pgrep -f 'steamrt64/steam' >/dev/null || { echo "Steam must be running (e.g. steam -silent)"; exit 1; }
    if ! pgrep -f "Xvfb $DISPLAY_NUM" >/dev/null; then
        setsid Xvfb "$DISPLAY_NUM" -screen 0 1280x720x24 -nolisten tcp >/dev/null 2>&1 &
        sleep 1
    fi
    mkdir -p "$STATE" "$PREFIX"
    if [ -f "$BACKUP/complete" ]; then
        echo "files of the last test not put back yet: run.sh stop"; exit 1
    fi
    save_files
    rm -f "$GAME/openvr_headless.log" "$GAME/portalreloaded/console.log"
    printf 'Windows Registry Editor Version 5.00\r\n\r\n[HKEY_CURRENT_USER\\Software\\Valve\\Steam\\Apps\\%s]\r\n"Cloud"=dword:00000000\r\n' \
        "$APPID" >"$STATE/nocloud.reg"
    setsid "$0" _launch "$@" >"$LOG" 2>&1 &
    echo $! >"$STATE/pid"
    for _ in $(seq 120); do
        if port_open "$PORT"; then
            echo "running: control 127.0.0.1:$PORT, console 127.0.0.1:$NETCON_PORT (tools/headless/ctl.py)"
            return
        fi
        if ! kill -0 "$(cat "$STATE/pid")" 2>/dev/null; then
            echo "the game ended during start, see $LOG"; tail -5 "$LOG"; exit 1
        fi
        sleep 1
    done
    echo "no control connection after 120 s, see $LOG and: run.sh log"; exit 1
}

# In a session of its own (start), so that stop ends Proton and the game together.
launch() {
    cd "$GAME"
    export DISPLAY=$DISPLAY_NUM L4D2VR_HEADLESS=1 L4D2VR_HEADLESS_PORT=$PORT
    export WINEDLLOVERRIDES="d3d9=n,b;openvr_api=n"
    export STEAM_COMPAT_CLIENT_INSTALL_PATH=$STEAM STEAM_COMPAT_DATA_PATH=$PREFIX
    export STEAM_COMPAT_INSTALL_PATH=$GAME SteamAppId=$APPID SteamGameId=$APPID
    proton() { "$RUNTIME/_v2-entry-point" --verb=waitforexitandrun -- "$PROTON/proton" waitforexitandrun "$@"; }
    proton regedit /S "$STATE/nocloud.reg"
    proton "$GAME/portal2.exe" +r_hunkalloclightmaps 0 -novid -nosound -condebug -netconport "$NETCON_PORT" "$@"
}

stop() {
    if [ -f "$STATE/pid" ]; then
        kill -TERM -- "-$(cat "$STATE/pid")" 2>/dev/null || true
        rm -f "$STATE/pid"
    fi
    pkill -f 'Portal Reloaded/portal2.exe' 2>/dev/null || true
    for _ in $(seq 20); do
        pgrep -f 'Portal Reloaded/portal2.exe' >/dev/null || { echo "stopped"; restore_files; return; }
        sleep 0.5
    done
    pkill -KILL -f 'Portal Reloaded/portal2.exe' || true
    sleep 1
    echo "killed"
    restore_files
}

screen() {
    local file=${1:-$STATE/screen.png}
    DISPLAY=$DISPLAY_NUM import -window root "$file"
    echo "$file"
}

log() {
    echo "== $GAME/l4d2vr_debug.log"; tail -n 40 "$GAME/l4d2vr_debug.log" 2>/dev/null || true
    echo "== $GAME/openvr_headless.log"; tail -n 40 "$GAME/openvr_headless.log" 2>/dev/null || true
    echo "== $GAME/portalreloaded/console.log"; tail -n 40 "$GAME/portalreloaded/console.log" 2>/dev/null || true
}

cmd=${1:-}
shift || true
case $cmd in
    install) install "$@" ;;
    start) start "$@" ;;
    _launch) launch "$@" ;;
    stop) stop ;;
    log) log ;;
    screen) screen "$@" ;;
    *) sed -n '2,13p' "$0"; exit 1 ;;
esac
