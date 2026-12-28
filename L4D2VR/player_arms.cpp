// The player's arms in its own eyes (see player_arms.h). The game doesn't draw the player model
// there. The mod draws it right before the gun, with the bones of arms.cpp in its bone cache for
// the time of the call: made from the game's bones and the poses of the frame, once per frame.
// Revolution hooks more (BuildTransformations, the player's, gun's and weapon clone's DrawModel,
// GetRenderBounds), because there the player also comes from the world's list with the arms.
#include "player_arms.h"
#include "arms.h"
#include "game.h"
#include "hooks.h"
#include "log.h"
#include "player_scale.h"
#include "portal_view.h"
#include "sdk.h"
#include "vr.h"
#include "vtables.h"
#include "MinHook.h"
#include <Windows.h>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <vector>

namespace
{
    // client.dll of Portal Reloaded (PE timestamp 2021-03-02), rvas as found there.
    //
    // C_Portal_Player (357 entries), IClientRenderable at +4 (vtable rva 0x7b6f54, 45 entries):
    // [9] DrawModel(flags, instance), rva 0x2773c0: 55 8B EC 56 8B F1 80 BE 6C 03 00 00 00. Calls
    // SkipPlayer at +0x44 and loads gpGlobals at +0x54 (8B 15).
    // [11] GetColorModulation(float *), [13] SetupBones(out, maxBones, boneMask, time), rva 0x63f20.
    constexpr int kPlayer_VTableLength = 357, kRenderable_VTableLength = 45;
    constexpr uint32_t kEntity_Renderable = 4;
    constexpr int kRenderable_DrawModel = 9, kRenderable_GetColorModulation = 11, kRenderable_SetupBones = 13;
    constexpr uint8_t kDrawModel_Start[] = { 0x55, 0x8B, 0xEC, 0x56, 0x8B, 0xF1, 0x80, 0xBE, 0x6C, 0x03, 0x00, 0x00, 0x00 };
    constexpr int kDrawModel_SkipCall = 0x44, kDrawModel_LoadGlobals = 0x54;
    constexpr uint32_t kGlobals_CurTime = 0xc;
    constexpr int kBonesUsedByAnything = 0x7FF00; // BONE_USED_BY_ANYTHING

    // SkipPlayer: whether the player isn't drawn in this view (cl_skip_player_render_in_main_view),
    // rva 0x2772a0: 55 8B EC A1 ? ? ? ? 83 EC 20 83 78 30 00 56 8B F1. Loads g_pPortalRender (a
    // pointer, rva 0x93d880) at +0x56 and calls its portal depth (0: the view itself) at +0x5c
    // (rva 0x2b7a00: mov eax, [ecx+0BA0h]).
    constexpr uint8_t kSkipPlayer_Start[] = { 0x55, 0x8B, 0xEC, 0xA1 };
    constexpr int kSkipPlayer_LoadPortalRender = 0x56, kSkipPlayer_DepthCall = 0x5c;
    // SkipPlayer doesn't skip the player when the game shows it itself: when the local player is drawn
    // (C_BasePlayer, rva 0x8e550, thiscall, called at +0x40 after 8B CE: observer mode 2, third
    // person) or taunts (rva 0x274da0, cdecl with the player, called at +0x4a after 56: taunt
    // conditions 0, 2, 3, 4). Then the arms aren't drawn either.
    constexpr int kSkipPlayer_DrawnCall = 0x40, kSkipPlayer_TauntingCall = 0x4a;
    // Neither is set in the partner's view (+remote_view): the game's view is then far from the player.
    // [10] GetAbsOrigin, rva 0x73bb0 (as in buttons.cpp); the view through a portal (see
    // portal_view.cpp) is far from it, too. The eyes are 64 units above the origin, 70 scaled.
    constexpr int kEntity_GetAbsOrigin = 10;
    constexpr uint8_t kGetAbsOrigin_Start[] = { 0x56, 0x8B, 0xF1, 0xE8 };
    constexpr uint8_t kGetAbsOrigin_End[] = { 0x8D, 0x86, 0x9C, 0x00, 0x00, 0x00, 0x5E, 0xC3 };
    constexpr uint32_t kPlayer_ViewThroughPortal = 0x1c50;
    constexpr float kOwnViewMaxDistance = 128;

