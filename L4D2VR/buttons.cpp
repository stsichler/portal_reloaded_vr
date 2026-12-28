// Pressing buttons with the hands and the portal gun (see buttons.h). In Reloaded a button is mostly
// an invisible brush (func_button) around the cap of a pedestal that is only a prop. The brush is
// larger than the cap, and some maps have one of 32x64x80 units in front of a pedestal: the cap
// counts there, the brush only where there is no pedestal (levers, small buttons).
#include "buttons.h"
#include "arms.h"
#include "game.h"
#include "hooks.h"
#include "log.h"
#include "player_arms.h"
#include "sdk.h"
#include "vr.h"
#include "vtables.h"
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <vector>

namespace
{
    // client.dll of Portal Reloaded (PE timestamp 2021-03-02).
    //
    // C_BaseButton (func_button), vtable rva 0x7470ac, 176 entries. [10] GetAbsOrigin, rva 0x73bb0:
    // 56 8B F1 E8 ? ? ? ? 8D 86 9C 00 00 00 5E C3, [11] GetAbsAngles, rva 0x73bc0, the same with C0:
    // both the same in every entity's vtable, compared before a call.
    constexpr int kButton_VTableLength = 176, kEntity_GetAbsOrigin = 10, kEntity_GetAbsAngles = 11;
    // Receive tables: C_BaseEntity m_nModelIndex (a short), m_Collision +0x410 with m_vecMins +8 and
    // m_vecMaxs +0x14 (the box in the entity's axes: x forward, y left, z up); C_Portal_Player
    // m_hAttachedObject (the object carried, also without the gun).
    constexpr uint32_t kEntity_ModelIndex = 0x350, kEntity_Mins = 0x418, kEntity_Maxs = 0x424;
    constexpr uint32_t kPlayer_AttachedObject = 0x20d4;
    constexpr uint32_t kInvalidHandle = 0xFFFFFFFF;

    // The pedestals' models: switch001 (prop_button), 002 and 003 (the old and the new one of the
    // test chambers). Same shape: the cap is a disc from base along axis by height, with radius, in
    // the model's axes as its animations place it (dev-notes tools/model_vertices.py). Pressed, it's
    // 1.5 units lower.
    const char *const kPedestals[] = { "models/props/switch001.mdl", "models/props/switch002.mdl", "models/props/switch003.mdl" };
    const Vector kCap_Base = { 0.36f, 0, 42.40f }, kCap_Axis = { 0.504f, 0, 0.864f };
    constexpr float kCap_Height = 2.75f, kCap_Radius = 4.6f;
    constexpr float kPedestal_BrushDistance = 64; // a brush closer than that to a pedestal is its button
    constexpr float kBrush_Margin = 1; // around the box

    // So far out of the button before it presses again; 3 felt too far (Stefan).
    constexpr float kReleaseMargin = 1;
    // A hand presses with a ball around its grip, a bit towards the knuckles, and with balls around
    // the wrist and the fingers' joints and tips; the gun with balls along its length.
    constexpr float kHand_PressForward = 1.5f, kHand_PressRadius = 2.0f;
    constexpr float kHand_WristRadius = 1.0f, kHand_FingerRadius = 0.5f;
    constexpr float kGun_PressRadius = 2.5f;
    constexpr int kGun_Samples = 8;
    constexpr auto kPress_MaxAge = std::chrono::milliseconds(200); // not after a pause

    struct Ball
    {
        Vector center;
        float radius;
        const char *part;
        bool right; // the physical hand it belongs to, for the pulse
    };

    struct Button
    {
        int index;
        bool brush;
        Vector origin, forward, right, up;
        Vector mins, maxs; // of a brush

        Vector ToWorld(const Vector &v) const { return origin + forward * v.x - right * v.y + up * v.z; }
        Vector Target() const { return ToWorld(brush ? (mins + maxs) * 0.5f : kCap_Base + kCap_Axis * kCap_Height); }

