#pragma once

// The game's gamepad rumble for the VR controllers (VR::UpdateRumble). Taken over from Portal:
// Revolution VR (0db0e62).
namespace Rumble
{
    // After MH_Initialize. Without the game code it expects (other game version) there is no
    // rumble and a line in the log, nothing else changes.
    void Install();

    // The game's rumble of the last frame: the stronger motor (0..1, 0 if none), and whether it
    // comes only from the portal gun. False while there is no player (no rumble then).
    bool Get(float &amplitude, bool &gunOnly);
}
