// The player model (Test Subject 4509) as tall as the player (BodyHeight), scaled around its feet:
// in portals, in its shadow and with the third-person portal gun (bone merged onto its hand). The
// game scales the bones of a model with a model scale at one spot,
// C_BaseAnimating::ApplyBoneMatrixTransform; the hook there does the same for the local player with the scale of BodyHeight. The view, the
// first-person portal gun and the player's hull stay as they are. Taken over from Portal:
// Revolution VR (61a531a), which scales the bones after BuildTransformations; without the arms.
// Test aid: L4D2VR_TRACE_BODY=1 logs its height once per second (Trace below).
#include "player_scale.h"
#include "game.h"
#include "hooks.h"
#include "log.h"
#include "sdk.h"
#include "vr.h"
#include "vtables.h"
#include "MinHook.h"
#include <Windows.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>

namespace
{
    // client.dll of Portal Reloaded (PE timestamp 2021-03-02), rvas as found there.
    //
    // C_Portal_Player (vtable rva 0x7b700c, 357 entries) [179]: C_BaseAnimating::
    // ApplyBoneMatrixTransform(matrix3x4_t &), rva 0x5f3e0, ret 4, shared by all models. It starts
    // with 55 8B EC 83 EC 10 57 8B F9 E8 (call GetModelScale, rva 0x5ea30: m_flModelScale +0xb7c),
    // scales the bone around GetRenderOrigin (IClientRenderable at +4, [1]) unless the scale is 1.
    // C_BaseAnimating::BuildTransformations (rva 0x65a90, [178]; VPROF
    // "C_BaseAnimating::BuildTransformations") calls it in world space at rva 0x65f0a for each root
    // bone (parent -1) it made, and at rva 0x65c85 for bones of another kind (not examined); the
    // other bones are made from their parent afterwards and so get the scale too. The player's
    // [178] is C_BaseFlex's (rva 0x7ac10), which ends with a call of it. Caller of [178]:
    // C_BaseAnimating::SetupBones (VPROF "C_BaseAnimating::SetupBones", call [edx+2C8h] at rva
    // 0x645c0).
    constexpr int kPlayer_VTableLength = 357, kAnimating_ApplyBoneMatrixTransform = 179;
    constexpr uint8_t kApplyBoneMatrixTransform_Start[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x10, 0x57, 0x8B, 0xF9, 0xE8 };
    constexpr int kEntity_Renderable = 4, kRenderable_GetRenderOrigin = 1;
    // Only for the trace. C_BaseAnimating: the bones (matrix3x4_t, world space; BuildTransformations
    // writes them at [this+0xb10] + 0x30 * bone) and the CStudioHdr * (GetModelScale reads it,
    // after LockStudioHdr rva 0x5aeb0), whose first member is the studiohdr_t: name +0xc, bone
    // count +0x9c, bones +0xa0 (mstudiobone_t, 0xd8 bytes, its name's offset at +0).
    constexpr int kAnimating_Bones = 0xb10, kAnimating_StudioHdr = 0xd84;
    constexpr int kStudio_Name = 0xc, kStudio_BoneCount = 0x9c, kStudio_BoneIndex = 0xa0, kBone_Size = 0xd8;

    constexpr float kPlayer_Height = 76.0f; // units: the player model's crown, upright (bind pose)

    using tApplyBoneMatrixTransform = void(__thiscall *)(void *thisptr, float (*transform)[4]);
    using tGetRenderOrigin = const float *(__thiscall *)(void *renderable);
    tApplyBoneMatrixTransform oApplyBoneMatrixTransform = nullptr;
    void **g_PlayerVTable = nullptr;

    // The player model's height at VRScale (units per meter) is BodyHeight; 1 for 170 cm at 44.7.
    float Scale()
    {
        const VR *vr = Hooks::m_VR;
        return std::clamp(vr->m_BodyHeight / 100 * vr->m_VRScale / kPlayer_Height, 0.5f, 2.0f);
    }

    const float *Feet(void *player)
    {
        void *renderable = static_cast<uint8_t *>(player) + kEntity_Renderable;
        return (*reinterpret_cast<tGetRenderOrigin *const *>(renderable))[kRenderable_GetRenderOrigin](renderable);
    }

    void ScaleAround(const float *feet, float (*transform)[4], float scale)
    {
        for (int row = 0; row < 3; ++row)
        {
            float *m = transform[row];
            m[0] *= scale;
            m[1] *= scale;
            m[2] *= scale;
            m[3] = feet[row] + (m[3] - feet[row]) * scale;
        }
    }

    bool TraceEnabled()
    {
        static const bool enabled = [] {
            const char *env = getenv("L4D2VR_TRACE_BODY");
            return env && atoi(env) != 0;
        }();
        return enabled;
    }

