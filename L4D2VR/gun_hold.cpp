// The viewmodel's bones are moved as one, after the game has made them, so that the gun's bone Base
// (its body, everything visible hangs on it) lies in the hand, in the place VR::kGunBaseInModel. Only
// the recoil of "fire1" stays (Base up to 5.8 units back). The attachments (muzzle, lights) are made
// from the bones afterwards. Portal: Revolution VR blends to a fixed offset while carrying instead.
// That works with the game's own model and with the one older versions of the mod brought in
// portal2_dlc3 (Gistix' VR model): it has that place in "idle" and a recoil without the turn.
#include "gun_hold.h"
#include "hooks.h"
#include "vr.h"
#include "vtables.h"
#include "MinHook.h"
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iostream>

namespace
{
    // client.dll of Portal Reloaded (PE timestamp 2021-03-02): C_BaseViewModel (single player, vtable
    // rva 0x73d174) and C_PredictedViewModel (co-op, 0x77b0a4), 234 entries, both [178]
    // BuildTransformations(CStudioHdr *, pos, q, cameraTransform, boneMask, boneComputed), ret 18h: C_BaseAnimating's, rva 0x65a90, VPROF
    // "C_BaseAnimating::BuildTransformations". cameraTransform: the model's place in the world.
    constexpr int kViewModel_VTableLength = 234, kAnimating_BuildTransformations = 178;
    constexpr uint8_t kBuildTransformations_Start[] = { 0x53, 0x8B, 0xDC, 0x83, 0xEC, 0x08, 0x83, 0xE4, 0xF0, 0x83, 0xC4, 0x04, 0x55, 0x8B, 0x6B, 0x04 };
    constexpr uint32_t kAnimating_Bones = 0xb10;    // matrix3x4_t *, world
    constexpr uint32_t kAnimating_Sequence = 0xcf4; // m_nSequence (receive table)
    // The game's own v_portalgun.mdl: its Base in "idle", frame 0, position and z axis (the barrel) in
    // the model (forward, left, up), measured with dev-notes tools/gun_axis.py.
    constexpr int kGameModel_Checksum = static_cast<int>(0x9a3ec547);
    const Vector kGameModel_Base = { 7.041f, -8.354f, -11.35f }, kGameModel_Barrel = { 0.99195f, 0.09316f, 0.08574f };
    constexpr float kMaxRecoil = 6.0f;
    // studiohdr_t v49: checksum, counts and offsets of bones (0xd8 bytes: name's offset +0, flags +0xa0) and
    // sequences (0xd4 bytes: label's offset +4).
    constexpr int kStudio_Checksum = 8, kStudio_BoneCount = 0x9c, kStudio_BoneIndex = 0xa0, kBone_Size = 0xd8, kBone_Flags = 0xa0;
    constexpr int kStudio_SequenceCount = 0xbc, kStudio_SequenceIndex = 0xc0, kSequence_Size = 0xd4, kSequence_Label = 4;

    using tBuildTransformations = void(__thiscall *)(void *thisptr, const uint8_t *const *studioHdr, void *pos, void *q,
                                                     const matrix3x4_t &cameraTransform, int boneMask, void *boneComputed);
    tBuildTransformations oBuildTransformations = nullptr;
    void **g_ViewModelVTables[2] = {};

    int Int(const uint8_t *p) { return *reinterpret_cast<const int *>(p); }

    int FindBase(const uint8_t *hdr)
    {
        static const uint8_t *last = nullptr;
        static int base = -1;
        if (hdr == last)
            return base;
        last = hdr;
        base = -1;
        const uint8_t *bone = hdr + Int(hdr + kStudio_BoneIndex);
        for (int i = 0; i < Int(hdr + kStudio_BoneCount) && base < 0; ++i, bone += kBone_Size)
            if (!strcmp(reinterpret_cast<const char *>(bone + Int(bone)), "ValveBiped.Base"))
                base = i;
        return base;
    }

    bool Recoils(const uint8_t *hdr, int sequence)
    {
        if (sequence < 0 || sequence >= Int(hdr + kStudio_SequenceCount))
            return false;
        const uint8_t *desc = hdr + Int(hdr + kStudio_SequenceIndex) + sequence * kSequence_Size;
        return !strcmp(reinterpret_cast<const char *>(desc + Int(desc + kSequence_Label)), "fire1");
    }

