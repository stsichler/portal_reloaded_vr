# Headless tests on Linux

Builds the mod on Linux and runs Portal Reloaded with it under Proton, without headset, SteamVR or a window on the desktop. Poses, buttons and console commands come from a script; screenshots show what the headset would get.

**Normal play is unaffected.** The headless OpenVR runtime (`bin\openvr_api.dll`) and the dxvk patch only act with `L4D2VR_HEADLESS=1`, which only `run.sh start` sets. Started from Steam, the game uses SteamVR (`bin\openvr_api_real.dll`) and presents as usual.

**Nothing goes to Steam Cloud.** Tests run in a Proton prefix of their own (`compatdata/1255980-headless`) where Steam Cloud is off for the game (`cl_cloud_settings 0`). Steam must still be running: without it the game stops at a "Steam is not running" box.

## Setup (once)

- [msvc-wine](https://github.com/mstorsjo/msvc-wine) with VS 17 for x86 in `~/opt/msvc`: `vsdownload.py --accept-license --major 17 --architecture x86 --dest ~/opt/msvc`, then `install.sh ~/opt/msvc` (needs `msitools`).
- `xvfb`, Portal Reloaded in Steam with Proton forced (Windows version), Steam running.
- dxvk patched as in the CI (`dxvk-patches/`).

## Use

```
tools/headless/build.sh                 # d3d9.dll (MSBuild) and the headless openvr_api.dll
tools/headless/run.sh install           # into the game folder
tools/headless/run.sh start             # game without window; waits for the control port
tools/headless/ctl.py con map sp_a1_pr_map_003
tools/headless/ctl.py screenshot test1  # <game>/headless/test1_left.png, _right.png, _overlay.png, _window.png
tools/headless/run.sh log               # l4d2vr_debug.log and openvr_headless.log
tools/headless/run.sh stop
```

`run.sh screen` captures the invisible desktop, e.g. for message boxes of the game.

## Commands (`ctl.py`, one per line; `ctl.py - < script`)

| Command | Effect |
|---|---|
| `hmd x y z [pitch yaw roll]` | headset pose: meters, degrees; +Y up, −Z forward, yaw left, pitch up |
| `hand left\|right x y z [pitch yaw roll]` | controller pose |
| `glide hmd\|left\|right x y z pitch yaw roll N` | move evenly to that pose over N frames (like a real head) |
| `button NAME 0\|1`, `press NAME [frames]` | digital action, e.g. `Jump`, `PrimaryAttack` (last part of the path is enough) |
| `axis NAME x [y]` | analog action, e.g. `axis Walk 0 1` |
| `aim left\|right u v` | point the controller at a spot of the menu overlay (0…1 from its top left) |
| `laser [down\|up\|click [frames]]` | SteamVR's laser mouse: the trigger of the pointing controller; alone: where the laser is (overlay mouse coordinates) |
| `scroll N` | the thumbstick of the pointing controller, N notches (+ up) |
| `wait N` | wait for N frames |
| `fps N` | frame rate of the simulated headset (default 90) |
| `screenshot NAME [scale]` | next submitted eyes and visible overlays as PNG (default half size); `_window`: the back buffer at full size, which the window would show scaled to its size (vsync-free, unscaled) |
| `status`, `actions` | frame, overlays; known actions |
| `con COMMAND` | console command to the game (`-netconport`) |
| `sleep S` | wait S seconds (scripts only) |
