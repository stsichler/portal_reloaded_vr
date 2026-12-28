#pragma once
#include <vector>
#include "arms.h"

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

    // False while the view isn't the player's own (third person, taunts, death camera, the partner's
    // view): no arms then, and the hands press no buttons.
    bool OwnView();

    // Where the hands grip, for the poses of the frame, in the space of the game's eye.
    void HandFrames(Arms::Frame &gunHand, Arms::Frame &otherHand);

    // The wrist first, then the fingers' joints and tips of a hand (0 = right, 1 = left) as drawn in
    // this frame, added to points; none if the arms weren't drawn.
    void HandPoints(int side, std::vector<Vector> &points);
}
