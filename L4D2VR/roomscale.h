#pragma once
#include "vector.h"

// Roomscale: walking in the room moves the head away from the player. Commands then walk the
// player after the head, so collisions, stairs and portals work as for any walking; the room
// moves along, so the view doesn't move with the player. With the stick or in the air the head is
// pulled back to the player instead, and it never goes into a wall. Only with Roomscale=true and
// 6DOF=true. Taken over from Portal: Revolution VR (f7d40e1, a068c1f, 0cf5d18).
namespace Roomscale
{
    // CreateMove: adds walking after the head to the command's movement, which is relative to
    // viewYaw (the command's view angles). Remembers whether the stick or keyboard walks.
    void Move(float viewYaw, float &forward, float &side);

    // Once per frame with the game's eyes, after the view's turn at a portal and before the eyes
    // are placed. True if the room moved: the gun, placed earlier in the frame, has to follow.
    // Also without Roomscale: gives the eyes back what ducking takes (VR::m_EyeLift).
    bool Update(const Vector &eyes);

    // The local player stands on the ground; false without a player.
    bool OnGround();

    // The view jumped through a portal (its matrix, may be null): walking after the head goes on
    // behind the portal.
    void ThroughPortal(const float (*matrix)[4]);

    // No world to see (menu): back in the game, the head starts centered on the player.
    void Reset();

    // For the vignette: how far the game's eyes walked with the stick or keyboard from last to
    // position. None against a wall, from walking in the room, in the air or through a portal.
    float WalkedDistance(const Vector &position, const Vector &last);
}
