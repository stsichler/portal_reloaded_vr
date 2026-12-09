#pragma once

// Hints of the game instructor show the VR button instead of the keyboard key (VR::HintButtonName).
// Taken over from Portal: Revolution VR (4eee33e, d2ce664).
namespace Hints
{
    // After MH_Initialize. Without the game code it expects (other game version) the hints show
    // keyboard keys and the log gets a line, nothing else changes.
    void Install();
}
