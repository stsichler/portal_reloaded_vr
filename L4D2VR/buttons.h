#pragma once
#include "vector.h"

// Pressing buttons with the hands and the portal gun: touching one makes the next command use it,
// aimed from the eyes at it, so the game decides (range, locked, animation). Taken over from
// Portal: Revolution VR (213c027).
namespace Buttons
{
    // After MH_Initialize. Without the game code it expects (other game version) the log gets a line
    // and touching does nothing.
    void Install();

    // Once per frame, after the eyes: the hands are where they were just drawn.
    void Update();

    // Whether a button was touched since the last command; angles then look from the eyes at it.
    bool TakePress(QAngle &angles);
}
