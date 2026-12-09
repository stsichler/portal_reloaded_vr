#pragma once

// The player model as tall as the player (BodyHeight): in portals and in its shadow. Taken over
// from Portal: Revolution VR (61a531a), without the arms.
namespace PlayerScale
{
    // After MH_Initialize. Without the game code it expects (other game version) the body keeps the
    // game's height and the log gets a line, nothing else changes.
    void Install();
}