    // CViewRender::DrawViewModels(view, drawViewmodel), rva 0x1eeb60, after the world: DepthRange(0,
    // 0.1), or with the depth buffer cleared where the player is in or near a portal (rva 0x275150).
    // It sorts the viewmodels into lists and draws them with DrawViewModelList(list, flags), rva
    // 0x1e3130, four times: opaque (flags 0), then translucent (0x80000000), the second pair for
    // grabbed objects. Each renderable's DrawModel gets (two pass ? 9 : 1) | flags.
    constexpr uint32_t kDrawViewModels_Rva = 0x1eeb60, kDrawViewModelList_Rva = 0x1e3130;
    constexpr uint8_t kDrawViewModels_Start[] = { 0x55, 0x8B, 0xEC, 0x81, 0xEC, 0x74, 0x05, 0x00, 0x00, 0x53, 0x56, 0x8B, 0x75, 0x08, 0x57, 0x8B, 0xF9 };
    constexpr uint8_t kDrawViewModelList_Start[] = { 0x55, 0x8B, 0xEC, 0x51, 0x53, 0x8B, 0x5D, 0x08, 0x8B, 0x83, 0x10, 0x01, 0x00, 0x00, 0x57, 0x33, 0xFF };
    constexpr int kStudio_TwoPass = 0x9, kStudio_Translucent = 0x80000000;

    // C_BaseAnimating: bones (matrix3x4_t, world) and CStudioHdr *, see player_scale.cpp.
    constexpr uint32_t kAnimating_Bones = 0xb10, kAnimating_StudioHdr = 0xd84;
    constexpr uint32_t kStudio_BoneCount = 0x9c;

    // CVRenderView (engine.dll, VEngineRenderView013): the colour and alpha of the models drawn.
    constexpr int kRenderView_SetBlend = 4, kRenderView_GetBlend = 5;
    constexpr int kRenderView_SetColorModulation = 6, kRenderView_GetColorModulation = 7;

    using tDrawModel = int(__thiscall *)(void *renderable, int flags, const void *instance);
    using tSetupBones = bool(__thiscall *)(void *renderable, matrix3x4_t *out, int maxBones, int boneMask, float time);
    using tSkipPlayer = bool(__thiscall *)(void *player);
    using tPortalDepth = int(__thiscall *)(void *portalRender);
    using tPlayerDrawn = bool(__thiscall *)(void *player);
    using tTaunting = bool(__cdecl *)(void *player);
    using tGetAbsOrigin = const Vector *(__thiscall *)(const void *entity);
    using tDrawViewModels = void(__thiscall *)(void *viewRender, const void *view, bool drawViewmodel);
    using tDrawViewModelList = void(__thiscall *)(void *viewRender, void *list, int flags);

    tSkipPlayer oSkipPlayer = nullptr;
    tDrawViewModels oDrawViewModels = nullptr;
    tDrawViewModelList oDrawViewModelList = nullptr;
    tPortalDepth PortalDepth = nullptr;
    tPlayerDrawn PlayerDrawn = nullptr;
    tTaunting Taunting = nullptr;
    tGetAbsOrigin GetAbsOrigin = nullptr;
    void **g_PlayerVTable = nullptr;
    void *const *g_PortalRender = nullptr;
    const uint8_t *const *g_Globals = nullptr;

    bool g_Eyes = false; // the eyes are being rendered, with arms
    bool g_OwnView = true; // this frame shows the player's own first-person view
    bool g_InViewModels = false; // DrawViewModels of an eye's main view draws the arms
    int g_Passes = 0; // 1 opaque, 2 translucent: drawn there already
    bool g_Drawing = false; // the player is being drawn with the arms
    bool g_BonesTried = false; // for this frame
    std::vector<matrix3x4_t> g_ArmBones, g_GameBones;

    template <typename R, typename... Args>
    R CallVirtual(void *object, int index, Args... args)
    {
        return (*reinterpret_cast<R(__thiscall ***)(void *, Args...)>(object))[index](object, args...);
    }

    uint8_t *CallTarget(uint8_t *call)
    {
        return *call == 0xE8 ? call + 5 + *reinterpret_cast<int32_t *>(call + 1) : nullptr;
    }

    uint8_t *LocalPlayer()
    {
        Game *game = Hooks::m_Game;
        auto player = reinterpret_cast<uint8_t *>(game->GetClientEntity(game->m_EngineClient->GetLocalPlayer()));
        return player && *reinterpret_cast<void ***>(player) == g_PlayerVTable ? player : nullptr;
    }

    matrix3x4_t *BoneCache(uint8_t *player)
    {
        return *reinterpret_cast<matrix3x4_t **>(player + kAnimating_Bones);
    }

    Arms::Frame HandFrame(const Vector &controller, const Vector &forward, const Vector &right, const Vector &up, const Vector &grip)
    {
        return { controller + forward * grip.x + right * grip.y + up * grip.z, forward, -right, up };
    }

