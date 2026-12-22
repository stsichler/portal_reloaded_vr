// Hints of the game instructor: CLocatorTarget::SetBinding in client.dll asks the engine for the key
// names of a lesson's command (CEngineClient [161] Key_LookupBindingEx(binding, slot, nth, flags),
// nth = 0, 1, ... until null) and keeps them for the key icons. For those two calls the mod answers
// with the VR button instead (VR::HintButtonName); key names elsewhere (e.g. the game's key
// settings) stay. Taken over from Portal: Revolution VR (4eee33e, d2ce664).
#include "hints.h"
#include "game.h"
#include "sigscanner.h"
#include "vr.h"
#include "vtables.h"
#include "MinHook.h"
#include <Windows.h>
#include <intrin.h>
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <iterator>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace
{
    // engine.dll of Portal Reloaded (PE timestamp 2021-03-02). CEngineClient (vtable rva 0x3533cc,
    // 206 entries) [161] Key_LookupBindingEx, rva 0x7ade0: passes its 4 arguments to rva 0x1a7a50
    // (Key_CodeForBinding, then the input system's ButtonCodeToString); starts with
    // 55 8B EC 8B 45 14 8B 4D 10 8B 55 0C 50 8B 45 08 51 52 50 E8. [162] (Key_CodeForBinding)
    // starts the same, the calls below pick [161] (+0x284).
    constexpr int kEngineClient_VTableLength = 206, kEngineClient_KeyLookupBinding = 161;
    constexpr uint8_t kKeyLookupBinding_Start[] = { 0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x14, 0x8B, 0x4D, 0x10, 0x8B,
                                                    0x55, 0x0C, 0x50, 0x8B, 0x45, 0x08, 0x51, 0x52, 0x50, 0xE8 };

    // client.dll: CLocatorTarget::SetBinding(bindings), rva 0x146c40, starts with
    // 55 8B EC 81 EC 64 01 00 00 53 56 8B F1 8B 0D; splits the lesson's commands at ";" and writes
    // the key names to +0x3c (count +0x38, at most 8). Drawn by UseBindingImage, rva 0x145280
    // ("icon_key_wide" for more than 6 characters, "icon_key_generic", "#GameUI_Icons_NONE").
    // Its two calls: mov ecx, [engine]; ...; mov eax, [eax+284h]; ... call eax, first key, nth 0
    const char *const kLookupFirst = "8B 0D ? ? ? ? 8B 01 8B 80 84 02 00 00 52 33 FF 57 53 8D 95 1C FF FF FF 52 FF D0";
    constexpr int kLookupFirst_Rva = 0x146fd5, kLookupFirst_Return = 28;
    // ... and the next keys (inc edi = nth): mov edx, [edx+284h]; ...; call edx
    const char *const kLookupNext = "8B 0D ? ? ? ? 8B 11 8B 92 84 02 00 00 50 47 57 53 8D 85 1C FF FF FF 50 FF D2";
    constexpr int kLookupNext_Rva = 0x14701f, kLookupNext_Return = 27;

    using tKeyLookupBinding = const char *(__thiscall *)(void *thisptr, const char *binding, int slot, int nth, int flags);
    tKeyLookupBinding oKeyLookupBinding = nullptr;
    const uint8_t *g_LookupFirstReturn = nullptr;
    const uint8_t *g_LookupNextReturn = nullptr;

    const char *__fastcall hkKeyLookupBinding(void *thisptr, void *, const char *binding, int slot, int nth, int flags)
    {
        const void *caller = _ReturnAddress();
        if (binding && g_Game && g_Game->m_VR && (caller == g_LookupFirstReturn || caller == g_LookupNextReturn))
        {
            // One button per command: nullptr after the first ends the list.
            if (const char *button = g_Game->m_VR->HintButtonName(binding))
                return nth == 0 ? button : nullptr;
        }
        return oKeyLookupBinding(thisptr, binding, slot, nth, flags);
    }

    // The match of signature in client.dll, expected at rva; nullptr if missing or not unique.
    const uint8_t *Find(const char *signature, int rva)
    {
        const int found = SigScanner::VerifyOffset("client.dll", rva, signature);
        if (found < 0)
            return nullptr;
        return reinterpret_cast<const uint8_t *>(GetModuleHandleA("client.dll")) + (found > 0 ? found : rva);
    }

    // The commands ProcessInput sends (and walking/turning, which move without one), and the
    // aliases of Reloaded's cfg/autoexec.cfg the default keys are bound to (att3 "ent_fire @att3
    // Trigger" is what ThirdAttack sends; sp_a1_pr_map_005's hint "Fire Time Portal" uses it).
    const std::pair<const char *, vr::VRActionHandle_t VR::*> kHintCommands[] = {
        {"att1", &VR::m_ActionPrimaryAttack}, {"att2", &VR::m_ActionSecondaryAttack}, {"att3", &VR::m_ThirdAttack},
        {"using", &VR::m_ActionUse},
        {"attack", &VR::m_ActionPrimaryAttack}, {"attack2", &VR::m_ActionSecondaryAttack},
        {"jump", &VR::m_ActionJump}, {"duck", &VR::m_ActionCrouch}, {"toggle_duck", &VR::m_ActionCrouch},
        {"use", &VR::m_ActionUse}, {"quick_ping", &VR::m_ActionQuickPing}, {"remote_view", &VR::m_ActionRemoteView},
        {"reload", &VR::m_ActionReload}, {"invprev", &VR::m_ActionPrevItem}, {"invnext", &VR::m_ActionNextItem},
        {"impulse 100", &VR::m_ActionFlashlight}, {"impulse 201", &VR::m_Spray}, {"gameui_activate", &VR::m_Pause},
        {"forward", &VR::m_ActionWalk}, {"back", &VR::m_ActionWalk}, {"moveleft", &VR::m_ActionWalk},
        {"moveright", &VR::m_ActionWalk}, {"left", &VR::m_ActionTurn}, {"right", &VR::m_ActionTurn},
    };
}

