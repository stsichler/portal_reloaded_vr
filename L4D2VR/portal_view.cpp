#include "portal_view.h"
#include "game.h"
#include "hooks.h"
#include "log.h"
#include "sdk.h"
#include "trace.h"
#include "vr.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <iterator>
#include <string>

namespace
{
    // C_Portal_Base2D (client.dll): CPortalRenderable at +0xdb8 with MatrixThisToLinked right after
    // its vtable; linked portal as an entity handle (index in the low 16 bits), from the receive
    // table DT_Portal_Base2D.
    constexpr int kPortal_MatrixToLinked = 0xdbc;
    constexpr int kPortal_LinkedPortal = 0x106c;
    // CPortal_Base2D (server.dll), see CPortal_Base2D::MatrixThisToLinked in the SDK headers.
    constexpr int kServerPortal_MatrixToLinked = 0x4c4;

    // C_Portal_Player: the view is on the other side of a portal than the player (bool), and the
    // portal it's in (entity). Read by the check whether to skip drawing the player (client.dll rva
    // 0x2772a0, with cl_skip_player_render_in_main_view): at recursion depth 0 the player is
    // skipped unless set; the game's copy of the player in a portal the other way round. Name as in
    // the Portal SDK: m_bEyePositionIsTransformedByPortal.
    constexpr int kPlayer_ViewThroughPortal = 0x1c50;
    constexpr int kPlayer_ViewExitPortal = 0x1c54;

    using Matrix = const float (*)[4];

    Vector Rotated(Matrix m, const Vector &v)
    {
        return { m[0][0] * v.x + m[0][1] * v.y + m[0][2] * v.z,
                 m[1][0] * v.x + m[1][1] * v.y + m[1][2] * v.z,
                 m[2][0] * v.x + m[2][1] * v.y + m[2][2] * v.z };
    }

    Vector Moved(Matrix m, const Vector &v)
    {
        const Vector rotated = Rotated(m, v);
        return { rotated.x + m[0][3], rotated.y + m[1][3], rotated.z + m[2][3] };
    }

    // The angles of a pose seen through the portal.
    QAngle Turned(Matrix m, const QAngle &angles)
    {
        Vector forward, right, up;
        QAngle::AngleVectors(angles, &forward, &right, &up);
        QAngle turned;
        QAngle::VectorAngles(Rotated(m, forward), Rotated(m, up), turned);
        return turned;
    }

    // The gun as placed for this frame (the hook may be called for more than one viewmodel).
    struct GunPlacement
    {
        void *thisptr = nullptr;
        Vector eyePosition; // the game's, as given to CalcViewModelView
        Vector origin;
        QAngle angles;
    };
    GunPlacement g_Guns[2];
    int g_GunCount = 0;

    // Forgets the guns of players that are gone: a frame that isn't rendered doesn't reach EndFrame,
    // and joining a coop game frees the player meanwhile (crash in CalcViewModelView).
    void ForgetFreedGuns()
    {
        constexpr int kMaxPlayers = 33; // the first entities are the players
        int kept = 0;
        for (int i = 0; i < g_GunCount; ++i)
        {
            bool alive = false;
            for (int player = 1; player <= kMaxPlayers && !alive; ++player)
                alive = Hooks::m_Game->GetClientEntity(player) == g_Guns[i].thisptr;
            if (alive)
                g_Guns[kept++] = g_Guns[i];
        }
        static LogLimit limit(3);
        if (kept < g_GunCount && limit.Take())
            std::cout << "[PortalView] the player of a gun is gone: gun forgotten" << limit.More() << "\n";
        g_GunCount = kept;
    }

    // The portal of the eye being rendered, nullptr if none.
    Matrix g_EyeMatrix = nullptr;

    // Once per start: is the client's matrix where expected? Compared with the server's portal.
    void CheckMatrix(const Ray_t &ray, Matrix client)
    {
        static bool checked = false;
        if (checked || !Hooks::UTIL_Portal_FirstAlongRay)
            return;
        checked = true;
        float closer = 1.0f;
        auto server = reinterpret_cast<const uint8_t *>(Hooks::UTIL_Portal_FirstAlongRay(ray, closer));
        if (!server)
        {
            std::cout << "[PortalView] matrix check: no server portal (not the host?)\n";
            return;
        }
        auto expected = reinterpret_cast<Matrix>(server + kServerPortal_MatrixToLinked);
        float difference = 0;
        for (int row = 0; row < 3; ++row)
            for (int column = 0; column < 4; ++column)
                difference = (std::max)(difference, std::fabs(client[row][column] - expected[row][column]));
        std::cout << "[PortalView] matrix check: client and server portal differ by at most " << difference
                  << (difference < 0.01f ? " (ok)" : " (WRONG OFFSET, the eye in a portal is misplaced)") << "\n";
    }
}

void PortalView::SeeViewModel(void *thisptr, const Vector &eyePosition, Vector &origin, QAngle &angles)
{
    if (g_EyeMatrix)
    {
        origin = Moved(g_EyeMatrix, origin);
        angles = Turned(g_EyeMatrix, angles);
        return;
    }
    for (int i = 0; i < g_GunCount; ++i)
    {
        if (g_Guns[i].thisptr == thisptr)
        {
            g_Guns[i] = { thisptr, eyePosition, origin, angles };
            return;
        }
    }
    if (g_GunCount < (int)std::size(g_Guns))
        g_Guns[g_GunCount++] = { thisptr, eyePosition, origin, angles };
}

