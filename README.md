<div align="center">
  <p>
    <a align="center">
      <img width="auto" src="https://raw.githubusercontent.com/stsichler/portal_reloaded_vr/reloaded/imgs/logo.png"></a>
  </p>
</div>

# Portal Reloaded VR Mod
Play [Portal Reloaded](https://store.steampowered.com/app/1255980/Portal_Reloaded/) in VR with SteamVR, on Windows or Linux (Proton).

This game contains flashing lights and fast motion sequences.

> [!WARNING]
> **Co-op may not work properly.** The connection drops after a few minutes ("No Steam logon"), even without the mod, so co-op could not be tested thoroughly. This is a [known bug at Valve](https://github.com/ValveSoftware/portal2/issues/471).

## Things that work
* Stereo view, head tracking, roomscale
* Menu as headset overlay: laser pointer or stick
* Walking where the controller points or where you look; snap or smooth turning; jumping, crouching
* You duck when you crouch for real, unless you play seated
* Arms and hands; the portal gun lies in your hand: aim dot or laser; the time portal with the other hand
* Picking up cubes; pressing buttons with your hand or the gun
* The player has your body height; playing seated
* View turns with the portal you pass through
* Comfort options, see [If you feel sick](#if-you-feel-sick)
* HUD, hints with the VR buttons, subtitles and videos in the headset
* Controller vibration: portal gun, damage, buttons
* VR tab in the game's settings
* Co-op: arms and hands, ping where the gun points, your partner's view as a picture in front of you

## Known issues
* **Co-op: the connection drops after a few minutes**, see the warning above.

Tested with Oculus Touch controllers (Quest 2). The bindings for Index and Vive Cosmos controllers are untested.

## How to use
1. Download and run [PortalReloadedVR-Setup.exe](https://github.com/stsichler/portal_reloaded_vr/releases/latest/download/PortalReloadedVR-Setup.exe). It finds the game folder itself.
   - The setup isn't signed, so Windows SmartScreen can warn: click "More info", then "Run anyway".
   - Without the setup (e.g. on Linux): extract [PortalReloadedVR.zip](https://github.com/stsichler/portal_reloaded_vr/releases/latest/download/PortalReloadedVR.zip) to `steamapps/common/Portal Reloaded`; `Uninstall_Portal_Reloaded_VR_Mod.cmd` removes it.
2. Start the game with SteamVR. No launch options needed: the mod adds `-insecure` itself (the game doesn't seem to have VAC).
3. Adjust VR settings on the VR tab of the game's settings menu.

To remove the mod, uninstall "Portal Reloaded VR Mod" under Windows Settings > Apps. Updates keep your settings. An update of the game can break the mod; a notice above the menu then tells you.

## Controls
| Oculus Touch | In the game | In the menu |
|---|---|---|
| Left stick | Walk, click to recenter | Navigate |
| Right stick | Turn, click: partner's view (co-op) | |
| Right trigger | Blue portal | Click with the laser |
| Right grip | Orange portal | |
| Left trigger | Time portal | |
| A | Jump | Select |
| B | Use, pick up | Back |
| X | Ping (co-op) | |
| Y | Pause menu | |
| Left grip | Crouch | |

You can change them in SteamVR's controller bindings.

## Playing left-handed or seated
Change these on the VR tab or in `Portal Reloaded/VR/config.txt`:
* `LeftHanded=true`: the portal gun and its buttons change hands.
* `WalkWithRightStick=true`: the right stick walks, the left one turns.
* `HeadOrientedWalking=true`: the stick walks where you look.
* `SeatedMode=true` ("Play seated"): for playing seated. Otherwise the game may take you as crouching.
* `BodyHeight=170`: your body height (cm).
* `BodyCrouch=false` (only in `config.txt`): only the Crouch button ducks.

## If you feel sick
Change these on the VR tab or in `Portal Reloaded/VR/config.txt`, one after the other. They apply at once.
1. `ApplyPitchAndRollPortalRotationOffset=false`: the view stays upright when you pass through a portal.
2. `VignetteWalking=0.8`: darkens the edges of your view while you walk with the stick.
3. Leave `SnapTurning=true`: the view jumps when you turn. With `false` it turns smoothly, and `VignetteTurning` darkens the edges meanwhile.

## Problems
* No audio: delete the folder `Portal Reloaded/portal2_dlc3`, it is from an older version of the mod.
* Game doesn't start in VR: start SteamVR first; switch off SteamVR's Desktop Game Theatre in Steam; [unblock](https://winaero.com/how-to-unblock-files-downloaded-from-internet-in-windows-10/) `bin/d3d9.dll` and `bin/openvr_api.dll`.
* Stuttering: Steam settings > Shader Pre-Caching > allow background processing of Vulkan shaders.
* Crashes: lower the video settings; disable add-ons and verify the game files.

Otherwise please [open an issue](https://github.com/stsichler/portal_reloaded_vr/issues) right after the game ended and attach `l4d2vr_debug.log` from the game folder. It starts over with each game start.

## Build instructions
### On Windows
1. Clone the repository with `git clone --recursive`
2. Run `dxvk-apply-patches.bat`
3. Open `l4d2vr.sln`, set to x86 (Debug, Release or RelWithDebInfo), build

After building, `d3d9.dll` is copied to `Portal Reloaded/bin` (default Steam path), so the game must not be running.

### On Linux
With MSVC under Wine ([msvc-wine](https://github.com/mstorsjo/msvc-wine); needs `wine`, `msitools`, `python3`):

```sh
# MSVC, once (Visual Studio 17, x86)
git clone https://github.com/mstorsjo/msvc-wine && cd msvc-wine
./vsdownload.py --accept-license --major 17 --architecture x86 --dest ~/opt/msvc
./install.sh ~/opt/msvc && cd ..

# Sources
git clone --recursive https://github.com/stsichler/portal_reloaded_vr && cd portal_reloaded_vr
git -C dxvk am "$PWD"/dxvk-patches/*.patch

# Build (Release, RelWithDebInfo or Debug)
. ~/opt/msvc/bin/x86/msvcenv.sh
export VCInstallDir_170="$MSVCBASE\\" VCToolsInstallDir_170="$MSVCDIR\\"
~/opt/msvc/bin/x86/msbuild l4d2vr.sln /p:Configuration=Release /p:Platform=x86 \
    /p:PostBuildEventUseInBuild=false > msbuild.log 2>&1
```

Result: `Release/d3d9.dll`. Under Wine:
* msvc-wine's `msbuild` only sets the variables of VS 18; the project needs VS 17 (`v143`), hence the `export`.
* No `/m`: MSBuild's worker nodes end the build silently.
* Output into a file, not a pipe: `mspdbsrv.exe` keeps a pipe open for 10 minutes after the build.
* `PostBuildEventUseInBuild=false` skips the copy into the game folder (a Windows path).

## Acknowledgements
Based on the [Portal 2 VR Mod](https://github.com/Gistix/portal2vr) from Gistix, with Portal Reloaded adaptions from [Scriptor25](https://github.com/Scriptor25), and the [L4D2 VR Mod](https://github.com/sd805/l4d2vr) from sd805. Uses code from [VirtualFortress2](https://github.com/PinkMilkProductions/VirtualFortress2), [gmcl_openvr](https://github.com/Planimeter/gmcl_openvr/), [dxvk](https://github.com/TheIronWolfModding/dxvk/tree/vr-dx9-rel) and [source-sdk-2013](https://github.com/ValveSoftware/source-sdk-2013/).

Gistix accepts donations for the original mod:

<a href="https://www.paypal.com/donate/?business=YL7TGWKPCC9H8&no_recurring=0&currency_code=USD"><img src="https://pics.paypal.com/00/s/MDAwNDljNmUtZWZiZS00ZTI1LWFiMTMtZTdhZmQ5NmU5ZDUx/file.PNG" alt="Donate Button" style="width:auto;height:100px;"></a>

## License
The mod's code is licensed under the [GNU GPL v3](COPYING), like [portal2vr](https://github.com/Gistix/portal2vr) it is based on. Exceptions:
* `L4D2VR/sdk/`: Valve's [Source 1 SDK License](L4D2VR/sdk/LICENSE.txt). It allows distribution only for free, so this mod must stay free of charge.
* The Portal Reloaded logo (`imgs/logo.png`) isn't covered by the GPL and belongs to the game's makers.

## Third-party licenses
* [MinHook](https://github.com/TsudaKageyu/minhook): Copyright (C) 2009-2017 Tsuda Kageyu; Hacker Disassembler Engine: Copyright (c) 2008-2009 Vyacheslav Patkov. BSD 2-Clause License, see [LICENSE.txt](https://github.com/TsudaKageyu/minhook/blob/master/LICENSE.txt).
* [OpenVR](https://github.com/ValveSoftware/openvr): Copyright (c) 2015, Valve Corporation. BSD 3-Clause License, see [thirdparty/openvr/LICENSE](thirdparty/openvr/LICENSE).