void Hints::Install()
{
    const uint8_t *first = Find(kLookupFirst, kLookupFirst_Rva);
    const uint8_t *next = Find(kLookupNext, kLookupNext_Rva);
    // Both calls ask the same object: the engine client, its address after 8B 0D.
    const auto globalOf = [](const uint8_t *call) { return call ? *reinterpret_cast<void *const *const *>(call + 2) : nullptr; };
    void *const *engine = globalOf(first);
    void **engineClient = VTables::FindChecked("engine.dll", "CEngineClient", kEngineClient_VTableLength);
    auto lookup = engineClient ? static_cast<uint8_t *>(engineClient[kEngineClient_KeyLookupBinding]) : nullptr;
    // client.dll sets *engine when the game initializes it; the mod's thread can come first (seen once
    // in 8 starts under Proton). Then only the signatures and the vtable vouch for it.
    const char *missing = !first ? "first call" : !next ? "next call" : !engine || globalOf(next) != engine ? "engine pointer"
                        : !engineClient ? "CEngineClient"
                        : *engine && *static_cast<void **const *>(*engine) != engineClient ? "engine is no CEngineClient"
                        : !lookup || memcmp(lookup, kKeyLookupBinding_Start, sizeof(kKeyLookupBinding_Start)) != 0 ? "Key_LookupBindingEx"
                        : nullptr;
    if (missing)
    {
        std::cout << "[Hooks] hint key lookup not found (" << missing << "): the hints show keyboard keys\n";
        return;
    }
    g_LookupFirstReturn = first + kLookupFirst_Return;
    g_LookupNextReturn = next + kLookupNext_Return;
    const MH_STATUS created = MH_CreateHook(lookup, reinterpret_cast<void *>(&hkKeyLookupBinding), reinterpret_cast<void **>(&oKeyLookupBinding));
    const MH_STATUS status = created == MH_OK ? MH_EnableHook(lookup) : created;
    if (status != MH_OK)
        std::cout << "[Hooks] Hints Key_LookupBindingEx: MinHook error " << status << "\n";
}

const char *VR::HintButtonName(const char *binding)
{
    constexpr auto kRefresh = std::chrono::seconds(1); // the bindings or the gun hand may change

    std::string command = binding[0] == '+' || binding[0] == '-' ? binding + 1 : binding;
    std::transform(command.begin(), command.end(), command.begin(), [](unsigned char c) { return (char)std::tolower(c); });

    struct Entry
    {
        const char *name = nullptr;
        std::chrono::steady_clock::time_point at;
    };
    static std::unordered_map<std::string, Entry> cache;
    const auto now = std::chrono::steady_clock::now();
    const auto cached = cache.find(command);
    if (cached != cache.end() && now - cached->second.at < kRefresh)
        return cached->second.name;

    const auto known = std::find_if(std::begin(kHintCommands), std::end(kHintCommands), [&](const auto &c) { return command == c.first; });
    const char *name = nullptr;
    if (known != std::end(kHintCommands))
    {
        name = ActionButtonName(this->*known->second);
        // No origins while SteamVR's overlay or the menu has the input: keep the last name.
        if (!name && cached != cache.end())
            name = cached->second.name;
    }

    const bool changed = cached == cache.end() || cached->second.name != name;
    cache[command] = { name, now };
    if (changed)
        std::cout << "[Hints] " << binding << ": " << (name ? name : known != std::end(kHintCommands) ? "no VR button bound" : "no VR action, keyboard key") << "\n";
    return name;
}

