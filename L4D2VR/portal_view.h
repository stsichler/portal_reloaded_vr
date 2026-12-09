#pragma once
#include "vector.h"

class Game;
class VR;

// An eye can be through a portal while the player isn't yet: it's beside and in front of the
// game's eye. It then looks from the portal's other side, with the gun moved along, and the game
// is told so: otherwise it draws its copy of the player right in front of that eye. Taken over
// from Portal: Revolution VR (d963c8b).
namespace PortalView
{
    // Called by the CalcViewModelView hook with what it passes on: the gun as placed this frame.
    // Returns where to place it instead while an eye in a portal is rendered.
    void SeeViewModel(void *thisptr, const Vector &eyePosition, Vector &origin, QAngle &angles);

    // Places the gun of this frame again, after the VR poses changed (the view turned at a portal).
    void PlaceViewModelsAgain(VR *vr);

    // While it exists, origin and angles of one eye are on the other side of the portal between
    // the game's eye and this eye, if there is one, and the game and the gun know it.
    class Eye
    {
    public:
        Eye(Game *game, const Vector &gameEye, Vector &origin, QAngle &angles, const char *name);
        ~Eye();
        Eye(const Eye &) = delete;
        Eye &operator=(const Eye &) = delete;

    private:
        unsigned char *m_Player = nullptr;
        bool m_SavedThrough = false;
        void *m_SavedExit = nullptr;
        bool m_MovedGun = false;
    };

    // After both eyes: the gun is placed anew in the next frame.
    void EndFrame();

    // The player went through this portal (C_Portal_Base2D, from PlayerPortalled; may be null).
    void SeePassage(const void *portal);

    // Called each frame while the view's turn of a passage is pending: whether the view has
    // jumped through the portal now, i.e. it's closer to where the portal takes the last position
    // than to that position itself. No distance threshold: with portals side by side the jump can
    // be short. Without a portal, the jump must exceed fallbackDistance as before.
    bool ViewJumped(const Vector &position, const Vector &lastPosition, float fallbackDistance, int &frames);

    // The matrix of the portal of the last passage (through it to its linked portal), nullptr if
    // the passage had no portal.
    const float (*PassageMatrix())[4];

    // Test aid (L4D2VR_TRACE_PORTAL=1): per frame the game's eye, both eyes and the gun as
    // rendered, logged from a few frames before a passage to 40 frames after it.
    void TraceFrame(const Vector &gameEye, const QAngle &viewAngles, const Vector &left, const QAngle &leftAngles,
                    const Vector &right, const QAngle &rightAngles, bool jumped);

    // Test aid: the walk of a command (forward, side relative to viewYaw), for the frame's trace.
    void TraceCommand(float viewYaw, float forward, float side);
}