    // a * b, both rotation and position
    matrix3x4_t Product(const matrix3x4_t &a, const matrix3x4_t &b)
    {
        matrix3x4_t result;
        for (int row = 0; row < 3; ++row)
            for (int column = 0; column < 4; ++column)
                result[row][column] = a[row][0] * b[0][column] + a[row][1] * b[1][column] + a[row][2] * b[2][column] + (column == 3 ? a[row][3] : 0);
        return result;
    }

    matrix3x4_t Inverse(const matrix3x4_t &m)
    {
        matrix3x4_t result;
        for (int row = 0; row < 3; ++row)
        {
            for (int column = 0; column < 3; ++column)
                result[row][column] = m[column][row];
            result[row][3] = -(m[0][row] * m[0][3] + m[1][row] * m[1][3] + m[2][row] * m[2][3]);
        }
        return result;
    }

    void __fastcall hkBuildTransformations(void *thisptr, void *, const uint8_t *const *studioHdr, void *pos, void *q,
                                           const matrix3x4_t &cameraTransform, int boneMask, void *boneComputed)
    {
        oBuildTransformations(thisptr, studioHdr, pos, q, cameraTransform, boneMask, boneComputed);
        // The cheap check first: it runs for every animated model.
        void **vtable = *static_cast<void ***>(thisptr);
        if ((vtable != g_ViewModelVTables[0] && vtable != g_ViewModelVTables[1]) || !Hooks::m_VR || !Hooks::m_VR->m_IsVREnabled || !studioHdr || !*studioHdr)
            return;
        const uint8_t *hdr = *studioHdr;
        const auto entity = static_cast<const uint8_t *>(thisptr);
        auto bones = *reinterpret_cast<matrix3x4_t *const *>(entity + kAnimating_Bones);
        const int base = FindBase(hdr);
        const uint8_t *bone = hdr + Int(hdr + kStudio_BoneIndex);
        // Only the bones of the mask have just been made.
        const auto made = [&](int i) { return (Int(bone + i * kBone_Size + kBone_Flags) & boneMask) != 0; };
        if (!bones || base < 0 || !made(base))
            return;

        float recoil = 0;
        if (Recoils(hdr, Int(entity + kAnimating_Sequence)))
        {
            if (Int(hdr + kStudio_Checksum) != kGameModel_Checksum)
                return;
            // The game's recoil also turns the gun by up to 17 degrees: only its way back along the barrel.
            const matrix3x4_t inModel = Product(Inverse(cameraTransform), bones[base]);
            const Vector moved = Vector(inModel[0][3], inModel[1][3], inModel[2][3]) - kGameModel_Base;
            recoil = std::clamp(-DotProduct(moved, kGameModel_Barrel), 0.0f, kMaxRecoil);
        }

        // Base's z is the barrel, along the model's x.
        const Vector origin = VR::kGunBaseInModel;
        const matrix3x4_t held(Vector(0, 1, 0), Vector(0, 0, 1), Vector(1, 0, 0), Vector(origin.x - recoil, -origin.y, origin.z));
        const matrix3x4_t move = Product(Product(cameraTransform, held), Inverse(bones[base]));
        for (int i = 0; i < Int(hdr + kStudio_BoneCount); ++i)
            if (made(i))
                bones[i] = Product(move, bones[i]);
    }
}

void GunHold::Install()
{
    g_ViewModelVTables[0] = VTables::FindChecked("client.dll", "C_BaseViewModel", kViewModel_VTableLength);
    g_ViewModelVTables[1] = VTables::FindChecked("client.dll", "C_PredictedViewModel", kViewModel_VTableLength);
    void *build = g_ViewModelVTables[0] ? g_ViewModelVTables[0][kAnimating_BuildTransformations] : nullptr;
    if (!build || !g_ViewModelVTables[1] || g_ViewModelVTables[1][kAnimating_BuildTransformations] != build ||
        memcmp(build, kBuildTransformations_Start, sizeof(kBuildTransformations_Start)) != 0)
    {
        std::cout << "[Hooks] the viewmodel's BuildTransformations not found (other game version?): the gun is not in the hand\n";
        return;
    }
    const MH_STATUS created = MH_CreateHook(build, reinterpret_cast<void *>(&hkBuildTransformations), reinterpret_cast<void **>(&oBuildTransformations));
    const MH_STATUS status = created == MH_OK ? MH_EnableHook(build) : created;
    if (status != MH_OK)
        std::cout << "[Hooks] BuildTransformations: MinHook error " << status << "\n";
}
