<div align="center">
  <p>
    <a align="center">
      <img width="auto" src="https://raw.githubusercontent.com/stsichler/portal_reloaded_vr/reloaded/imgs/logo.png"></a>
  </p>
</div>

# Portal Reloaded VR Mod
Portal Reloaded doesn't seem to have VAC; to be safe, the mod starts the game with `-insecure` itself. No launch options needed.

This game contains flashing lights and fast motion sequences.

## Things that work
* Singleplayer, Multiplayer
* 6DoF VR view, Seated Mode, Room-Scale Mode
* You duck when you crouch, unless you play seated (can be switched off on the VR tab)
* Motion controls for portal gun and grabbable objects
* 3rd portal (trigger of the hand without the portal gun)
* Walk where the controller points; left-handed play: see `LeftHanded`, `WalkWithRightStick` and `HeadOrientedWalking` in `VR\config.txt`

## Things that need fixing
* ~~Initial player height is wrong and must be manually adapted~~
* ~~Lighting effects of portal gun are misplaced~~
* ~~Time portals can be placed when it should not be possible at all~~
* ~~Use the game's own haptic feedback~~
* ~~In-game UI and pause menu are broken~~
* ~~6DoF and Roomscale needs to be reimplemented~~

## How to use
1. Download [PortalReloadedVR.zip](https://github.com/stsichler/portal_reloaded_vr/releases) and extract the files to your Portal Reloaded directory (steamapps\common\Portal Reloaded)
2. Connect your headset, then launch Portal Reloaded.
3. To recenter the camera height, press down on the left stick. To see the HUD, aim the controller up or down.

## Troubleshooting
If you have no audio:
* Go to ```steamapps\common\Portal Reloaded\portal2_dlc3``` and execute ```UpdateSoundCache.cmd```

If the game isn't loading in VR:
* Try opening SteamVR before the game
* Disable SteamVR theater in [Steam settings](https://external-preview.redd.it/1WdLExouo_YKhTGT6C5GGrOjeWO7qNdIdDRvIRBhw-0.png?auto=webp&s=0d4447a9d954e1ec15b2c010cf50eeabd51f4197)
* Try to [unblock access](https://winaero.com/how-to-unblock-files-downloaded-from-internet-in-windows-10/) to files that were extracted to `bin/` (`d3d9.dll` and `openvr_api.dll`)

If the game is stuttering, try: 
* Steam Settings -> Shader Pre-Caching -> Allow background processing of Vulkan shaders

If you feel sick, change in `VR\config.txt` (applies at once):
* `ApplyPitchAndRollPortalRotationOffset=false`: the view stays upright when you pass through a portal.
* `VignetteWalking=0.8`: darkens the edges of the view while you walk with the stick.
* Keep `SnapTurning=true`; with `false`, `VignetteTurning` darkens the edges while you turn.

If the game is crashing, try:
* Lowering video settings
* Disabling all add-ons then verifying integrity of game files
* Re-installing the game

To report a problem, [open an issue](https://github.com/stsichler/portal_reloaded_vr/issues) right after the game ended and attach `l4d2vr_debug.log` from the game folder. It starts over with each game start.

## Build instructions
1. Clone Repository
2. Run ```git submodule update --init --recursive```
3. Run ```dxvk-apply-patches.bat```
4. Open l4d2vr.sln
5. Set to x86 Debug, RelWithDebInfo or Release
6. Build -> Build Solution

Note: After building, it will attempt to copy the new d3d9.dll to your Portal Reloaded/bin directory.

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

## Based on
* Brilliant Portal 2 VR mod from [Gistix](https://github.com/Gistix/portal2vr)
* Portal Reloaded adaptions from [Scriptor25](https://github.com/Scriptor25)
* [l4d2vr](https://github.com/sd805/l4d2vr)
  
## Utilizes code from
* [VirtualFortress2](https://github.com/PinkMilkProductions/VirtualFortress2)
* [gmcl_openvr](https://github.com/Planimeter/gmcl_openvr/)
* [dxvk](https://github.com/TheIronWolfModding/dxvk/tree/vr-dx9-rel)
* [source-sdk-2013](https://github.com/ValveSoftware/source-sdk-2013/)

## License
The mod's code is licensed under the [GNU GPL v3](COPYING), like [portal2vr](https://github.com/Gistix/portal2vr) it is based on. Exceptions:
* `L4D2VR/sdk/`: Valve's [Source 1 SDK License](L4D2VR/sdk/LICENSE.txt). It allows distribution only for free, so this mod must stay free of charge.
* The Portal Reloaded logo (`imgs/logo.png`) isn't covered by the GPL and belongs to the game's makers.

## Third-party licenses
* [MinHook](https://github.com/TsudaKageyu/minhook): Copyright (C) 2009-2017 Tsuda Kageyu; Hacker Disassembler Engine: Copyright (c) 2008-2009 Vyacheslav Patkov. BSD 2-Clause License, see [LICENSE.txt](https://github.com/TsudaKageyu/minhook/blob/master/LICENSE.txt).
* [OpenVR](https://github.com/ValveSoftware/openvr): Copyright (c) 2015, Valve Corporation. BSD 3-Clause License, see [thirdparty/openvr/LICENSE](thirdparty/openvr/LICENSE).

## Support the original author
<a href="https://www.paypal.com/donate/?business=YL7TGWKPCC9H8&no_recurring=0&currency_code=USD"><img src="https://pics.paypal.com/00/s/MDAwNDljNmUtZWZiZS00ZTI1LWFiMTMtZTdhZmQ5NmU5ZDUx/file.PNG" alt="Donate Button" style="width:auto;height:100px;"></a>

