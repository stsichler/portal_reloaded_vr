#pragma once

// The portal gun lies in the hand, in its animations too. The game's model has it elsewhere, and its
// animations shift and turn it, carrying an object by 6 units, 7 degrees up and 24 degrees around
// the barrel.
namespace GunHold
{
    // After MH_Initialize. Without the game code it expects (other game version) the gun is
    // where the game's model has it and the log gets a line.
    void Install();
}
