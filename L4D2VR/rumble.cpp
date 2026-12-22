// The game's gamepad rumble goes to the VR controllers. Path in client.dll (as c_rumble.cpp of the
// Alien Swarm SDK): user message Rumble -> RumbleEffect -> CRumbleEffects::StartEffect puts the
// effect into one of 3 channels per user; each frame CRumbleEffects::UpdateEffects mixes the
// channels and calls inputsystem->SetRumble(left, right, user). StartEffect and UpdateEffects both
// ask input [15] (controller mode, with the user) and do nothing or zero the motors without a
// gamepad: [15] answers true for exactly these two calls. Switching the whole game to controller
// mode would change hints, menus and much more. Taken over from Portal: Revolution VR (0db0e62).
#include "rumble.h"
#include "game.h"
#include "sdk.h"
#include "log.h"
#include "sigscanner.h"
#include "vr.h"
#include "vtables.h"
#include "MinHook.h"
#include <Windows.h>
#include <intrin.h>
#include <algorithm>
#include <atomic>
#include <utility>
#include <cstdint>
#include <iostream>
#include <string>

namespace
{
    // client.dll of Portal Reloaded (PE timestamp 2021-03-02), rvas as found there.
    //
    // CRumbleEffects::StartEffect(user, effect, data, flags), rva 0xbe0e0, starts with
    // 55 8B EC 57 8B F9 8A 4D 0C 84 C9 75 2A; uses ConVarRef "joy_vibration". The check:
    // mov ecx, [input]; mov edx, [ecx]; mov eax, [edx+3Ch]; push ebx; mov ebx, [ebp+8]; push ebx;
    // call eax; test al, al; je
    const char *const kStartCheck = "8B 0D ? ? ? ? 8B 11 8B 42 3C 53 8B 5D 08 53 FF D0 84 C0 0F 84";
    constexpr int kStartCheck_Rva = 0xbe18d, kStartCheck_Return = 18;
    // CRumbleEffects::UpdateEffects(user, curtime), rva 0xbe420, starts with
    // 55 8B EC 83 EC 10 8B 45 08 0F 57 C0 53 8B D9; uses cl_rumblescale and "joy_vibration", ends
    // with the call of SetRumble ([edx+68h]). The check: mov ecx, [input]; mov eax, [ecx];
    // mov edx, [ebp+8]; mov eax, [eax+3Ch]; push edx; call eax; test al, al; je
    const char *const kUpdateCheck = "8B 0D ? ? ? ? 8B 01 8B 55 08 8B 40 3C 52 FF D0 84 C0 74";
    constexpr int kUpdateCheck_Rva = 0xbe527, kUpdateCheck_Return = 17;
    // Its caller, rva 0xbe5b0 (55 8B EC 56 8B 75 08 56 E8): mov ecx, offset g_RumbleEffects;
    // call UpdateEffects; pop esi; pop ebp; ret
    const char *const kEffectsAddress = "F3 0F 11 04 24 56 B9 ? ? ? ? E8 ? ? ? ? 5E 5D C3";
    constexpr int kEffectsAddress_Rva = 0xbe5e0, kEffectsAddress_Operand = 7;

    // The global input is a C_Paint_Input (client.dll, derived from CInput; vtable rva 0x7b0d3c,
    // 66 entries). [15] bool (int user), CInput's, rva 0x151060:
    // 55 8B EC 8B 45 08 56 8B F1 83 F8 FF 75 10 (user -1: asks the engine for the active one).
    constexpr int kInput_VTableLength = 66, kInput_ControllerMode = 15;
    // CInputSystem (inputsystem.dll, vtable rva 0x17384, 66 entries) [26] SetRumble(left, right,
    // user), rva 0x1610: 55 8B EC 80 B9 7D 36 00 00 00 F3 0F 10 45 0C. [27] is StopRumble(user).
    constexpr int kInputSystem_VTableLength = 66, kInputSystem_SetRumble = 26;

    // g_RumbleEffects: per user 0x3c bytes, 3 channels of 0x14: +4 effect index, +0xc active.
    constexpr int kRumble_UserSize = 0x3c, kRumble_Channels = 3, kRumble_ChannelSize = 0x14;
    constexpr int kRumble_ChannelEffect = 4, kRumble_ChannelActive = 0xc;
    // Effects of the portal gun: only the gun hand. A shot starts 25 (0.6 on the left motor) and 27
    // (0.25 on both) at once, as in Portal: Revolution, where 27 alone comes from a shot that fizzles.
    constexpr int kRumbleEffect_PortalGunFired = 25, kRumbleEffect_PortalGunFizzled = 27;

    // C_WeaponPortalgun (vtable by RTTI): m_bOpenProngs +0xea0, its RecvProp set up at rva 0x3d7284
    // right after m_iLastFiredPortal (+0xe9c). Set with the pickup animation: the gun holds an
    // object. The player's GetActiveWeapon is vtable [242] (+968, as for the laser).
    constexpr int kPortalgun_OpenProngs = 0xea0, kPlayer_GetActiveWeapon = 242;

