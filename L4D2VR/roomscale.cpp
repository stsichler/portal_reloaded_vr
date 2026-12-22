#include "roomscale.h"
#include "game.h"
#include "hooks.h"
#include "log.h"
#include "sdk.h"
#include "trace.h"
#include "vr.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iostream>

namespace
{
    // C_BasePlayer m_fFlags (client.dll, receive table DT_BasePlayer), FL_ONGROUND.
    constexpr int kPlayer_Flags = 0xf8;
    constexpr int kPlayerFlag_OnGround = 1;
    // C_BasePlayer m_vecViewOffset[2] (receive tables DT_LocalPlayerExclusive and
    // DT_PortalNonLocalPlayerExclusive, RecvProp at rva 0x8f529: push 0x104, push "m_vecViewOffset[2]"):
    // the eyes above the feet, kPlayer_EyeHeight standing, less while the player ducks.
    constexpr int kPlayer_ViewHeight = 0x104;
    constexpr float kPlayer_EyeHeight = 64;

    // Distances in game units.
    constexpr float kStartDistance = 6; // about 14 cm
    constexpr float kStopDistance = 2;
    constexpr float kSpeedPerDistance = 8; // per second
    constexpr float kMinSpeed = 50; // the ground's friction stops the player below about 40
    constexpr float kStickDeadZone = MAX_LINEAR_SPEED * 0.1f;
    constexpr float kCoastSeconds = 0.3f; // the player slows down after the last command
    constexpr float kMaxStep = 16; // in a frame; more isn't from walking after the head
    constexpr float kWallMargin = 8; // the eyes' near plane stays in front of walls
    constexpr float kPullBackShare = 0.1f; // of the player's movement, estimated

    struct State
    {
        bool hasPosition = false; // false after a menu: the head is centered on the player again
        Vector position; // the game's eyes in the last frame
        Vector direction; // of the last walk after the head
        std::chrono::steady_clock::time_point lastCommand;
        bool following = false; // the player walks after the head
        bool walking = false; // the stick or keyboard walks
        bool pullingBack = false;
        bool atWall = false;
        bool passedPortal = false;
    } g_State;

    bool Enabled()
    {
        return Hooks::m_VR->m_Roomscale && Hooks::m_VR->m_6DOF;
    }

    uint8_t *LocalPlayer()
    {
        Game *game = Hooks::m_Game;
        return reinterpret_cast<uint8_t *>(game->GetClientEntity(game->m_EngineClient->GetLocalPlayer()));
    }

    bool PlayerOnGround()
    {
        const uint8_t *player = LocalPlayer();
        return player && (*reinterpret_cast<const int *>(player + kPlayer_Flags) & kPlayerFlag_OnGround);
    }

    // The head's horizontal offset from the game's eyes.
    Vector HeadOffset()
    {
        Vector offset = Hooks::m_VR->m_HmdPosRelative;
        offset.z = 0;
        return offset;
    }

    // Movement (forward, side) given relative to fromYaw, added relative to toYaw. Source:
    // forward = (cos yaw, sin yaw), right = (sin yaw, -cos yaw).
    void TurnMove(float forward, float side, float fromYaw, float toYaw, float &outForward, float &outSide)
    {
        const float d = (fromYaw - toYaw) * 3.14159265f / 180.0f;
        outForward += forward * cosf(d) + side * sinf(d);
        outSide += -forward * sinf(d) + side * cosf(d);
    }

    Vector Rotated(const float (*m)[4], const Vector &v)
    {
        return { m[0][0] * v.x + m[0][1] * v.y + m[0][2] * v.z,
                 m[1][0] * v.x + m[1][1] * v.y + m[1][2] * v.z,
                 m[2][0] * v.x + m[2][1] * v.y + m[2][2] * v.z };
    }

    // The fraction of the ray from start that is free; an open portal closer than the wall counts
    // as free (through it the eyes look from its other side, see PortalView).
    float FreeFraction(uint8_t *player, const Vector &start, const Vector &ray)
    {
        Game *game = Hooks::m_Game;
        if (!game->m_EngineTrace)
            return 1;
        Ray_t traceRay;
        traceRay.Init(start, start + ray);
        CTraceFilterSkipNPCsAndPlayers filter(reinterpret_cast<IHandleEntity *>(player), 0);
        CGameTrace trace;
        game->m_EngineTrace->TraceRay(traceRay, STANDARD_TRACE_MASK, &filter, &trace);
        if (trace.fraction >= 1 || !Hooks::UTIL_Portal_FirstAlongRay_Client)
            return trace.fraction;
        float portal = 1.0f;
        if (Hooks::UTIL_Portal_FirstAlongRay_Client(traceRay, portal) && portal <= trace.fraction + 0.01f)
            return 1;
        return trace.fraction;
    }