    // In the space of the view's origin: where the game's eye is, also if that is through a portal.
    // The player model may be on the other side then; only its pose counts (arms.cpp).
    Arms::Input ArmsInput()
    {
        VR *vr = Hooks::m_VR;
        const Vector eyes = vr->m_SetupOrigin;
        Arms::Input input;
        input.head = vr->m_6DOF ? eyes + vr->m_HmdPosRelative : eyes;
        input.eyes = vr->GetViewOrigin(eyes);
        // The head's heading, also looking straight up or down.
        const Vector &f = vr->m_HmdForward, &u = vr->m_HmdUp;
        const float flat = std::sqrt(f.x * f.x + f.y * f.y);
        input.headYaw = RAD2DEG(std::atan2(f.y * flat - u.y * f.z, f.x * flat - u.x * f.z));
        input.headForward = f;
        input.headUp = u;
        input.unitsPerMeter = vr->m_VRScale;
        input.bodyHeight = vr->m_BodyHeight;

        QAngle aim = vr->m_RightControllerAngAbs;
        aim.z = 0;
        Vector forward, right, up;
        QAngle::AngleVectors(aim, &forward, &right, &up);
        input.aim = { Vector(0, 0, 0), forward, -right, up };

        input.gunInRightHand = !vr->m_LeftHanded;
        PlayerArms::HandFrames(input.gunHand, input.otherHand);
        return input;
    }

    // The arms of this frame into g_ArmBones, once; false if there are none.
    bool MakeBones(uint8_t *player)
    {
        if (g_BonesTried)
            return !g_ArmBones.empty();
        g_BonesTried = true;
        g_ArmBones.clear();
        void *renderable = player + kEntity_Renderable;
        const float time = *reinterpret_cast<const float *>(*g_Globals + kGlobals_CurTime);
        if (!CallVirtual<bool, matrix3x4_t *, int, int, float>(renderable, kRenderable_SetupBones, nullptr, -1, kBonesUsedByAnything, time))
            return false;
        auto studio = *reinterpret_cast<const uint8_t *const *const *>(player + kAnimating_StudioHdr);
        const matrix3x4_t *bones = BoneCache(player);
        if (!studio || !*studio || !bones)
            return false;
        g_ArmBones.assign(bones, bones + *reinterpret_cast<const int *>(*studio + kStudio_BoneCount));
        // arms.cpp scales the model's own size by BodyHeight.
        PlayerScale::Undo(player, g_ArmBones.data(), g_ArmBones.size());
        if (!Arms::Apply(*studio, g_ArmBones.data(), ArmsInput()))
            g_ArmBones.clear();
        return !g_ArmBones.empty();
    }

    void MoveBones(matrix3x4_t *bones, size_t count, const float (*m)[4])
    {
        for (size_t i = 0; i < count; ++i)
        {
            const matrix3x4_t b = bones[i];
            for (int row = 0; row < 3; ++row)
                for (int column = 0; column < 4; ++column)
                    bones[i][row][column] = m[row][0] * b[0][column] + m[row][1] * b[1][column] + m[row][2] * b[2][column] + (column == 3 ? m[row][3] : 0);
        }
    }

    // One pass (opaque or translucent) of the arms, each once per eye.
    void DrawArms(int flags)
    {
        const int pass = flags & kStudio_Translucent ? 2 : 1;
        if (!g_InViewModels || (g_Passes & pass))
            return;
        g_Passes |= pass;
        uint8_t *player = LocalPlayer();
        if (!player || !MakeBones(player))
            return;
        matrix3x4_t *cache = BoneCache(player);
        const size_t count = g_ArmBones.size(), size = count * sizeof(matrix3x4_t);
        g_GameBones.assign(cache, cache + count);
        memcpy(cache, g_ArmBones.data(), size);
        // An eye through a portal sees the arms on its side, like the gun.
        if (const auto matrix = PortalView::EyeMatrix())
            MoveBones(cache, count, matrix);

        void *renderable = player + kEntity_Renderable, *renderView = Hooks::m_Game->m_EngineViewRender;
        const uint8_t instance[4] = { 255 }; // RenderableInstance_t: the alpha
        float color[3] = { 1, 1, 1 }, lastColor[3];
        const float lastBlend = CallVirtual<float>(renderView, kRenderView_GetBlend);
        CallVirtual<void, float *>(renderView, kRenderView_GetColorModulation, lastColor);
        CallVirtual<void, float *>(renderable, kRenderable_GetColorModulation, color);
        CallVirtual<void, const float *>(renderView, kRenderView_SetColorModulation, color);
        CallVirtual<void, float>(renderView, kRenderView_SetBlend, 1.0f);

        const matrix3x4_t first = cache[0];
        g_Drawing = true;
        const int drawn = CallVirtual<int, int, const void *>(renderable, kRenderable_DrawModel, kStudio_TwoPass | flags, instance);
        g_Drawing = false;

        CallVirtual<void, const float *>(renderView, kRenderView_SetColorModulation, lastColor);
        CallVirtual<void, float>(renderView, kRenderView_SetBlend, lastBlend);

        // The game's bones back, unless it made new ones while drawing (it shouldn't).
        const bool kept = BoneCache(player) == cache && memcmp(&cache[0], &first, sizeof(first)) == 0;
        if (kept)
            memcpy(cache, g_GameBones.data(), size);
        static bool logged[2] = {};
        if (!logged[pass - 1])
        {
            logged[pass - 1] = true;
            std::cout << "[Arms] first " << (pass == 1 ? "opaque" : "translucent") << " pass: DrawModel " << drawn
                      << (kept ? "" : ", THE GAME MADE NEW BONES WHILE DRAWING") << "\n";
        }
    }

