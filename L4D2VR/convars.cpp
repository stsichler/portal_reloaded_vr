#include "convars.h"
#include "game.h"
#include "sdk.h"
#include "vr.h"
#include "vtables.h"
#include <Windows.h>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <sstream>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

// The variables are ConVars of vstdlib.dll, the DLL with the console variable system: the mod
// fills memory of its own with that class's vtables and lets its Create set it up. Layout of
// Portal 2 (tier1 of the Alien Swarm SDK), checked against vstdlib.dll of Portal Reloaded.

namespace
{
    // ConVar (vstdlib.dll, vtable rva 0x24a94, 19 entries; IConVar at +0x18, rva 0x24a70, 8).
    // [12] InternalSetValue(const char *), rva 0x10a30: 55 8B EC 83 EC 28 56 8B F1 8B 06 8B 50 08 68
    // [18] Create, rva 0x115a0: 55 8B EC 8B 45 0C 56 8B F1 89 76 1C 85 C0 75 05 (sets m_pParent
    //      = this first; ends with ret 24h: 9 arguments, see tCreate)
    // CCvar (VEngineCvar007, vtable rva 0x2376c, 42 entries) [9] RegisterConCommand(ConCommandBase *),
    //      rva 0x64d0: 55 8B EC 53 56 8B 75 08 8B 06 8B 50 20 (returns if IsRegistered, else sets it)
    constexpr int kConVar_VTableLength = 19, kIConVar_VTableLength = 8, kCvar_VTableLength = 42;
    constexpr int kConVar_InternalSetValue = 12; // checks and clamps
    constexpr int kConVar_Create = 18;
    constexpr int kCvar_RegisterConCommand = 9;
    constexpr uint32_t kConVar_IConVar = 0x18;  // subobject with the second vtable
    constexpr size_t kConVar_Registered = 0x08; // bool
    constexpr size_t kConVar_Flags = 0x14;      // int
    constexpr size_t kConVar_Parent = 0x1c;     // ConVar *, the object itself for ours
    constexpr size_t kConVar_Float = 0x2c;      // float
    constexpr size_t kConVar_Int = 0x30;        // int
    constexpr size_t kConVar_Size = 0x100;      // 0x58 used
    constexpr int FCVAR_UNREGISTERED = 1;       // Create doesn't put it in vstdlib's own list

    typedef void(__thiscall *tCreate)(void *convar, const char *name, const char *defaultValue, int flags, const char *help,
                                      bool hasMin, float min, bool hasMax, float max, void *callback);
    typedef void(__thiscall *tInternalSetValue)(void *convar, const char *value);
    typedef void(__thiscall *tRegisterConCommand)(void *cvar, void *command);

    // Two bools of config.txt as one variable: low + 2 * high (the menu has one list for both).
    struct BoolPair
    {
        bool VR::*low; // config.txt: Setting::key
        bool VR::*high;
        const char *highKey; // in config.txt
    };

    struct Setting
    {
        const char *key; // in config.txt
        const char *name;
        const char *help;
        std::variant<bool VR::*, int VR::*, float VR::*, BoolPair> member;
        double scale = 1; // variable = member * scale: the menu's sliders only take whole numbers
        uint8_t *convar = nullptr;
        std::string defaultValue; // from config.default.txt, see DefaultValue; Create keeps the pointer
        double lastConVar = 0;
        double lastMember = 0;
        bool unwritten = false; // changed, but not in config.txt yet
        std::chrono::steady_clock::time_point changedAt;
    };

    // A slider changes a variable many times while it's dragged: written once it rests that long.
    constexpr std::chrono::seconds kWriteDelay{1};