    // Once per second, heights above the feet: the root bone as the game made it and as scaled, and
    // from the bones of the last build (all scaled) the highest one, with its name, and the lowest.
    void Trace(void *player, const float *feet, float gameZ, float scaledZ, float scale)
    {
        static ULONGLONG last = 0;
        const ULONGLONG now = GetTickCount64();
        if (now - last < 1000)
            return;
        last = now;
        const auto entity = static_cast<const uint8_t *>(player);
        const uint8_t *const *studio = *reinterpret_cast<const uint8_t *const *const *>(entity + kAnimating_StudioHdr);
        const auto bones = *reinterpret_cast<const float (*const *)[3][4]>(entity + kAnimating_Bones);
        if (!studio || !*studio || !bones)
            return;
        const uint8_t *hdr = *studio;
        const int count = *reinterpret_cast<const int *>(hdr + kStudio_BoneCount);
        const uint8_t *bone = hdr + *reinterpret_cast<const int *>(hdr + kStudio_BoneIndex);
        float top = -1e9f, bottom = 1e9f;
        const char *topName = "?";
        for (int i = 0; i < count; ++i, bone += kBone_Size)
        {
            const float z = bones[i][2][3] - feet[2];
            if (z > top)
            {
                top = z;
                topName = reinterpret_cast<const char *>(bone + *reinterpret_cast<const int *>(bone));
            }
            bottom = (std::min)(bottom, z);
        }
        char line[384];
        snprintf(line, sizeof(line),
                 "[Trace] body %.63s scale=%.4f feet=%.3f,%.3f,%.3f root game=%.3f scaled=%.3f top=%.3f (%.40s) bottom=%.3f bones=%d\n",
                 reinterpret_cast<const char *>(hdr + kStudio_Name), scale, feet[0], feet[1], feet[2], gameZ, scaledZ, top, topName,
                 bottom, count);
        std::cout << line;
    }

    void __fastcall hkApplyBoneMatrixTransform(void *thisptr, void *, float (*transform)[4])
    {
        oApplyBoneMatrixTransform(thisptr, transform);
        // The cheap check first: it runs for every bone of every model.
        if (*static_cast<void ***>(thisptr) != g_PlayerVTable || !Hooks::m_VR)
            return;
        Game *game = Hooks::m_Game;
        if (thisptr != game->GetClientEntity(game->m_EngineClient->GetLocalPlayer()))
            return;

        const float scale = Scale();
        // The first always, the changes (many while the menu's value changes) only in the verbose log.
        static float loggedScale = 0;
        if (scale != loggedScale && (loggedScale == 0 || VerboseLog()))
        {
            loggedScale = scale;
            std::cout << "[Body] the player scaled by " << scale << " (BodyHeight " << Hooks::m_VR->m_BodyHeight << ")\n";
        }
        const float *feet = Feet(thisptr);
        const float gameZ = transform[2][3] - feet[2];
        if (std::fabs(scale - 1) >= 1e-4f)
            ScaleAround(feet, transform, scale);
        if (TraceEnabled())
            Trace(thisptr, feet, gameZ, transform[2][3] - feet[2], scale);
    }
}

void PlayerScale::Undo(void *player, matrix3x4_t *bones, size_t count)
{
    const float scale = Scale();
    if (!oApplyBoneMatrixTransform || std::fabs(scale - 1) < 1e-4f)
        return;
    const float *feet = Feet(player);
    for (size_t i = 0; i < count; ++i)
        ScaleAround(feet, bones[i].m_matrix, 1 / scale);
}

void PlayerScale::Install()
{
    g_PlayerVTable = VTables::FindChecked("client.dll", "C_Portal_Player", kPlayer_VTableLength);
    void *apply = g_PlayerVTable ? VTables::FollowJump(g_PlayerVTable[kAnimating_ApplyBoneMatrixTransform]) : nullptr;
    if (!apply || memcmp(apply, kApplyBoneMatrixTransform_Start, sizeof(kApplyBoneMatrixTransform_Start)) != 0)
    {
        std::cout << "[Hooks] ApplyBoneMatrixTransform not found (other game version?): the player model keeps the game's height\n";
        return;
    }
    const MH_STATUS created = MH_CreateHook(apply, reinterpret_cast<void *>(&hkApplyBoneMatrixTransform), reinterpret_cast<void **>(&oApplyBoneMatrixTransform));
    const MH_STATUS status = created == MH_OK ? MH_EnableHook(apply) : created;
    if (status != MH_OK)
        std::cout << "[Hooks] ApplyBoneMatrixTransform: MinHook error " << status << "\n";
}
