#pragma once

// The player's own arms in VR, from the shoulders below the head to the controllers (the bones:
// arms.cpp). Drawn with the portal gun's viewmodel in the eyes' main view; in portals, mirrors and
// shadows the player model stays as the game has it. Taken over from Portal: Revolution VR
// (213c027).
namespace PlayerArms
{
    // After MH_Initialize. Without the game code it expects (other game version) there are no arms
    // and the log gets a line, nothing else changes.
    void Install();

    // Around the rendering of the eyes; the poses of the frame are final.
    void BeginEyes();
    void EndEyes();
}