    Setting g_Settings[] = {
        {"SnapTurning", "vr_snap_turning", "1: the view jumps by vr_snap_turn_angle. 0: it turns smoothly", &VR::m_SnapTurning},
        {"SnapTurnAngle", "vr_snap_turn_angle", "Degrees", &VR::m_SnapTurnAngle},
        {"TurnSpeed", "vr_turn_speed", "Smooth turning: degrees per second with the stick fully over", &VR::m_TurnSpeed, 1000},
        {"LeftHanded", "vr_hands", "Portal gun and walk stick. 0: gun right, walk left; 1: gun left, walk left; 2: gun right, walk right; 3: gun left, walk right",
         BoolPair{&VR::m_LeftHanded, &VR::m_WalkWithRightStick, "WalkWithRightStick"}},
        {"HeadOrientedWalking", "vr_head_oriented_walking", "1: the stick walks where your head looks, 0: where the hand points", &VR::m_HeadOrientedWalking},
        {"6DOF", "vr_6dof", "0: only the head's rotation counts, not its position", &VR::m_6DOF},
        {"SeatedMode", "vr_seated_mode", "0: your real eye height. 1: the eye height of vr_body_height", &VR::m_SeatedMode},
        {"BodyHeight", "vr_body_height", "Your body height, centimeters: the player's body is as tall; seated, the eyes are where they would be standing", &VR::m_BodyHeight},
        {"BodyCrouch", "vr_body_crouch", "1: the player ducks when you crouch (not seated)", &VR::m_BodyCrouch},
        {"Arms", "vr_arms", "1: you see your own arms and hands, and they and the portal gun press buttons", &VR::m_Arms},
        {"Roomscale", "vr_roomscale", "1: the player follows your head when you walk in your room", &VR::m_Roomscale},
        {"AimMode", "vr_aim_mode", "0: none, 1: aim dot, 2: laser", &VR::m_AimMode},
        {"ApplyPitchAndRollPortalRotationOffset", "vr_portal_pitch_roll", "1: the camera pitch and roll follow the exit portal", &VR::m_ApplyPitchAndRollPortalRotationOffset},
        {"CameraUprightRecoveryTime", "vr_camera_upright_ms", "Milliseconds until the camera is upright again after a portal, 0: at once", &VR::m_CameraUprightRecoveryTime, 1000},
        {"VignetteWalking", "vr_vignette_walking", "Darkens the edge of the view when walking with the stick. 0: off, 1: black", &VR::m_VignetteWalking},
        {"VignetteTurning", "vr_vignette_turning", "The same when turning smoothly. 0: off, 1: black", &VR::m_VignetteTurning},
        {"VignetteAfterPortal", "vr_vignette_after_portal", "The same while the camera turns upright after a portal. 0: off, 1: black", &VR::m_VignetteAfterPortal},
        {"VignetteClearAngle", "vr_vignette_clear_angle", "Degrees from the center of the view that stay clear", &VR::m_VignetteClearAngle},
        {"ForceFeedback", "vr_force_feedback", "1: the controllers vibrate with the game's rumble", &VR::m_ForceFeedback},
        {"ForceFeedbackPortalGun", "vr_force_feedback_portal_gun", "Vibration of the portal gun hand (shots, holding an object). 0: off, 1: full", &VR::m_ForceFeedbackPortalGun},
        {"HudDistance", "vr_hud_distance", "Centimeters from the eyes to the HUD and the subtitles; they always span 60 degrees", &VR::m_HudDistance, 100},
        {"RenderAhead", "vr_render_ahead", "1: renders the next frame without waiting for the newest head pose: more frames per second with portals, one frame more latency", &VR::m_RenderAhead},
    };

    bool g_Tried = false;
    tInternalSetValue g_InternalSetValue = nullptr;

    // See ConVars::ServerReadsHandPose. The engine sends a server's replicated variables to a client
    // that joins if they differ from their default, and later changes; a client without the variable
    // skips it. Joining another server sets the client's to their defaults first (engine.dll rva
    // 0x6c32f, "FCVAR_CHEAT cvars reverted to defaults"), so a "1" there is always the server's.
    constexpr int FCVAR_REPLICATED = 0x2000;
    uint8_t *g_HandPose = nullptr;

    double MemberValue(const VR &vr, const Setting &setting)
    {
        return std::visit([&vr](auto member)
            {
                if constexpr (std::is_same_v<decltype(member), BoolPair>)
                    return static_cast<double>(vr.*member.low + 2 * vr.*member.high);
                else
                    return static_cast<double>(vr.*member);
            }, setting.member);
    }

    void SetMember(VR &vr, const Setting &setting, double value)
    {
        std::visit([&vr, value](auto member)
            {
                if constexpr (std::is_same_v<decltype(member), BoolPair>)
                {
                    vr.*member.low = (static_cast<int>(value) & 1) != 0;
                    vr.*member.high = (static_cast<int>(value) & 2) != 0;
                }
                else
                {
                    using T = std::remove_reference_t<decltype(vr.*member)>;
                    if constexpr (std::is_same_v<T, bool>)
                        vr.*member = value != 0;
                    else
                        vr.*member = static_cast<T>(value);
                }
            }, setting.member);
    }

    double ConVarValue(const Setting &setting)
    {
        const uint8_t *parent = *reinterpret_cast<uint8_t *const *>(setting.convar + kConVar_Parent);
        if (std::holds_alternative<float VR::*>(setting.member))
            return *reinterpret_cast<const float *>(parent + kConVar_Float);
        return *reinterpret_cast<const int32_t *>(parent + kConVar_Int);
    }

    // As the variable takes it, or for config.txt: bools as 1/0 or true/false.
    std::string Text(const Setting &setting, double value, bool forConfig)
    {
        if (std::holds_alternative<bool VR::*>(setting.member))
            return forConfig ? (value != 0 ? "true" : "false") : (value != 0 ? "1" : "0");
        std::ostringstream text;
        if (!std::holds_alternative<float VR::*>(setting.member))
            text << static_cast<int>(value);
        else
            text << static_cast<float>(value);
        return text.str();
    }

