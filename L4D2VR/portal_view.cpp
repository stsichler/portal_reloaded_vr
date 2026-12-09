#include "portal_view.h"
#include "game.h"
#include "hooks.h"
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

    // An event, not a frame: twice per eye and passage.
    static bool wasThrough[2] = {};
    bool &logged = wasThrough[name[0] == 'r' ? 1 : 0];
    if ((portal != nullptr) != logged)
    {
        logged = portal != nullptr;
        std::cout << "[PortalView] " << name << " eye " << (logged ? "in a portal, seen from its other side" : "back") << "\n";
    }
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

namespace
{
    // L4D2VR_TRACE_PORTAL: 1 around passages, 2 every frame.
    int TraceLevel()
    {
        static const int level = [] {
            const char *env = getenv("L4D2VR_TRACE_PORTAL");
            return env ? atoi(env) : 0;
        }();
        return level;
    }

    bool TraceEnabled()
    {
        return TraceLevel() > 0;
    }

    std::string g_TraceRing[8];
    int g_TraceCount = 0;     // frames traced so far
    int g_TraceRemaining = 0; // frames still to log after a passage

    // The last command of the frame: where it walks in the world (yaw, degrees) and how fast.
    float g_TraceWalkYaw = 0, g_TraceWalkSpeed = 0;
    int g_TraceCommands = 0; // since the last frame

    // The first viewmodel entity: IClientNetworkable at +8, [2] GetClientClass, its network name at
    // +8 ("CPredictedViewModel"). The hook's thisptr is the player (C_BasePlayer::CalcViewModelView).
    void *FindViewModel()
    {
        static void *found = nullptr;
        static int index = -1;
        Game *game = Hooks::m_Game;
        if (index >= 0 && game->GetClientEntity(index) == found && found)
            return found;
        found = nullptr;
        index = -1;
        using tGetClientClass = const uint8_t *(__thiscall *)(void *networkable);
        for (int i = 1; i < 2048; ++i)
        {
            auto entity = reinterpret_cast<uint8_t *>(game->GetClientEntity(i));
            if (!entity)
                continue;
            void *networkable = entity + 8;
            const uint8_t *clientClass = (*reinterpret_cast<tGetClientClass *const *>(networkable))[2](networkable);
            const char *name = clientClass ? *reinterpret_cast<const char *const *>(clientClass + 8) : nullptr;
            if (name && strstr(name, "ViewModel"))
            {
                found = entity;
                index = i;
                std::cout << "[Trace] viewmodel " << name << " at entity " << i << "\n";
                break;
            }
        }
        return found;
    }

    // The gun as the game placed it (after its own sway and bob): IClientRenderable at +4,
    // [1] GetRenderOrigin, [2] GetRenderAngles.
    void GunAsPlaced(void *viewModel, Vector &origin, QAngle &angles)
    {
        using tGetVector = const float *(__thiscall *)(void *renderable);
        void *renderable = static_cast<uint8_t *>(viewModel) + 4;
        auto vtable = *reinterpret_cast<tGetVector *const *>(renderable);
        const float *o = vtable[1](renderable);
        const float *a = vtable[2](renderable);
        origin = { o[0], o[1], o[2] };
        angles = { a[0], a[1], a[2] };
    }

    void StartTrace()
    {
        // Level 2 logged them already.
        if (!TraceEnabled() || TraceLevel() >= 2)
            return;
        // The frames before the passage, from the ring.
        const int first = (std::max)(0, g_TraceCount - (int)std::size(g_TraceRing));
        for (int i = first; i < g_TraceCount; ++i)
            std::cout << g_TraceRing[i % std::size(g_TraceRing)];
        g_TraceRemaining = 40;
    }
}

void PortalView::TraceFrame(const Vector &gameEye, const QAngle &viewAngles, const Vector &left, const QAngle &leftAngles,
                            const Vector &right, const QAngle &rightAngles, bool jumped)
{
    if (!TraceEnabled())
        return;
    const GunPlacement gun = g_GunCount > 0 ? g_Guns[0] : GunPlacement();
    // Also: the gun as placed by the game (vm, va), the controller (ctl, ca), the walk of the last
    // command (walk = yaw, speed; cmds since the last frame), a turn of a passage pending (pend).
    Vector placed, controller;
    QAngle placedAngles;
    if (void *viewModel = FindViewModel())
        GunAsPlaced(viewModel, placed, placedAngles);
    VR *vr = Hooks::m_VR;
    controller = vr->GetRightControllerAbsPos(gameEye);
    const QAngle controllerAngles = vr->GetRightControllerAbsAngle();
    char line[1024];
    snprintf(line, sizeof(line),
             "[Trace] n=%d jump=%d game=%.3f,%.3f,%.3f Ga=%.3f,%.3f,%.3f L=%.3f,%.3f,%.3f La=%.3f,%.3f,%.3f "
             "R=%.3f,%.3f,%.3f Ra=%.3f,%.3f,%.3f gun=%.3f,%.3f,%.3f ga=%.3f,%.3f,%.3f vm=%.3f,%.3f,%.3f "
             "va=%.3f,%.3f,%.3f ctl=%.3f,%.3f,%.3f ca=%.3f,%.3f,%.3f walk=%.2f,%.2f cmds=%d pend=%d\n",
             g_TraceCount, jumped ? 1 : 0, gameEye.x, gameEye.y, gameEye.z, viewAngles.x, viewAngles.y,
             viewAngles.z, left.x, left.y, left.z,
             leftAngles.x, leftAngles.y, leftAngles.z, right.x, right.y, right.z, rightAngles.x,
             rightAngles.y, rightAngles.z, gun.origin.x, gun.origin.y, gun.origin.z, gun.angles.x,
             gun.angles.y, gun.angles.z, placed.x, placed.y, placed.z, placedAngles.x, placedAngles.y,
             placedAngles.z, controller.x, controller.y, controller.z, controllerAngles.x,
             controllerAngles.y, controllerAngles.z, g_TraceWalkYaw, g_TraceWalkSpeed, g_TraceCommands,
             vr->m_ApplyPortalRotationOffset ? 1 : 0);
    g_TraceCommands = 0;
    g_TraceRing[g_TraceCount++ % std::size(g_TraceRing)] = line;
    if (TraceLevel() >= 2)
        std::cout << line;
    else if (g_TraceRemaining > 0)
    {
        --g_TraceRemaining;
        std::cout << line;
    }
}

void PortalView::TraceCommand(float viewYaw, float forward, float side)
{
    if (!TraceEnabled())
        return;
    // Source: forward = (cos yaw, sin yaw), right = (sin yaw, -cos yaw).
    g_TraceWalkSpeed = std::sqrt(forward * forward + side * side);
    g_TraceWalkYaw = g_TraceWalkSpeed > 0 ? viewYaw + RAD2DEG(std::atan2(-side, forward)) : 0;
    g_TraceWalkYaw -= 360 * std::floor((g_TraceWalkYaw + 180) / 360);
    ++g_TraceCommands;
}

void PortalView::SeePassage(const void *portal)
{
    StartTrace();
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