    // When the player model ducks because the player crouches (VR::UpdateBodyCrouch), the game lowers
    // its eyes, but the player's are lower already: m_EyeLift gives back what the game takes, until
    // it stands again. Not through a ceiling, e.g. in a low passage. As in Portal: Revolution VR
    // (e100ca8). True if the lift changed.
    bool UpdateEyeLift(const Vector &eyes)
    {
        static bool lifting = false;
        VR *vr = Hooks::m_VR;
        uint8_t *player = LocalPlayer();
        float lift = 0;
        if (player)
        {
            const float viewHeight = *reinterpret_cast<const float *>(player + kPlayer_ViewHeight);
            if (vr->m_CrouchedByBody)
                lifting = true;
            else if (viewHeight >= kPlayer_EyeHeight - 0.1f)
                lifting = false;
            if (lifting)
                lift = (std::max)(0.0f, kPlayer_EyeHeight - viewHeight);
        }

        // The head above the game's eyes with this lift.
        const float head = vr->m_HmdPosRelative.z - vr->m_EyeLift + lift;
        if (lift > 0 && head > 0)
        {
            const Vector ray(0, 0, head + kWallMargin);
            float fraction = FreeFraction(player, eyes, ray);
            if (fraction <= 0)
                fraction = 1; // the eyes are in something
            const float allowed = (std::max)(0.0f, fraction * (head + kWallMargin) - kWallMargin);
            if (allowed < head)
                lift = (std::max)(0.0f, lift - (head - allowed));
        }

        const bool changed = lift != vr->m_EyeLift;
        vr->m_HmdPosRelative.z += lift - vr->m_EyeLift;
        vr->m_EyeLift = lift;
        return changed;
    }

    // Walking on when the player can't go further must not take the head into the wall. Checked at
    // the height of the player's eyes: that's in free space, the head's height may not be.
    void KeepHeadOutOfWalls(const Vector &eyes)
    {
        uint8_t *player = LocalPlayer();
        const Vector offset = HeadOffset();
        const float distance = VectorLength(offset);
        if (!player || distance < 0.01f)
            return;

        const Vector ray = offset * ((distance + kWallMargin) / distance);
        const float fraction = FreeFraction(player, eyes, ray);
        const bool atWall = fraction > 0 && fraction < 1;
        static LogLimit limit(10);
        if (atWall != g_State.atWall && VerboseLog() && limit.Take())
            std::cout << "[Roomscale] head " << (atWall ? "at a wall" : "free") << limit.More() << "\n";
        g_State.atWall = atWall;
        if (!atWall)
            return;

        const float allowed = (std::max)(0.0f, fraction * (distance + kWallMargin) - kWallMargin);
        if (allowed < distance)
            Hooks::m_VR->MoveRoom(offset * (1.0f - allowed / distance));
    }

    // With the stick or in the air the player doesn't follow the head. The head returns to the player
    // then, so that the player is where the view suggests, e.g. when aiming for a portal in a jump.
    // In proportion to the player's movement (moved): it starts as softly as the player does, and
    // the view doesn't move on its own while the player stands, e.g. against a wall.
    bool PullHeadBack(const Vector &moved)
    {
        const Vector offset = HeadOffset();
        const float distance = VectorLength(offset);
        const bool pull = (g_State.walking || !PlayerOnGround()) && !Hooks::m_VR->m_ApplyPortalRotationOffset;
        static LogLimit limit(10);
        if (pull != g_State.pullingBack && VerboseLog() && limit.Take())
            std::cout << "[Roomscale] pull back " << (pull ? "started" : "ended") << ", head " << distance << " away" << limit.More() << "\n";
        g_State.pullingBack = pull;
        const float movedDistance = VectorLength(moved);
        if (!pull || distance < 0.01f || movedDistance > kMaxStep || movedDistance <= 0)
            return false;
        Hooks::m_VR->MoveRoom(offset * (std::min)(1.0f, kPullBackShare * movedDistance / distance));
        return true;
    }
}