    using tControllerMode = bool(__thiscall *)(void *thisptr, int user);
    using tSetRumble = void(__thiscall *)(void *thisptr, float left, float right, int user);
    tControllerMode oControllerMode = nullptr;
    tSetRumble oSetRumble = nullptr;
    const uint8_t *g_StartCheckReturn = nullptr;
    const uint8_t *g_UpdateCheckReturn = nullptr;
    const uint8_t *g_RumbleEffects = nullptr;

    std::atomic<float> g_Amplitude{0};
    std::atomic<bool> g_GunOnly{false};
    std::atomic<ULONGLONG> g_SetAt{0};

    bool __fastcall hkControllerMode(void *thisptr, void *, int user)
    {
        const void *caller = _ReturnAddress();
        if (caller == g_StartCheckReturn || caller == g_UpdateCheckReturn)
            return true;
        return oControllerMode(thisptr, user);
    }

    // True if all active channels of the user hold portal gun effects. Logs the effects when
    // they change (VerboseLog).
    bool GunOnly(int user)
    {
        if (user < 0 || user > 1)
            return false;
        bool gun = false, other = false;
        std::string effects;
        for (int i = 0; i < kRumble_Channels; ++i)
        {
            const uint8_t *channel = g_RumbleEffects + user * kRumble_UserSize + i * kRumble_ChannelSize;
            if (!channel[kRumble_ChannelActive])
                continue;
            const int effect = *reinterpret_cast<const int *>(channel + kRumble_ChannelEffect);
            effects += " " + std::to_string(effect);
            if (effect == kRumbleEffect_PortalGunFired || effect == kRumbleEffect_PortalGunFizzled)
                gun = true;
            else
                other = true;
        }
        static std::string lastEffects;
        static LogLimit limit(20);
        if (effects != lastEffects && VerboseLog() && limit.Take())
            std::cout << "[Rumble] effects:" << (effects.empty() ? " none" : effects) << limit.More() << "\n";
        lastEffects = effects;
        return gun && !other;
    }

    void __fastcall hkSetRumble(void *thisptr, void *, float left, float right, int user)
    {
        if (user == 0)
        {
            const float amplitude = left > right ? left : right;
            static bool logged = false;
            if (!logged && amplitude > 0)
            {
                logged = true;
                std::cout << "[Rumble] first rumble from the game\n";
            }
            g_Amplitude = amplitude;
            g_GunOnly = GunOnly(user) && amplitude > 0;
            g_SetAt = GetTickCount64();
        }
        oSetRumble(thisptr, left, right, user);
    }

    // The match of signature in client.dll, expected at rva; nullptr if missing or not unique.
    const uint8_t *Find(const char *signature, int rva)
    {
        const int found = SigScanner::VerifyOffset("client.dll", rva, signature);
        if (found < 0)
            return nullptr;
        return reinterpret_cast<const uint8_t *>(GetModuleHandleA("client.dll")) + (found > 0 ? found : rva);
    }

    bool Hook(const char *name, void *target, void *detour, void **original)
    {
        const MH_STATUS created = MH_CreateHook(target, detour, original);
        const MH_STATUS status = created == MH_OK ? MH_EnableHook(target) : created;
        if (status != MH_OK)
            std::cout << "[Hooks] " << name << ": MinHook error " << status << "\n";
        return status == MH_OK;
    }
}

void Rumble::Install()
{
    const uint8_t *startCheck = Find(kStartCheck, kStartCheck_Rva);
    const uint8_t *updateCheck = Find(kUpdateCheck, kUpdateCheck_Rva);
    const uint8_t *effectsAddress = Find(kEffectsAddress, kEffectsAddress_Rva);
    using tCreateInterface = void *(__cdecl *)(const char *name, int *returnCode);
    const auto createInterface = reinterpret_cast<tCreateInterface>(GetProcAddress(GetModuleHandleA("inputsystem.dll"), "CreateInterface"));
    void *inputSystem = createInterface ? createInterface("InputSystemVersion001", nullptr) : nullptr;
    // Both checks ask the same object: the global input (CInput), its address after 8B 0D.
    const auto globalOf = [](const uint8_t *check) { return check ? *reinterpret_cast<void *const *const *>(check + 2) : nullptr; };
    void *const *input = globalOf(startCheck);
    void **inputVTable = VTables::FindChecked("client.dll", "C_Paint_Input", kInput_VTableLength);
    void **inputSystemVTable = VTables::FindChecked("inputsystem.dll", "CInputSystem", kInputSystem_VTableLength);
    if (!startCheck || !updateCheck || !effectsAddress || !inputSystem || !input || !*input || globalOf(updateCheck) != input
        || !inputVTable || *static_cast<void **const *>(*input) != inputVTable
        || !inputSystemVTable || *static_cast<void ***>(inputSystem) != inputSystemVTable)
    {
        std::cout << "[Hooks] rumble not found (other game version?): no rumble in the VR controllers\n";
        return;
    }
    g_StartCheckReturn = startCheck + kStartCheck_Return;
    g_UpdateCheckReturn = updateCheck + kUpdateCheck_Return;
    g_RumbleEffects = *reinterpret_cast<const uint8_t *const *>(effectsAddress + kEffectsAddress_Operand);
    Hook("Rumble SetRumble", inputSystemVTable[kInputSystem_SetRumble], reinterpret_cast<void *>(&hkSetRumble), reinterpret_cast<void **>(&oSetRumble));
    Hook("Rumble CInput ControllerMode", inputVTable[kInput_ControllerMode], reinterpret_cast<void *>(&hkControllerMode), reinterpret_cast<void **>(&oControllerMode));
}

