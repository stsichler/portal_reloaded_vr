#pragma once

// The portal gun stays in the hand in its animations too. The game's shift and turn it there,
// carrying an object by 6 units, 7 degrees up and 24 degrees around the barrel.
namespace GunHold
{
    // After MH_Initialize. Without the game code it expects (other game version) the animations
    // move the gun and the log gets a line.
    void Install();
}
