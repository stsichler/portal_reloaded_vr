#include "carry.h"
#include "convars.h"
#include "game.h"
#include "hooks.h"
#include "sdk.h"
#include "vr.h"
#include "vtables.h"
#include "MinHook.h"
#include <cstdint>
#include <cstring>
#include <iostream>

namespace
{
    // client.dll of Portal Reloaded (PE timestamp 2021-03-02), rvas as found there.
    //
    // CGrabController (vtable rva 0x814164, 9 entries; source portal_grabcontroller_shared.cpp):
    // [6] UpdateObject(player, error, teleport), rva 0x3b4160, ret 0Ch; [7] UpdateObjectVM(player,
    // error), rva 0x3b5cb0, ret 8. Both begin with kUpdate_Start and ask the player's EyeAngles.
    constexpr int kGrab_VTableLength = 9, kGrab_UpdateObject = 6, kGrab_UpdateObjectVM = 7;
    constexpr uint8_t kUpdate_Start[] = { 0x53, 0x8B, 0xDC, 0x83, 0xEC, 0x08, 0x83, 0xE4, 0xF0, 0x83, 0xC4, 0x04, 0x55, 0x8B, 0x6B, 0x04 };
    // C_Portal_Player: [160] EyeAngles, rva 0x273990, returns a static QAngle.
    constexpr int kPlayer_VTableLength = 357, kPlayer_EyeAngles = 160;
    constexpr uint8_t kEyeAngles_Start[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x2C, 0xB8, 0x01, 0x00, 0x00, 0x00, 0x56, 0x8B, 0xF1 };
    // m_hAttachedObject: the carried object (receive table), as in buttons.cpp.
    constexpr uint32_t kPlayer_AttachedObject = 0x20d4, kInvalidHandle = 0xFFFFFFFF;

    using tUpdateObject = bool(__thiscall *)(void *thisptr, void *player, float error, bool teleport);
    using tUpdateObjectVM = bool(__thiscall *)(void *thisptr, void *player, float error);
    using tEyeAngles = QAngle &(__thiscall *)(void *player);
    tUpdateObject oUpdateObject = nullptr;
    tUpdateObjectVM oUpdateObjectVM = nullptr;
    tEyeAngles oEyeAngles = nullptr;

    void *g_Player = nullptr; // whose object is being placed, looking along g_Angles
    QAngle g_Angles;

    void *LocalPlayer()
    {
        Game *game = Hooks::m_Game;
        return game->GetClientEntity(game->m_EngineClient->GetLocalPlayer());
    }

    // While it exists the local player looks where the gun hand points.
    class HandAngles
    {
    public:
        explicit HandAngles(void *player) : m_Saved(g_Player)
        {
            VR *vr = Hooks::m_VR;
            if (!vr->m_IsVREnabled || !player || player != LocalPlayer())
                return;
            g_Angles = vr->m_RightControllerAngAbs;
            Hooks::PendingPortalTurn(g_Angles);
            // The commands have no roll: a host without the mod holds the object without it, too.
            if (!ConVars::ServerReadsHandPose())
                g_Angles.z = 0;
            g_Player = player;
        }
        ~HandAngles() { g_Player = m_Saved; }
        HandAngles(const HandAngles &) = delete;
        HandAngles &operator=(const HandAngles &) = delete;

    private:
        void *m_Saved;
    };

    bool __fastcall hkUpdateObject(void *thisptr, void *, void *player, float error, bool teleport)
    {
        HandAngles hand(player);
        return oUpdateObject(thisptr, player, error, teleport);
    }

    bool __fastcall hkUpdateObjectVM(void *thisptr, void *, void *player, float error)
    {
        HandAngles hand(player);
        return oUpdateObjectVM(thisptr, player, error);
    }

    QAngle &__fastcall hkEyeAngles(void *player, void *)
    {
        return g_Player && player == g_Player ? g_Angles : oEyeAngles(player);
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
}

void Carry::Install()
{
    void **grab = VTables::FindChecked("client.dll", "CGrabController", kGrab_VTableLength);
    void **player = VTables::FindChecked("client.dll", "C_Portal_Player", kPlayer_VTableLength);
    if (!grab || !player || memcmp(grab[kGrab_UpdateObject], kUpdate_Start, sizeof(kUpdate_Start)) != 0
        || memcmp(grab[kGrab_UpdateObjectVM], kUpdate_Start, sizeof(kUpdate_Start)) != 0
        || memcmp(player[kPlayer_EyeAngles], kEyeAngles_Start, sizeof(kEyeAngles_Start)) != 0)
    {
        std::cout << "[Hooks] carrying in the client not found (other game version?): in coop objects follow the head\n";
        return;
    }
    InstallHook("EyeAngles (client)", player[kPlayer_EyeAngles], reinterpret_cast<void *>(&hkEyeAngles), oEyeAngles)
        && InstallHook("UpdateObject (client)", grab[kGrab_UpdateObject], reinterpret_cast<void *>(&hkUpdateObject), oUpdateObject)
        && InstallHook("UpdateObjectVM (client)", grab[kGrab_UpdateObjectVM], reinterpret_cast<void *>(&hkUpdateObjectVM), oUpdateObjectVM);
}

bool Carry::Carrying()
{
    auto player = static_cast<const uint8_t *>(LocalPlayer());
    return player && (Hooks::m_VR->m_GunCarrying || *reinterpret_cast<const uint32_t *>(player + kPlayer_AttachedObject) != kInvalidHandle);
}
