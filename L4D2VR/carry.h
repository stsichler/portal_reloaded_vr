#pragma once

// Carried objects follow the gun hand, also in the client: in coop it computes their place itself
// (prediction), from the player's eye angles. The server's side is in hooks.cpp (dUpdateObject) and,
// for a host without the mod, dCreateMove.
namespace Carry
{
    // After MH_Initialize. Without the game code it expects (other game version) the log gets a line.
    void Install();

    // Whether the local player carries an object, with or without the gun.
    bool Carrying();
}
