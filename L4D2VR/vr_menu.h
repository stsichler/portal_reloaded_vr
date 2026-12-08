#pragma once

class VR;

// The VR options in the game's settings: a button "VR" in Options opens a window with the vr_*
// variables (convars.cpp). Taken over in function from Portal: Revolution VR's VR tab (84beb37);
// Portal Reloaded's menus are BaseModUI (VGUI), not Panorama.
namespace VRMenu
{
    // After MH_Initialize. Without the game code it expects there is no VR button, nothing else
    // changes.
    void Install();

    // Once per frame on the main thread: shows the current values in the VR window's lists.
    void Update(VR &vr);
}
