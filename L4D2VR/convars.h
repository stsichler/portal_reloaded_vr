#pragma once

class VR;

// The mod's options as console variables (vr_*), for the game's settings menu. config.txt stays
// their source: a change of a variable is written to it, a change of the file goes to the
// variable. Taken over from Portal: Revolution VR (84beb37).
namespace ConVars
{
    // Registers the variables at the first call, then brings variables, VR and config.txt in line.
    // On the game's main thread (the variables aren't thread-safe), once per frame.
    void Sync(VR &vr);

    // Coop: whether the server can read the pose of the gun hand in the user commands (WriteUsercmd).
    // Without the mod it can't, and disconnects a player who sends it. A server with the mod says so
    // with the replicated variable vr_coop_hand_pose; false until it has.
    bool ServerReadsHandPose();
    // Called by the server (only runs in the host's game).
    void OfferHandPose();
}