        // Distance of a point from the cap or the brush's box, 0 inside.
        float Distance(const Vector &point) const
        {
            const Vector d = point - origin;
            const Vector local(DotProduct(d, forward), -DotProduct(d, right), DotProduct(d, up));
            if (brush)
            {
                const Vector nearest(std::clamp(local.x, mins.x, maxs.x), std::clamp(local.y, mins.y, maxs.y), std::clamp(local.z, mins.z, maxs.z));
                return VectorLength(local - nearest);
            }
            const Vector fromBase = local - kCap_Base;
            const float height = DotProduct(fromBase, kCap_Axis);
            const float along = (std::max)({ 0.0f, height - kCap_Height, -height });
            const float across = (std::max)(0.0f, VectorLength(fromBase - kCap_Axis * height) - kCap_Radius);
            return sqrtf(along * along + across * across);
        }
    };

    void **g_ButtonVTable = nullptr;
    std::vector<int> g_Touching; // the buttons a hand or the gun is in
    bool g_Pending = false;
    QAngle g_PressAngles;
    std::chrono::steady_clock::time_point g_PressTime;

    // The hands and the gun as drawn in this frame.
    void FindBalls(VR *vr, std::vector<Ball> &balls)
    {
        Arms::Frame gunHand, otherHand;
        PlayerArms::HandFrames(gunHand, otherHand);
        const bool leftHanded = vr->m_LeftHanded;
        balls.push_back({ gunHand.origin + gunHand.forward * kHand_PressForward, kHand_PressRadius, leftHanded ? "left hand" : "right hand", !leftHanded });
        balls.push_back({ otherHand.origin + otherHand.forward * kHand_PressForward, kHand_PressRadius, leftHanded ? "right hand" : "left hand", leftHanded });
        static std::vector<Vector> points;
        for (int side = 0; side < 2; ++side)
        {
            points.clear();
            PlayerArms::HandPoints(side, points);
            for (size_t p = 0; p < points.size(); ++p)
            {
                if (p == 0)
                    balls.push_back({ points[p], kHand_WristRadius, side == 0 ? "right wrist" : "left wrist", side == 0 });
                else
                    balls.push_back({ points[p], kHand_FingerRadius, side == 0 ? "right fingers" : "left fingers", side == 0 });
            }
        }
        if (!vr->HasPortalGun())
            return;
        // The front ball ends at the muzzle.
        const Vector muzzle = vr->GetMuzzle(vr->m_SetupOrigin), toHand = gunHand.origin - muzzle;
        const float length = VectorLength(toHand);
        const Vector front = length > kGun_PressRadius ? muzzle + toHand * (kGun_PressRadius / length) : gunHand.origin;
        for (int i = 0; i <= kGun_Samples; ++i)
            balls.push_back({ front + (gunHand.origin - front) * (static_cast<float>(i) / kGun_Samples), kGun_PressRadius, "gun", !leftHanded });
    }

