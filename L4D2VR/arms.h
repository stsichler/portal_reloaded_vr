#pragma once
#include <vector>
#include "vector.h"

// The bones of the player's own arms in VR (drawn by player_arms.cpp): the arms reach from shoulders
// below the head to the controllers, everything else is hidden. Taken over from Portal: Revolution
// VR (213c027) unchanged.
namespace Arms
{
    // A frame in the world: origin and axes (forward, left, up).
    struct Frame
    {
        Vector origin, forward, left, up;
    };

    struct Input
    {
        Vector head; // the HMD's position
        Vector eyes; // between the eyes: hidden bones shrink to this point
        float headYaw; // degrees
        Vector headForward, headUp; // the HMD's axes: the neck bends with them
        float unitsPerMeter;
        float bodyHeight; // the player's, cm: arms, hands and shoulders grow with it
        Frame aim; // the command's aim: the left arm mirrors the right one across it (origin unused)
        Frame gunHand; // where the gun's grip is, axes of the gun hand's controller
        Frame otherHand; // the mirror image of that for the other controller
        bool gunInRightHand; // the model's right arm holds the gun
    };

    // bones: the player's bone matrices (world), as many as studioHdr (studiohdr_t) has.
    // Returns false if the model doesn't have the arm bones needed (player.mdl has them, the coop
    // robots don't).
    bool Apply(const void *studioHdr, matrix3x4_t *bones, const Input &input);

    // False if the last model given to Apply doesn't have the arm bones needed.
    bool Usable();

    // Points of the model's hand (0 = right, 1 = left) in bones (count of them, as given to Apply):
    // the wrist first, then the fingers' joints and tips; added to points. None without its bones.
    void HandPoints(const matrix3x4_t *bones, size_t count, int side, std::vector<Vector> &points);
}
