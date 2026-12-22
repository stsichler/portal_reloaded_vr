#pragma once

#include <mutex>

struct IDirect3DDevice9;

// Videos in the headset (video.cpp). As in Portal: Revolution VR (ce96bf4, c948116).
namespace Video
{
    // After MH_Initialize: notices full screen videos (VGUI VideoPanel). Without the game code it
    // expects they stay invisible in the headset and there is a line in the log.
    void Install();

    // A full screen video is on the screen: its panel was painted in the last 250 ms.
    bool Visible();

    // The startup video plays before the mod's VR exists: dxvk's Present calls this after each
    // frame meanwhile. An overlay shows the window's part of the back buffer, the eyes are black.
    void StartupFrame(IDirect3DDevice9 *device);

    // The menu overlay or the eyes show the game from now on (VR::Update): the startup overlay goes.
    void EndStartup();

    // g_Game is ready (InitL4D2VR): StartupFrame waits for it before the game draws its menu.
    void ModReady();

    // StartupFrame has waited: every frame since then is drawn with g_Game.
    bool WaitedForMod();

    // No StartupFrame meanwhile: for the mod's thread, when it uses the compositor.
    std::unique_lock<std::mutex> LockStartup();
}