    void FindButtons(Game *game, std::vector<Button> &buttons)
    {
        int pedestals[std::size(kPedestals)];
        for (size_t m = 0; m < std::size(kPedestals); ++m)
            pedestals[m] = game->m_ModelInfo->GetModelIndex(kPedestals[m]); // -1: not in this map
        const int highest = game->m_ClientEntityList->GetHighestEntityIndex();
        for (int i = 1; i <= highest; ++i)
        {
            auto entity = reinterpret_cast<const uint8_t *>(game->GetClientEntity(i));
            if (!entity)
                continue;
            void *const *vtable = *reinterpret_cast<void *const *const *>(entity);
            const bool brush = vtable == g_ButtonVTable;
            const int model = *reinterpret_cast<const int16_t *>(entity + kEntity_ModelIndex);
            if (!brush && (model <= 0 || std::find(std::begin(pedestals), std::end(pedestals), model) == std::end(pedestals)))
                continue;
            if (vtable[kEntity_GetAbsOrigin] != g_ButtonVTable[kEntity_GetAbsOrigin] || vtable[kEntity_GetAbsAngles] != g_ButtonVTable[kEntity_GetAbsAngles])
                continue;
            Button button = { i, brush };
            button.origin = *reinterpret_cast<const Vector *(__thiscall *)(const void *)>(vtable[kEntity_GetAbsOrigin])(entity);
            QAngle::AngleVectors(*reinterpret_cast<const QAngle *(__thiscall *)(const void *)>(vtable[kEntity_GetAbsAngles])(entity),
                                 &button.forward, &button.right, &button.up);
            button.mins = *reinterpret_cast<const Vector *>(entity + kEntity_Mins);
            button.maxs = *reinterpret_cast<const Vector *>(entity + kEntity_Maxs);
            buttons.push_back(button);
        }
        // The brushes at the pedestals.
        const auto last = std::remove_if(buttons.begin(), buttons.end(), [&](const Button &button) {
            return button.brush && std::any_of(buttons.begin(), buttons.end(), [&](const Button &pedestal) {
                return !pedestal.brush && VectorLength(button.Target() - pedestal.origin) < kPedestal_BrushDistance;
            });
        });
        buttons.erase(last, buttons.end());
    }
}

void Buttons::Install()
{
    g_ButtonVTable = VTables::FindChecked("client.dll", "C_BaseButton", kButton_VTableLength);
    if (!g_ButtonVTable || !Hooks::m_Game->m_ModelInfo)
    {
        g_ButtonVTable = nullptr;
        std::cout << "[Hooks] buttons not found (other game version?): the hands don't press them\n";
    }
}

void Buttons::Update()
{
    Game *game = Hooks::m_Game;
    VR *vr = Hooks::m_VR;
    auto player = reinterpret_cast<const uint8_t *>(game->GetClientEntity(game->m_EngineClient->GetLocalPlayer()));
    if (!g_ButtonVTable || !vr->m_Arms || !player || !PlayerArms::OwnView())
    {
        g_Touching.clear();
        g_Pending = false;
        return;
    }

    static std::vector<Button> buttons;
    static std::vector<Ball> balls;
    buttons.clear();
    balls.clear();
    FindButtons(game, buttons);
    if (!buttons.empty())
        FindBalls(vr, balls);

    const bool carrying = vr->m_GunCarrying || *reinterpret_cast<const uint32_t *>(player + kPlayer_AttachedObject) != kInvalidHandle;
    std::vector<int> touching;
    bool pressed = false;
    for (const Button &button : buttons)
    {
        const bool wasTouching = std::find(g_Touching.begin(), g_Touching.end(), button.index) != g_Touching.end();
        const float margin = (wasTouching ? kReleaseMargin : 0) + (button.brush ? kBrush_Margin : 0);
        const auto ball = std::find_if(balls.begin(), balls.end(), [&](const Ball &b) { return button.Distance(b.center) <= b.radius + margin; });
        if (ball == balls.end())
            continue;
        touching.push_back(button.index);
        // Not while carrying an object: the game's use would drop it.
        if (wasTouching || pressed || carrying)
            continue;
        pressed = true;
        g_Pending = true;
        g_PressTime = std::chrono::steady_clock::now();
        QAngle::VectorAngles(button.Target() - vr->m_SetupOrigin, g_PressAngles);
        vr->PulseButtonPress(ball->right);
        static LogLimit limit(10);
        if (limit.Take())
            std::cout << "[Buttons] " << (button.brush ? "brush " : "pedestal ") << button.index << " pressed with the " << ball->part << limit.More() << "\n";
    }
    g_Touching = std::move(touching);
}

bool Buttons::TakePress(QAngle &angles)
{
    const bool press = g_Pending && std::chrono::steady_clock::now() - g_PressTime < kPress_MaxAge;
    g_Pending = false;
    if (!press)
        return false;
    angles = g_PressAngles;
    angles.Normalize();
    angles.x = std::clamp(angles.x, -89.0f, 89.0f);
    angles.z = 0;
    return true;
}