const char *VR::ActionButtonName(vr::VRActionHandle_t action)
{
    static std::unordered_set<std::string> names; // the game keeps the pointers: never freed
    static vr::VRInputValueHandle_t leftHand = vr::k_ulInvalidInputValueHandle;
    if (leftHand == vr::k_ulInvalidInputValueHandle)
        m_Input->GetInputSourceHandle("/user/hand/left", &leftHand);

    // Short names for the game's key icons (up to 6 characters fit a square one), with R/L in
    // front. Not for letters on controllers whose four buttons have different ones (B is right).
    const auto describe = [&](vr::VRInputValueHandle_t origin, std::string &out)
    {
        vr::InputOriginInfo_t info = {};
        if (m_Input->GetOriginTrackedDeviceInfo(origin, &info, sizeof(info)) != vr::VRInputError_None)
            return false;
        const std::string hand = info.devicePath == leftHand ? "L " : "R ";
        std::string part = info.rchRenderModelComponentName;
        std::transform(part.begin(), part.end(), part.begin(), [](unsigned char c) { return (char)std::tolower(c); });
        // The component of the controller's model, e.g. "trigger", "thumbstick".
        static const std::pair<const char *, const char *> kParts[] = {
            {"trigger", "Trigger"}, {"grip", "Grip"}, {"stick", "Stick"}, {"pad", "Pad"}, {"menu", "Menu"}, {"system", "Menu"},
        };
        for (const auto &[contains, label] : kParts)
        {
            if (part.find(contains) != std::string::npos)
            {
                out = hand + label;
                return true;
            }
        }
        // A button with a letter: SteamVR's name has it as a word of its own ("B-Taste", "B Button").
        // Otherwise SteamVR's name (SteamVR gives no model component for the Touch controllers).
        char text[64] = {};
        if (m_Input->GetOriginLocalizedName(origin, text, sizeof(text), vr::VRInputString_InputSource) != vr::VRInputError_None || !text[0])
            return false;
        const size_t length = strlen(text);
        for (size_t i = 0; i < length; ++i)
        {
            const bool startsWord = i == 0 || !isalnum((unsigned char)text[i - 1]);
            const bool endsWord = i + 1 == length || !isalnum((unsigned char)text[i + 1]);
            if (startsWord && endsWord && strchr("ABXY", text[i]))
            {
                char type[64] = {};
                m_System->GetStringTrackedDeviceProperty(info.trackedDeviceIndex, vr::Prop_ControllerType_String, type, sizeof(type));
                const bool ownLetters = !strcmp(type, "oculus_touch") || !strcmp(type, "vive_cosmos_controller");
                out = (ownLetters ? "" : hand) + text[i];
                return true;
            }
        }
        out = hand + text; // can be long
        return true;
    };

    // The first origin of the action that has a name.
    vr::VRInputValueHandle_t origins[16] = {};
    if (m_ActiveSet < 0 || m_Input->GetActionOrigins(m_ActionSets[m_ActiveSet], action, origins, (uint32_t)std::size(origins)) != vr::VRInputError_None)
        return nullptr;
    std::string label;
    for (const vr::VRInputValueHandle_t origin : origins)
    {
        if (origin == vr::k_ulInvalidInputValueHandle)
            break;
        if (describe(origin, label))
            return names.insert(label).first->c_str();
    }
    return nullptr;
}

// One line in the log with the button of every command of the active set, for reports (most hints
// are rare). Once SteamVR names a button, at the latest after kWait: it names none for a while
// after the start or a set change. Not in the menu (no origins while it has the input).
void VR::LogHintButtons(bool menuVisible)
{
    constexpr auto kWait = std::chrono::seconds(10); // then also without names (nothing bound?)
    if (menuVisible)
        m_HintButtonsSet = -1; // wait anew afterwards
    if (m_HintButtonsLogged == m_ActiveSet || m_ActiveSet < 0 || menuVisible)
        return;
    const auto now = std::chrono::steady_clock::now();
    if (m_HintButtonsSet != m_ActiveSet)
    {
        m_HintButtonsSet = m_ActiveSet;
        m_HintButtonsSince = now;
    }
    bool any = false;
    std::string line = "[Hints] VR buttons:";
    for (const auto &[command, action] : kHintCommands)
    {
        const char *name = ActionButtonName(this->*action);
        any = any || name;
        line += std::string(" ") + command + "=" + (name ? name : "-") + ",";
    }
    if (!any && now - m_HintButtonsSince < kWait)
        return;
    line.back() = '\n';
    std::cout << line;
    m_HintButtonsLogged = m_ActiveSet;
}