    // Also asked by the particles of the player (rva 0x179be1): they stay hidden.
    bool __fastcall hkSkipPlayer(void *player, void *)
    {
        return g_Drawing ? false : oSkipPlayer(player);
    }

    void __fastcall hkDrawViewModelList(void *viewRender, void *, void *list, int flags)
    {
        DrawArms(flags);
        oDrawViewModelList(viewRender, list, flags);
    }

    // The main view of an eye, not those in portals. Where the game draws no viewmodel (maps
    // without the gun) the arms come after it, in the world.
    void __fastcall hkDrawViewModels(void *viewRender, void *, const void *view, bool drawViewmodel)
    {
        g_InViewModels = g_Eyes && g_OwnView && *g_PortalRender && PortalDepth(*g_PortalRender) == 0;
        g_Passes = 0;
        oDrawViewModels(viewRender, view, drawViewmodel);
        DrawArms(0);
        DrawArms(kStudio_Translucent);
        g_InViewModels = false;
    }

    template <typename F>
    bool InstallHook(const char *name, void *target, void *detour, F &original)
    {
        const MH_STATUS created = MH_CreateHook(target, detour, reinterpret_cast<void **>(&original));
        const MH_STATUS status = created == MH_OK ? MH_EnableHook(target) : created;
        if (status != MH_OK)
            std::cout << "[Hooks] " << name << ": MinHook error " << status << "\n";
        return status == MH_OK;
    }