    // The values of VR\config.default.txt, without comments.
    std::unordered_map<std::string, std::string> ReadDefaults()
    {
        std::unordered_map<std::string, std::string> values;
        std::ifstream file("VR\\config.default.txt");
        std::string line;
        while (std::getline(file, line))
        {
            const size_t equals = line.find('=');
            if (equals == std::string::npos || line[0] == '#')
                continue;
            std::string value = line.substr(equals + 1, line.find('#', equals) - equals - 1);
            value.erase(0, value.find_first_not_of(" \t"));
            value.erase(value.find_last_not_of(" \t\r") + 1);
            values.emplace(line.substr(0, equals), value);
        }
        return values;
    }

    // The variable's default (the slider's mark in the menu): the value of config.default.txt, the
    // current one if it isn't there.
    std::string DefaultValue(const VR &vr, const Setting &setting, const std::unordered_map<std::string, std::string> &defaults)
    {
        const auto number = [&defaults](const char *key, double &value)
        {
            const auto found = defaults.find(key);
            if (found == defaults.end())
                return false;
            if (found->second == "true" || found->second == "false")
            {
                value = found->second == "true";
                return true;
            }
            char *end = nullptr;
            value = strtod(found->second.c_str(), &end);
            return !found->second.empty() && *end == '\0';
        };
        double value = 0, high = 0;
        bool found = number(setting.key, value);
        if (const BoolPair *pair = std::get_if<BoolPair>(&setting.member))
        {
            found = found && number(pair->highKey, high);
            value = (value != 0) + 2 * (high != 0);
        }
        if (!found)
        {
            std::cout << "[ConVars] " << setting.key << " not in config.default.txt, its default is the current value\n";
            value = MemberValue(vr, setting);
        }
        return Text(setting, value * setting.scale, false);
    }

    // Replaces the value of the key in the text of config.txt and keeps the comment, or adds a line.
    void SetConfigValue(std::string &text, const std::string &key, const std::string &value)
    {
        const std::string prefix = key + "=";
        size_t line = 0;
        while (line < text.size() && text.compare(line, prefix.size(), prefix) != 0)
        {
            line = text.find('\n', line);
            line = line == std::string::npos ? text.size() : line + 1;
        }
        if (line < text.size())
        {
            const size_t begin = line + prefix.size();
            size_t end = text.find_first_of("#\r\n", begin);
            if (end == std::string::npos)
                end = text.size();
            while (end > begin && (text[end - 1] == ' ' || text[end - 1] == '\t'))
                --end;
            text.replace(begin, end - begin, value + (text[end] == '#' ? " " : ""));
        }
        else
        {
            const char *newline = text.find("\r\n") != std::string::npos ? "\r\n" : "\n";
            if (!text.empty() && text.back() != '\n')
                text += newline;
            text += prefix + value + newline;
        }
    }

    // All values in one write: VR reads config.txt again after each change of the file.
    void WriteConfig(const std::vector<std::pair<std::string, std::string>> &values)
    {
        std::string text;
        {
            std::ifstream file("VR\\config.txt", std::ios::binary);
            text.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
        }
        for (const auto &[key, value] : values)
            SetConfigValue(text, key, value);
        std::ofstream file("VR\\config.txt", std::ios::binary | std::ios::trunc);
        file << text;
        if (!file)
            std::cout << "[ConVars] can't write VR\\config.txt\n";
    }