void PortalView::PlaceViewModelsAgain(VR *vr)
{
    ForgetFreedGuns();
    for (int i = 0; i < g_GunCount; ++i)
    {
        GunPlacement &gun = g_Guns[i];
        gun.origin = vr->GetRecommendedViewmodelAbsPos(gun.eyePosition);
        gun.angles = vr->GetRecommendedViewmodelAbsAngle();
        Hooks::hkCalcViewModelView.fOriginal(gun.thisptr, gun.origin, gun.angles);
    }
}

PortalView::Eye::Eye(Game *game, const Vector &gameEye, Vector &origin, QAngle &angles, const char *name)
{
    const uint8_t *portal = nullptr;
    Ray_t ray;
    if (Hooks::UTIL_Portal_FirstAlongRay_Client)
    {
        ray.Init(gameEye, origin);
        float closer = 1.0f;
        portal = reinterpret_cast<const uint8_t *>(Hooks::UTIL_Portal_FirstAlongRay_Client(ray, closer));
    }

    // Twice per eye and passage, but every frame with the eye on the portal's plane or two local
    // players (coop).
    static bool wasThrough[2] = {};
    static LogLimit limit[2] = { LogLimit(10), LogLimit(10) };
    const int eye = name[0] == 'r' ? 1 : 0;
    const bool through = portal != nullptr;
    if (through != wasThrough[eye] && limit[eye].Take())
        std::cout << "[PortalView] " << name << " eye " << (through ? "in a portal, seen from its other side" : "back") << limit[eye].More() << "\n";
    wasThrough[eye] = through;
    if (!portal)
        return;

    auto matrix = reinterpret_cast<Matrix>(portal + kPortal_MatrixToLinked);
    CheckMatrix(ray, matrix);
    origin = Moved(matrix, origin);
    angles = Turned(matrix, angles);

    m_Player = reinterpret_cast<unsigned char *>(game->GetClientEntity(game->m_EngineClient->GetLocalPlayer()));
    if (m_Player)
    {
        // Already set if the game's eye is through a portal: this eye is back on the player's side then.
        void *&exit = *reinterpret_cast<void **>(m_Player + kPlayer_ViewExitPortal);
        m_SavedThrough = m_Player[kPlayer_ViewThroughPortal] != 0;
        m_SavedExit = exit;
        m_Player[kPlayer_ViewThroughPortal] = !m_SavedThrough;
        const int linked = *reinterpret_cast<const int *>(portal + kPortal_LinkedPortal);
        exit = linked == -1 ? nullptr : game->GetClientEntity(linked & 0xFFFF);
    }

    for (int i = 0; i < g_GunCount; ++i)
        Hooks::hkCalcViewModelView.fOriginal(g_Guns[i].thisptr, Moved(matrix, g_Guns[i].origin), Turned(matrix, g_Guns[i].angles));
    m_MovedGun = g_GunCount > 0;
    g_EyeMatrix = matrix;
}

PortalView::Eye::~Eye()
{
    g_EyeMatrix = nullptr;
    if (m_MovedGun)
        for (int i = 0; i < g_GunCount; ++i)
            Hooks::hkCalcViewModelView.fOriginal(g_Guns[i].thisptr, g_Guns[i].origin, g_Guns[i].angles);
    if (m_Player)
    {
        m_Player[kPlayer_ViewThroughPortal] = m_SavedThrough;
        *reinterpret_cast<void **>(m_Player + kPlayer_ViewExitPortal) = m_SavedExit;
    }
}

const float (*PortalView::EyeMatrix())[4]
{
    return g_EyeMatrix;
}

void PortalView::EndFrame()
{
    g_GunCount = 0;
}

namespace
{
    struct Passage
    {
        bool hasMatrix = false;
        float matrix[3][4] = {};
        int frames = 0;
    } g_Passage;

    // The turn waits at most this long for the jump, so the view never stays turned the wrong way.
    constexpr int kPassage_MaxFrames = 180;
}

void PortalView::SeePassage(const void *portal)
{
    g_Passage.hasMatrix = portal != nullptr;
    g_Passage.frames = 0;
    if (portal)
        memcpy(g_Passage.matrix, static_cast<const uint8_t *>(portal) + kPortal_MatrixToLinked, sizeof(g_Passage.matrix));
}

const float (*PortalView::PassageMatrix())[4]
{
    return g_Passage.hasMatrix ? g_Passage.matrix : nullptr;
}

bool PortalView::ViewJumped(const Vector &position, const Vector &lastPosition, float fallbackDistance, int &frames)
{
    frames = ++g_Passage.frames;
    const auto squaredDistance = [&position](const Vector &to)
    {
        const Vector d = position - to;
        return d.x * d.x + d.y * d.y + d.z * d.z;
    };
    if (!g_Passage.hasMatrix)
        return squaredDistance(lastPosition) > fallbackDistance * fallbackDistance;
    return squaredDistance(Moved(g_Passage.matrix, lastPosition)) < squaredDistance(lastPosition) ||
           g_Passage.frames >= kPassage_MaxFrames;
}