void Roomscale::Move(float viewYaw, float &forward, float &side)
{
    State &state = g_State;
    const Vector offset = HeadOffset();
    const float distance = VectorLength(offset);
    const bool walking = std::sqrt(forward * forward + side * side) >= kStickDeadZone;
    const bool follow = Enabled() && state.hasPosition && !walking && PlayerOnGround()
        && distance >= (state.following ? kStopDistance : kStartDistance);
    static LogLimit followLimit(10);
    if (follow != state.following && VerboseLog() && followLimit.Take())
        std::cout << "[Roomscale] " << (follow ? "following" : "stopped") << ", head " << distance << " away" << followLimit.More() << "\n";
    state.following = follow;
    state.walking = walking;
    // From now on the view has to go along with the player, not stay where the head is.
    if (walking)
        state.lastCommand = {};
    if (!follow)
        return;

    state.direction = offset * (1.0f / distance);
    state.lastCommand = std::chrono::steady_clock::now();
    const float speed = std::clamp(distance * kSpeedPerDistance, kMinSpeed, (float)MAX_LINEAR_SPEED);
    // The head's offset is in the view's world, which turns at a portal only when the view jumps;
    // the player is turned already (see dCreateMove).
    VR *vr = Hooks::m_VR;
    const float pendingYaw = vr->m_ApplyPortalRotationOffset ? vr->m_PortalRotationOffset.y : 0;
    TurnMove(speed, 0, RAD2DEG(std::atan2(offset.y, offset.x)) + pendingYaw, viewYaw, forward, side);
}

bool Roomscale::OnGround()
{
    return PlayerOnGround();
}

bool Roomscale::Update(const Vector &eyes)
{
    const bool lifted = UpdateEyeLift(eyes);
    State &state = g_State;
    if (!Enabled())
    {
        state.hasPosition = false;
        return lifted;
    }

    VR *vr = Hooks::m_VR;
    const Vector last = state.position;
    state.position = eyes;

    // Back from a menu, where no world can be seen: don't walk the player to where the head went.
    // Only sideways: the eye height stays as SeatedMode defines it.
    if (!state.hasPosition)
    {
        state.hasPosition = true;
        vr->MoveRoom(HeadOffset());
        std::cout << "[Roomscale] head centered on the player\n";
        return true;
    }

    Vector step = eyes - last;
    step.z = 0;
    const float sinceCommand = std::chrono::duration<float>(std::chrono::steady_clock::now() - state.lastCommand).count();
    // Against the commanded direction or fast, something else moves the player (platform, push)
    // and the view has to go along.
    const bool roomMoves = sinceCommand <= kCoastSeconds && VectorLength(step) <= kMaxStep
        && DotProduct(step, state.direction) > 0 && PlayerOnGround();
    static LogLimit stepLimit(10);
    if (state.passedPortal && VerboseLog() && stepLimit.Take())
        std::cout << "[Roomscale] step at the portal " << VectorLength(step) << ", room " << (roomMoves ? "moves along" : "stays") << stepLimit.More() << "\n";
    state.passedPortal = false;
    bool moved = false;
    if (roomMoves)
    {
        vr->MoveRoom(step);
        moved = true;
    }

    moved |= PullHeadBack(eyes - last);
    const Vector before = vr->m_HmdPosRelative;
    KeepHeadOutOfWalls(eyes);
    return lifted || moved || before.x != vr->m_HmdPosRelative.x || before.y != vr->m_HmdPosRelative.y;
}

void Roomscale::ThroughPortal(const float (*matrix)[4])
{
    State &state = g_State;
    if (matrix)
    {
        const Vector moved = Rotated(matrix, state.position);
        state.position = { moved.x + matrix[0][3], moved.y + matrix[1][3], moved.z + matrix[2][3] };
        state.direction = Rotated(matrix, state.direction);
    }
    else
    {
        // Without the portal the step at the jump can't be told from the jump: start anew.
        state.hasPosition = false;
    }
    state.passedPortal = true;
    static LogLimit limit(10);
    if (VerboseLog() && limit.Take())
        std::cout << "[Roomscale] portal passage, head " << VectorLength(HeadOffset()) << " away" << limit.More() << "\n";
}

void Roomscale::Reset()
{
    g_State.hasPosition = false;
}

float Roomscale::WalkedDistance(const Vector &position, const Vector &last)
{
    Vector step = position - last;
    step.z = 0;
    const float distance = VectorLength(step);
    return g_State.walking && PlayerOnGround() && distance <= kMaxStep ? distance : 0;
}

// The head stays where it is in the world although the player's eyes move by step (world units,
// horizontal): the room moves along.
void VR::MoveRoom(const Vector &step)
{
    Vector stepInRoom = step;
    VectorPivotXY(stepInRoom, { 0, 0, 0 }, -m_RotationOffset.y);
    m_Center.x += stepInRoom.x / m_VRScale;
    m_Center.y += stepInRoom.y / m_VRScale;
    m_HmdPosRelative.x -= step.x;
    m_HmdPosRelative.y -= step.y;
}