    void Create(VR &vr)
    {
        void **vtable = VTables::FindChecked("vstdlib.dll", "ConVar", kConVar_VTableLength);
        void **iconvarVTable = VTables::FindChecked("vstdlib.dll", "ConVar", kIConVar_VTableLength, kConVar_IConVar);
        void **cvarVTable = VTables::FindChecked("vstdlib.dll", "CCvar", kCvar_VTableLength);
        typedef void *(__cdecl *tCreateInterface)(const char *name, int *returnCode);
        HMODULE vstdlib = GetModuleHandleA("vstdlib.dll");
        auto createInterface = vstdlib ? (tCreateInterface)GetProcAddress(vstdlib, "CreateInterface") : nullptr;
        void *cvar = createInterface ? createInterface("VEngineCvar007", nullptr) : nullptr;
        if (!vtable || !iconvarVTable || !cvarVTable || !cvar || *static_cast<void ***>(cvar) != cvarVTable)
        {
            std::cout << "[ConVars] vstdlib's ConVar or ICvar not found, no options in the menu\n";
            return;
        }
        auto create = reinterpret_cast<tCreate>(vtable[kConVar_Create]);
        auto registerConCommand = reinterpret_cast<tRegisterConCommand>(cvarVTable[kCvar_RegisterConCommand]);
        g_InternalSetValue = reinterpret_cast<tInternalSetValue>(vtable[kConVar_InternalSetValue]);

        const auto make = [&](const char *name, const char *defaultValue, int flags, const char *help)
        {
            // Never freed: the console keeps the pointer until the game ends.
            auto convar = new uint8_t[kConVar_Size]();
            *reinterpret_cast<void ***>(convar) = vtable;
            *reinterpret_cast<void ***>(convar + kConVar_IConVar) = iconvarVTable;
            create(convar, name, defaultValue, flags | FCVAR_UNREGISTERED, help, false, 0, false, 0, nullptr);
            *reinterpret_cast<int *>(convar + kConVar_Flags) &= ~FCVAR_UNREGISTERED;
            if (!convar[kConVar_Registered])
                registerConCommand(cvar, convar);
            return convar;
        };
        g_HandPose = make("vr_coop_hand_pose", "0", FCVAR_REPLICATED, "Set by the mod: the host reads where a VR player's gun hand is");

        const auto defaults = ReadDefaults();
        int registered = 0;
        for (Setting &setting : g_Settings)
        {
            setting.defaultValue = DefaultValue(vr, setting, defaults);
            uint8_t *convar = setting.convar = make(setting.name, setting.defaultValue.c_str(), 0, setting.help);
            g_InternalSetValue(convar, Text(setting, MemberValue(vr, setting) * setting.scale, false).c_str());
            setting.lastConVar = ConVarValue(setting);
            setting.lastMember = MemberValue(vr, setting);
            ++registered;
        }
        std::cout << "[ConVars] " << registered << " of " << std::size(g_Settings) << " registered\n";
    }
}

bool ConVars::ServerReadsHandPose()
{
    if (!g_HandPose)
        return false;
    const uint8_t *parent = *reinterpret_cast<uint8_t *const *>(g_HandPose + kConVar_Parent);
    return *reinterpret_cast<const int32_t *>(parent + kConVar_Int) != 0;
}

void ConVars::OfferHandPose()
{
    if (g_HandPose && !ServerReadsHandPose())
        g_InternalSetValue(g_HandPose, "1");
}

void ConVars::Sync(VR &vr)
{
    if (!g_Tried)
    {
        g_Tried = true;
        Create(vr);
    }
    // Before a game of our own, so that a partner gets it when joining. Not while connected: the
    // server may be another player's, without the mod.
    if (!vr.m_Game->m_EngineClient->IsConnected())
        OfferHandPose();

    const auto now = std::chrono::steady_clock::now();
    for (Setting &setting : g_Settings)
    {
        if (!setting.convar)
            continue;
        const double fromConVar = ConVarValue(setting);
        const double fromMember = MemberValue(vr, setting);
        if (fromConVar != setting.lastConVar)
        {
            // Changed in the menu or the console.
            SetMember(vr, setting, fromConVar / setting.scale);
            setting.lastConVar = fromConVar;
            setting.lastMember = MemberValue(vr, setting);
            setting.unwritten = true;
            setting.changedAt = now;
        }
        else if (fromMember != setting.lastMember && setting.unwritten)
        {
            // config.txt was read again (VR::WaitForConfigUpdate, e.g. after writing another
            // setting) before this change got there: the change stays.
            SetMember(vr, setting, setting.lastConVar / setting.scale);
        }
        else if (fromMember != setting.lastMember)
        {
            // Changed in config.txt.
            g_InternalSetValue(setting.convar, Text(setting, fromMember * setting.scale, false).c_str());
            setting.lastMember = fromMember;
            setting.lastConVar = ConVarValue(setting);
        }
    }

    // All changes at once, when the last one rests: each write makes VR read config.txt again.
    bool due = false, resting = true;
    for (const Setting &setting : g_Settings)
    {
        due = due || setting.unwritten;
        resting = resting && (!setting.unwritten || now - setting.changedAt >= kWriteDelay);
    }
    if (!due || !resting)
        return;
    std::vector<std::pair<std::string, std::string>> values;
    for (Setting &setting : g_Settings)
    {
        if (!setting.unwritten)
            continue;
        setting.unwritten = false;
        if (const BoolPair *pair = std::get_if<BoolPair>(&setting.member))
        {
            values.emplace_back(setting.key, vr.*pair->low ? "true" : "false");
            values.emplace_back(pair->highKey, vr.*pair->high ? "true" : "false");
        }
        else
            values.emplace_back(setting.key, Text(setting, setting.lastMember, true));
        std::cout << "[ConVars] " << setting.name << " -> config.txt\n";
    }
    WriteConfig(values);
}
