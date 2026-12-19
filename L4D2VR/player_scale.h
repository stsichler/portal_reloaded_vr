#pragma once
#include <cstddef>
#include "vector.h"

// The player model as tall as the player (BodyHeight): in portals and in its shadow. Taken over
// from Portal: Revolution VR (61a531a). The arms in the player's own eyes: player_arms.cpp.
namespace PlayerScale
{
    // After MH_Initialize. Without the game code it expects (other game version) the body keeps the
    // game's height and the log gets a line, nothing else changes.
    void Install();

    // Back to the game's size: the bones of the local player (world), as scaled here.
    void Undo(void *player, matrix3x4_t *bones, size_t count);
}