namespace
{
    // The local player's active weapon if it's a portal gun, else nullptr.
    const uint8_t *PortalGun(Game *game)
    {
        static void **const portalgun = VTables::Find("client.dll", "C_WeaponPortalgun");
        auto player = reinterpret_cast<void ***>(game->GetClientEntity(game->m_EngineClient->GetLocalPlayer()));
        if (!player || !portalgun)
            return nullptr;
        auto weapon = reinterpret_cast<uint8_t *(__thiscall *)(void *)>((*player)[kPlayer_GetActiveWeapon])(player);
        return weapon && *reinterpret_cast<void ***>(weapon) == portalgun ? weapon : nullptr;
    }
}

bool VR::HasPortalGun()
{
    return PortalGun(m_Game) != nullptr;
}

// The portal gun holds an object (m_bOpenProngs).
bool VR::GunCarrying()
{
    const uint8_t *gun = PortalGun(m_Game);
    return gun && gun[kPortalgun_OpenProngs];
}

void VR::PulseButtonPress(bool rightHand)
{
    constexpr float kPulseSeconds = 0.04f, kFrequency = 160.0f, kAmplitude = 0.4f; // 0.06 and 0.6 felt too strong
    if (!m_ForceFeedback || !m_Input)
        return;
    const vr::EVRInputError error = m_Input->TriggerHapticVibrationAction(rightHand ? m_ActionVibrationRight : m_ActionVibrationLeft, 0,
                                                                         kPulseSeconds, kFrequency, kAmplitude, vr::k_ulInvalidInputValueHandle);
    static vr::EVRInputError lastError = vr::VRInputError_None;
    static LogLimit limit(5);
    if (error != lastError && limit.Take())
        std::cout << "[Rumble] button press pulse: error " << error << limit.More() << "\n";
    lastError = error;
}

// Portal gun effects in the gun hand, scaled by ForceFeedbackPortalGun, the others (damage) in
// both hands as they are. Our own: a light hum in the gun hand while it holds an object, as in
// Portal: Revolution VR (a60f209). Pulses overlap: one per frame, a bit longer than a frame.
void VR::UpdateRumble(bool menuVisible)
{
    constexpr float kPulseSeconds = 0.05f, kFrequency = 160.0f;
    constexpr float kCarryAmplitude = 0.1f; // at ForceFeedbackPortalGun 1; about the motors' minimum at 50 %
    float game;
    bool gunOnly;
    if (!m_ForceFeedback || !m_Input || !Rumble::Get(game, gunOnly))
        return;
    game = (std::min)(game, 1.0f);
    const float gunScale = std::clamp(m_ForceFeedbackPortalGun, 0.0f, 1.0f);
    float gunHand = gunOnly ? game * gunScale : game;
    const float otherHand = gunOnly ? 0.0f : game;
    const bool carrying = !menuVisible && GunCarrying();
    static bool lastCarrying = false;
    static LogLimit limit(10);
    if (carrying != lastCarrying && VerboseLog() && limit.Take())
        std::cout << "[Rumble] gun carrying: " << carrying << limit.More() << "\n";
    lastCarrying = carrying;
    if (carrying)
        gunHand = (std::max)(gunHand, kCarryAmplitude * gunScale);

    // The haptic actions are bound to the physical hands, not swapped for LeftHanded.
    const float left = m_LeftHanded ? gunHand : otherHand;
    const float right = m_LeftHanded ? otherHand : gunHand;
    const std::pair<vr::VRActionHandle_t, float> hands[] = { { m_ActionVibrationLeft, left }, { m_ActionVibrationRight, right } };
    for (const auto &[action, amplitude] : hands)
    {
        if (amplitude <= 0)
            continue;
        const vr::EVRInputError error = m_Input->TriggerHapticVibrationAction(action, 0, kPulseSeconds, kFrequency, amplitude, vr::k_ulInvalidInputValueHandle);
        static vr::EVRInputError lastError = vr::VRInputError_None;
        static LogLimit limit(5);
        if (error != lastError && limit.Take())
            std::cout << "[Rumble] TriggerHapticVibrationAction: error " << error << limit.More() << "\n";
        lastError = error;
    }
}

bool Rumble::Get(float &amplitude, bool &gunOnly)
{
    constexpr ULONGLONG kStaleMs = 100; // SetRumble comes every frame while there is a player
    const bool player = GetTickCount64() - g_SetAt < kStaleMs;
    amplitude = player ? (float)g_Amplitude : 0.0f;
    gunOnly = player && g_GunOnly;
    return player;
}