    bool InstallHooks()
    {
        auto client = reinterpret_cast<uint8_t *>(GetModuleHandleA("client.dll"));
        g_PlayerVTable = VTables::FindChecked("client.dll", "C_Portal_Player", kPlayer_VTableLength);
        void **renderable = VTables::FindChecked("client.dll", "C_Portal_Player", kRenderable_VTableLength, kEntity_Renderable);
        if (!client || !g_PlayerVTable || !renderable || !Hooks::m_Game->m_EngineViewRender)
            return false;

        auto drawModel = static_cast<uint8_t *>(renderable[kRenderable_DrawModel]);
        if (memcmp(drawModel, kDrawModel_Start, sizeof(kDrawModel_Start)) != 0 || drawModel[kDrawModel_LoadGlobals] != 0x8B || drawModel[kDrawModel_LoadGlobals + 1] != 0x15)
            return false;
        g_Globals = *reinterpret_cast<const uint8_t *const **>(drawModel + kDrawModel_LoadGlobals + 2);

        uint8_t *skipPlayer = CallTarget(drawModel + kDrawModel_SkipCall);
        if (!skipPlayer || memcmp(skipPlayer, kSkipPlayer_Start, sizeof(kSkipPlayer_Start)) != 0
            || skipPlayer[kSkipPlayer_LoadPortalRender] != 0x8B || skipPlayer[kSkipPlayer_LoadPortalRender + 1] != 0x0D)
            return false;
        g_PortalRender = *reinterpret_cast<void *const **>(skipPlayer + kSkipPlayer_LoadPortalRender + 2);
        PortalDepth = reinterpret_cast<tPortalDepth>(CallTarget(skipPlayer + kSkipPlayer_DepthCall));
        if (skipPlayer[kSkipPlayer_DrawnCall - 2] == 0x8B && skipPlayer[kSkipPlayer_DrawnCall - 1] == 0xCE && skipPlayer[kSkipPlayer_TauntingCall - 1] == 0x56)
        {
            PlayerDrawn = reinterpret_cast<tPlayerDrawn>(CallTarget(skipPlayer + kSkipPlayer_DrawnCall));
            Taunting = reinterpret_cast<tTaunting>(CallTarget(skipPlayer + kSkipPlayer_TauntingCall));
        }
        if (!PlayerDrawn || !Taunting)
        {
            PlayerDrawn = nullptr;
            Taunting = nullptr;
            std::cout << "[Hooks] SkipPlayer: third person and taunts not found: the arms are drawn there too\n";
        }
        auto absOrigin = static_cast<const uint8_t *>(g_PlayerVTable[kEntity_GetAbsOrigin]);
        if (memcmp(absOrigin, kGetAbsOrigin_Start, sizeof(kGetAbsOrigin_Start)) == 0 && memcmp(absOrigin + 8, kGetAbsOrigin_End, sizeof(kGetAbsOrigin_End)) == 0)
            GetAbsOrigin = reinterpret_cast<tGetAbsOrigin>(g_PlayerVTable[kEntity_GetAbsOrigin]);
        else
            std::cout << "[Hooks] GetAbsOrigin of the player not found: arms in the partner's view, too\n";

        uint8_t *drawViewModels = client + kDrawViewModels_Rva, *drawViewModelList = client + kDrawViewModelList_Rva;
        if (!PortalDepth || memcmp(drawViewModels, kDrawViewModels_Start, sizeof(kDrawViewModels_Start)) != 0
            || memcmp(drawViewModelList, kDrawViewModelList_Start, sizeof(kDrawViewModelList_Start)) != 0)
            return false;

        return InstallHook("SkipPlayer", skipPlayer, reinterpret_cast<void *>(&hkSkipPlayer), oSkipPlayer)
            && InstallHook("DrawViewModelList", drawViewModelList, reinterpret_cast<void *>(&hkDrawViewModelList), oDrawViewModelList)
            && InstallHook("DrawViewModels", drawViewModels, reinterpret_cast<void *>(&hkDrawViewModels), oDrawViewModels);
    }
}

void PlayerArms::Install()
{
    if (!InstallHooks())
        std::cout << "[Hooks] drawing of the player or the viewmodels not found (other game version?): no arms\n";
}

void PlayerArms::BeginEyes()
{
    g_Eyes = Hooks::m_VR->m_Arms;
    g_BonesTried = false;
    uint8_t *player = g_Eyes ? LocalPlayer() : nullptr;
    // Each cause once per map: entering the partner's view, the game switches between both views
    // for a few frames.
    static LogLimit shownLimit(1), farLimit(1);
    bool own = true;
    if (player && PlayerDrawn && (PlayerDrawn(player) || Taunting(player)))
    {
        own = false;
        if (g_OwnView && shownLimit.Take())
            std::cout << "[Arms] the game shows the player itself (third person, taunt, death): no arms there\n";
    }
    else if (player && GetAbsOrigin && !player[kPlayer_ViewThroughPortal]
             && VectorLength(Hooks::m_VR->m_SetupOrigin - *GetAbsOrigin(player)) > kOwnViewMaxDistance)
    {
        own = false;
        if (g_OwnView && farLimit.Take())
            std::cout << "[Arms] the view is far from the player (partner's view): no arms there\n";
    }
    g_OwnView = own;
}

bool PlayerArms::OwnView()
{
    return g_OwnView;
}

void PlayerArms::EndEyes()
{
    g_Eyes = false;
}

void PlayerArms::HandFrames(Arms::Frame &gunHand, Arms::Frame &otherHand)
{
    // The "right" controller is the gun hand's, also when left-handed.
    VR *vr = Hooks::m_VR;
    const Vector eyes = vr->m_SetupOrigin;
    gunHand = HandFrame(vr->GetRightControllerAbsPos(eyes), vr->m_RightControllerForward, vr->m_RightControllerRight,
                        vr->m_RightControllerUp, vr->HandGrip(!vr->m_LeftHanded));
    otherHand = HandFrame(vr->GetLeftControllerAbsPos(eyes), vr->m_LeftControllerForward, vr->m_LeftControllerRight,
                          vr->m_LeftControllerUp, vr->HandGrip(vr->m_LeftHanded));
}

void PlayerArms::HandPoints(int side, std::vector<Vector> &points)
{
    if (g_BonesTried && !g_ArmBones.empty())
        Arms::HandPoints(g_ArmBones.data(), g_ArmBones.size(), side, points);
}
