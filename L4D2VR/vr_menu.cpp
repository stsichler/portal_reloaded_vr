// The VR window of the settings. Portal Reloaded's menus are windows of BaseModUI (client.dll),
// laid out by .res files. The mod adds a button "VR" to Options and opens a window of the class
// Options with its own layout: lists of the vr_* variables (convars.cpp) whose items send
// "vr_x value" to the window (handled here). The layouts are the mod's own text, written to
// VR\menu\ and read in place of the game's file: options.res takes the game's (#base) and adds
// the button, so nothing of the game is copied.
#include "vr_menu.h"
#include "game.h"
#include "hooks.h"
#include "sigscanner.h"
#include "vr.h"
#include "vtables.h"
#include "MinHook.h"
#include <Windows.h>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace
{
    // client.dll of Portal Reloaded (PE timestamp 2021-03-02). More in dev-notes VTABLES-RELOADED.md.
    //
    // KeyValues::LoadFromFile(filesystem, name, pathID, proc), rva 0x62b5c0, opens the file with
    // filesystem [2] Open(name, "rb", pathID); called by #base/#include (ParseIncludedKeys).
    const char *const kLoadFromFile = "55 8B EC 83 EC 40 53 8B 5D 0C 56 57 8B 7D";
    constexpr int kLoadFromFile_Rva = 0x62b5c0;
    // CBaseModPanel::OpenWindow(const WINDOW_TYPE &, caller, hideCaller, KeyValues *), rva 0x2fa600;
    // a jump table per window type (type - 2) at +0xe3: jmp dword ptr [eax*4 + table].
    const char *const kOpenWindow = "55 8B EC 83 EC 10 53 56 8B F1 F3 0F 10 86";
    constexpr int kOpenWindow_Rva = 0x2fa600, kOpenWindow_JumpTable = 0xe3;
    // Each case: push size; call new; ...; push 1; push name; push esi; mov ecx, eax; call ctor.
    const uint8_t kCase_Start[] = { 0x68 }, kCase_CtorCall[] = { 0x6A, 0x01, 0x68 };
    constexpr int kCase_CtorCallAt = 0x15, kCase_Ctor = 0x1f;
    constexpr int kWindow_GameOptions = 10, kWindow_Options = 23; // GameOptions: never opened in Reloaded
    constexpr uint32_t kGameOptions_Size = 0x848, kOptions_Size = 0x838;
    // BaseModHybridButton::SetCurrentSelection(const char *text), rva 0x338250 (lists: style 2).
    const char *const kSetCurrentSelection = "55 8B EC 53 56 8B F1 8B 86 40 02 00";
    constexpr int kSetCurrentSelection_Rva = 0x338250;
    // vgui::Panel::FindChildByName(name, recurse), rva 0x63ec50, called by Audio for DrpCaptioning
    // (rva 0x310880): push ...; mov [esi+84Ch], eax; ...; push "DrpCaptioning"; mov ecx, esi; call.
    const char *const kFindChildSite = "68 ? ? ? ? 89 86 4C 08 00 00 68 ? ? ? ? 6A 00 6A 00 68 ? ? ? ? 8B CE E8";
    constexpr int kFindChildSite_Rva = 0x310880, kFindChildSite_Call = 27;
    // Options (BaseModUI, vtable rva 0x7ede74, 264 entries): [4] destructor rva 0x34b030,
    // [68] OnCommand rva 0x34b0d0 (strcmp "Controller", "Audio", "Video", "KeyboardMouse"; ignores
    // the rest), which calls CBaseModPanel::GetSingleton (rva 0x2f47c0) at +0x198 and OpenWindow at
    // +0x19f.
    // The Options constructor sets its title at +0x116: CBaseModFrame::SetDialogTitle(title, 0, 0,
    // 0, 0, 0), rva 0x2f20c0 (55 8B EC 83 EC 44 53 57 8B 7D 08 8B D9 89 5D FC, ret 18h), with
    // "#PORTAL2_MainMenu_Options".
    constexpr int kOptionsConstructor_SetTitleCall = 0x116;
    constexpr int kOptions_VTableLength = 264, kOptions_Destructor = 4, kOptions_OnCommand = 68;
    constexpr int kOnCommand_GetSingletonCall = 0x198, kOnCommand_OpenWindowCall = 0x19f;

    using tLoadFromFile = bool(__thiscall *)(void *keyValues, void *fileSystem, const char *name, const char *pathID, void *proc);
    using tGetSingleton = void *(__cdecl *)();
    using tOpenWindow = void *(__thiscall *)(void *panel, const int &type, void *caller, bool hideCaller, void *params);
    using tConstructor = void *(__thiscall *)(void *frame, void *parent, const char *name, bool flag);
    using tDestructor = void *(__thiscall *)(void *frame, unsigned flags);
    using tOnCommand = void(__thiscall *)(void *frame, const char *command);
    using tFindChildByName = void *(__thiscall *)(void *panel, const char *name, bool recurse);
    using tSetCurrentSelection = void(__thiscall *)(void *button, const char *text);
    using tSetDialogTitle = void(__thiscall *)(void *frame, const char *title, void *, void *, void *, void *, void *);

    tLoadFromFile oLoadFromFile = nullptr;
    tConstructor oGameOptionsConstructor = nullptr;
    tDestructor oOptionsDestructor = nullptr;
    tOnCommand oOptionsOnCommand = nullptr;
    tConstructor g_OptionsConstructor = nullptr;
    tGetSingleton g_GetSingleton = nullptr;
    tOpenWindow g_OpenWindow = nullptr;
    tFindChildByName g_FindChildByName = nullptr;
    tSetCurrentSelection g_SetCurrentSelection = nullptr;
    tSetDialogTitle g_SetDialogTitle = nullptr;

    std::string g_OptionsFile, g_VRFile; // absolute paths in VR\menu\ (written by Install)
    bool g_CreatingVRWindow = false; // OpenWindow builds the VR window instead of GameOptions
    void *g_VRWindow = nullptr;
    bool g_SelectionsShown = false;

    // The game's options with the button "VR" below the others. #base takes the game's file
    // (LoadFromFile reads options_reloaded.res as resource/ui/basemodui/options.res).
    const char kOptionsRes[] = R"RES(#base "options_reloaded.res"
"Resource/UI/options.res"
{
	"BtnController"
	{
		"navDown"			"BtnVR"
	}
	"BtnAudio"
	{
		"navUp"				"BtnVR"
	}
	"BtnVR"
	{
		"ControlName"		"BaseModHybridButton"
		"fieldName"			"BtnVR"
		"xpos"				"0"
		"ypos"				"125"
		"wide"				"0"
		"tall"				"20"
		"autoResize"		"0"
		"visible"			"1"
		"enabled"			"1"
		"tabPosition"		"0"
		"navUp"				"BtnController"
		"navDown"			"BtnAudio"
		"labelText"			"VR"
		"style"				"DefaultButton"
		"command"			"VR"
		"ActivationType"	"1"
	}
}
)RES";

    // Two columns of kRows rows; a frame unit (wide, tall) is about 50 units of the controls.
    // The window shows rows up to a y of about 245: 11 rows fit with 22.
    constexpr int kRows = 11, kRowHeight = 22, kColumnX = 360, kColumnWidth = 330;
    constexpr const char *kFrameWide = "14", *kFrameTall = "5";

    std::string Position(int row)
    {
        return "\t\t\"xpos\"\t\"" + std::to_string(row / kRows * kColumnX) + "\"\n\t\t\"ypos\"\t\"" + std::to_string(row % kRows * kRowHeight)
            + "\"\n\t\t\"wide\"\t\"" + std::to_string(kColumnWidth) + "\"\n\t\t\"tall\"\t\"20\"\n";
    }

    // Every option is a list (BaseModHybridButton, DialogListButton) that shows its value as text;
    // an item sends "vr_x value" to the window. The game's SliderControl didn't work here: in a
    // window of more than one, all but the first showed 1 - value (dev-notes VTABLES-RELOADED.md).
    struct Item
    {
        double value; // of the variable
        std::string text;
    };

    struct Control
    {
        const char *name; // fieldName
        const char *label;
        const char *variable;
        std::vector<Item> items;
        double (*current)(const VR &vr); // the variable's value, from the settings
    };

    std::vector<Item> OnOff() { return { { 1, "On" }, { 0, "Off" } }; }

    // from, from + step, ... to; the text is the value times scale, rounded, with the unit.
    std::vector<Item> Steps(double from, double to, double step, double scale = 1, const char *unit = "")
    {
        std::vector<Item> items;
        for (double value = from; value <= to + step / 2; value += step)
            items.push_back({ value, std::to_string((int)std::lround(value * scale)) + unit });
        return items;
    }

    // In the order of the window: two columns, top to bottom. Order, texts and ranges as Portal:
    // Revolution VR's VR tab (settings_menu.cpp, localization/english.txt), its sliders as lists.
    const std::vector<Control> &Controls()
    {
        static const std::vector<Control> controls = {
            { "DrpHands", "Portal gun hand / Walk with", "vr_hands",
              { { 0, "Right / Left stick" }, { 1, "Left / Left stick" }, { 2, "Right / Right stick" }, { 3, "Left / Right stick" } },
              [](const VR &vr) { return (double)(vr.m_LeftHanded + 2 * vr.m_WalkWithRightStick); } },
            { "DrpWalkDirection", "Walk direction", "vr_head_oriented_walking", { { 0, "Controller" }, { 1, "Head" } },
              [](const VR &vr) { return (double)vr.m_HeadOrientedWalking; } },
            { "DrpAimMode", "Aiming aid", "vr_aim_mode", { { 0, "None" }, { 1, "Aim dot" }, { 2, "Laser" } },
              [](const VR &vr) { return (double)vr.m_AimMode; } },
            { "DrpForceFeedback", "Controller vibration", "vr_force_feedback", OnOff(),
              [](const VR &vr) { return (double)vr.m_ForceFeedback; } },
            { "DrpForceFeedbackGun", "Portal gun vibration", "vr_force_feedback_portal_gun", Steps(0, 1, 0.1, 100, " %"),
              [](const VR &vr) { return (double)vr.m_ForceFeedbackPortalGun; } },
            { "DrpSnapTurning", "Turn style", "vr_snap_turning", { { 1, "Snap" }, { 0, "Smooth" } },
              [](const VR &vr) { return (double)vr.m_SnapTurning; } },
            { "DrpSnapTurnAngle", "Snap turn angle (degrees)", "vr_snap_turn_angle", { { 15, "15" }, { 30, "30" }, { 45, "45" }, { 90, "90" } },
              [](const VR &vr) { return (double)vr.m_SnapTurnAngle; } },
            { "DrpTurnSpeed", "Smooth turn speed (degrees/s)", "vr_turn_speed", Steps(50, 500, 25),
              [](const VR &vr) { return vr.m_TurnSpeed * 1000.0; } },
            { "Drp6DOF", "Head position tracking", "vr_6dof", OnOff(),
              [](const VR &vr) { return (double)vr.m_6DOF; } },

            { "DrpRoomscale", "Walking in your room", "vr_roomscale", OnOff(),
              [](const VR &vr) { return (double)vr.m_Roomscale; } },
            { "DrpSeated", "Play seated", "vr_seated_mode", OnOff(),
              [](const VR &vr) { return (double)vr.m_SeatedMode; } },
            { "DrpBodyHeight", "Your body height (cm)", "vr_body_height", Steps(140, 210, 5),
              [](const VR &vr) { return (double)vr.m_BodyHeight; } },
            { "DrpBodyCrouch", "Duck when you crouch", "vr_body_crouch", OnOff(),
              [](const VR &vr) { return (double)vr.m_BodyCrouch; } },
            { "DrpArms", "Arms and hands", "vr_arms", OnOff(),
              [](const VR &vr) { return (double)vr.m_Arms; } },
            { "DrpPortalPitchRoll", "View tilts with the exit portal", "vr_portal_pitch_roll", OnOff(),
              [](const VR &vr) { return (double)vr.m_ApplyPitchAndRollPortalRotationOffset; } },
            { "DrpUprightTime", "View upright again after (ms)", "vr_camera_upright_ms", Steps(0, 1000, 50),
              [](const VR &vr) { return vr.m_CameraUprightRecoveryTime * 1000.0; } },
            { "DrpVignetteWalking", "Vignette when walking", "vr_vignette_walking", Steps(0, 1, 0.1, 100, " %"),
              [](const VR &vr) { return (double)vr.m_VignetteWalking; } },
            { "DrpVignetteTurning", "Vignette when turning smoothly", "vr_vignette_turning", Steps(0, 1, 0.1, 100, " %"),
              [](const VR &vr) { return (double)vr.m_VignetteTurning; } },
            { "DrpVignettePortal", "Vignette after a portal", "vr_vignette_after_portal", Steps(0, 1, 0.1, 100, " %"),
              [](const VR &vr) { return (double)vr.m_VignetteAfterPortal; } },
            { "DrpVignetteClear", "Vignette clear angle (degrees)", "vr_vignette_clear_angle", Steps(0, 60, 5),
              [](const VR &vr) { return (double)vr.m_VignetteClearAngle; } },
            { "DrpHudDistance", "HUD and subtitles distance (cm)", "vr_hud_distance", Steps(30, 500, 10),
              [](const VR &vr) { return vr.m_HudDistance * 100.0; } },
        };
        return controls;
    }

    // The value as the variable takes it: no trailing zeros.
    std::string Number(double value)
    {
        char text[32];
        snprintf(text, sizeof(text), "%g", std::round(value * 1000) / 1000);
        return text;
    }

    // The control's item closest to the current value.
    const Item &Closest(const Control &control, const VR &vr)
    {
        const double value = control.current(vr);
        const Item *closest = &control.items.front();
        for (const Item &item : control.items)
            if (std::abs(item.value - value) < std::abs(closest->value - value))
                closest = &item;
        return *closest;
    }

    // The VR window, in the order the controls are reached with up and down.
    std::string VRRes()
    {
        std::string text = std::string("\"Resource/UI/VROptions.res\"\n{\n"
            "\t\"VROptions\"\n\t{\n\t\t\"ControlName\"\t\"Frame\"\n\t\t\"fieldName\"\t\"VROptions\"\n"
            "\t\t\"xpos\"\t\"0\"\n\t\t\"ypos\"\t\"0\"\n\t\t\"wide\"\t\"") + kFrameWide + "\"\n\t\t\"tall\"\t\"" + kFrameTall + "\"\n\t\t\"autoResize\"\t\"0\"\n"
            "\t\t\"visible\"\t\"1\"\n\t\t\"enabled\"\t\"1\"\n\t\t\"tabPosition\"\t\"0\"\n\t\t\"dialogstyle\"\t\"1\"\n\t\t\"title\"\t\"VR\"\n\t}\n";
        const std::vector<Control> &controls = Controls();
        const int count = (int)controls.size();
        for (int row = 0; row < count; ++row)
        {
            const Control &control = controls[row];
            text += std::string("\t\"") + control.name + "\"\n\t{\n"
                "\t\t\"ControlName\"\t\"BaseModHybridButton\"\n\t\t\"fieldName\"\t\"" + control.name + "\"\n" + Position(row) +
                "\t\t\"visible\"\t\"1\"\n\t\t\"enabled\"\t\"1\"\n\t\t\"tabPosition\"\t\"0\"\n"
                "\t\t\"navUp\"\t\"" + controls[(row + count - 1) % count].name + "\"\n"
                "\t\t\"navDown\"\t\"" + controls[(row + 1) % count].name + "\"\n"
                "\t\t\"labelText\"\t\"" + control.label + "\"\n\t\t\"style\"\t\"DialogListButton\"\n\t\t\"list\"\n\t\t{\n";
            for (const Item &item : control.items)
                text += "\t\t\t\"" + item.text + "\"\t\"" + control.variable + " " + Number(item.value) + "\"\n";
            text += "\t\t}\n\t}\n";
        }
        return text + "}\n";
    }

    // name ends with suffix, ignoring case and the kind of slashes.
    bool EndsWith(const char *name, const char *suffix)
    {
        const size_t length = strlen(name), suffixLength = strlen(suffix);
        if (length < suffixLength)
            return false;
        for (size_t i = 0; i < suffixLength; ++i)
        {
            char a = name[length - suffixLength + i], b = suffix[i];
            a = a == '\\' ? '/' : (char)tolower((unsigned char)a);
            if (a != b)
                return false;
        }
        return true;
    }

    bool __fastcall hkLoadFromFile(void *keyValues, void *, void *fileSystem, const char *name, const char *pathID, void *proc)
    {
        if (name && EndsWith(name, "basemodui/options.res"))
            return oLoadFromFile(keyValues, fileSystem, g_OptionsFile.c_str(), nullptr, proc);
        if (name && EndsWith(name, "/options_reloaded.res"))
            return oLoadFromFile(keyValues, fileSystem, "resource/ui/basemodui/options.res", "GAME", proc);
        if (name && EndsWith(name, "basemodui/vroptions.res"))
            return oLoadFromFile(keyValues, fileSystem, g_VRFile.c_str(), nullptr, proc);
        return oLoadFromFile(keyValues, fileSystem, name, pathID, proc);
    }

    // OpenWindow builds GameOptions for the VR window: the VR window instead (an Options).
    void *__fastcall hkGameOptionsConstructor(void *frame, void *, void *parent, const char *name, bool flag)
    {
        if (!g_CreatingVRWindow)
            return oGameOptionsConstructor(frame, parent, name, flag);
        g_VRWindow = frame;
        g_SelectionsShown = false;
        void *result = g_OptionsConstructor(frame, parent, "VROptions", flag);
        g_SetDialogTitle(frame, "VR", nullptr, nullptr, nullptr, nullptr, nullptr);
        return result;
    }

    void *__fastcall hkOptionsDestructor(void *frame, void *, unsigned flags)
    {
        if (frame == g_VRWindow)
            g_VRWindow = nullptr;
        return oOptionsDestructor(frame, flags);
    }

    void __fastcall hkOptionsOnCommand(void *frame, void *, const char *command)
    {
        if (command && _stricmp(command, "VR") == 0 && frame != g_VRWindow)
        {
            g_CreatingVRWindow = true;
            g_OpenWindow(g_GetSingleton(), kWindow_GameOptions, frame, true, nullptr);
            g_CreatingVRWindow = false;
            g_SelectionsShown = false;
            return;
        }
        if (command && frame == g_VRWindow && strncmp(command, "vr_", 3) == 0)
        {
            Hooks::m_Game->ClientCmd_Unrestricted(command);
            return;
        }
        oOptionsOnCommand(frame, command);
    }

    template <typename T> T CallTarget(const uint8_t *call)
    {
        return call && *call == 0xE8 ? reinterpret_cast<T>(const_cast<uint8_t *>(call + 5 + *reinterpret_cast<const int32_t *>(call + 1))) : nullptr;
    }

    const uint8_t *Find(const char *signature, int rva)
    {
        const int found = SigScanner::VerifyOffset("client.dll", rva, signature);
        if (found < 0)
            return nullptr;
        return reinterpret_cast<const uint8_t *>(GetModuleHandleA("client.dll")) + (found > 0 ? found : rva);
    }

    // The constructor called in OpenWindow's case for type, if the case allocates size bytes.
    tConstructor CaseConstructor(const uint8_t *openWindow, int type, uint32_t size)
    {
        const auto table = *reinterpret_cast<const uint8_t *const *const *>(openWindow + kOpenWindow_JumpTable + 3);
        const uint8_t *cases = table[type - 2];
        if (cases[0] != kCase_Start[0] || *reinterpret_cast<const uint32_t *>(cases + 1) != size
            || memcmp(cases + kCase_CtorCallAt, kCase_CtorCall, sizeof(kCase_CtorCall)) != 0)
            return nullptr;
        return CallTarget<tConstructor>(cases + kCase_Ctor);
    }

    bool InstallHook(const char *name, void *target, void *detour, void **original)
    {
        const MH_STATUS created = MH_CreateHook(target, detour, original);
        const MH_STATUS status = created == MH_OK ? MH_EnableHook(target) : created;
        if (status != MH_OK)
            std::cout << "[Hooks] " << name << ": MinHook error " << status << "\n";
        return status == MH_OK;
    }

    bool Write(const std::string &path, const std::string &text)
    {
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        file << text;
        return (bool)file;
    }
}

void VRMenu::Install()
{
    const uint8_t *loadFromFile = Find(kLoadFromFile, kLoadFromFile_Rva);
    const uint8_t *openWindow = Find(kOpenWindow, kOpenWindow_Rva);
    const uint8_t *setCurrentSelection = Find(kSetCurrentSelection, kSetCurrentSelection_Rva);
    const uint8_t *findChildSite = Find(kFindChildSite, kFindChildSite_Rva);
    void **options = VTables::FindChecked("client.dll", "Options@BaseModUI", kOptions_VTableLength);
    const auto onCommand = options ? static_cast<const uint8_t *>(options[kOptions_OnCommand]) : nullptr;
    const bool jumpTable = openWindow && openWindow[kOpenWindow_JumpTable] == 0xFF && openWindow[kOpenWindow_JumpTable + 1] == 0x24
        && openWindow[kOpenWindow_JumpTable + 2] == 0x85;
    tConstructor gameOptionsConstructor = jumpTable ? CaseConstructor(openWindow, kWindow_GameOptions, kGameOptions_Size) : nullptr;
    g_OptionsConstructor = jumpTable ? CaseConstructor(openWindow, kWindow_Options, kOptions_Size) : nullptr;
    g_GetSingleton = onCommand ? CallTarget<tGetSingleton>(onCommand + kOnCommand_GetSingletonCall) : nullptr;
    g_OpenWindow = onCommand ? CallTarget<tOpenWindow>(onCommand + kOnCommand_OpenWindowCall) : nullptr;
    g_FindChildByName = findChildSite ? CallTarget<tFindChildByName>(findChildSite + kFindChildSite_Call) : nullptr;
    g_SetCurrentSelection = reinterpret_cast<tSetCurrentSelection>(const_cast<uint8_t *>(setCurrentSelection));
    g_SetDialogTitle = g_OptionsConstructor ? CallTarget<tSetDialogTitle>(reinterpret_cast<const uint8_t *>(g_OptionsConstructor) + kOptionsConstructor_SetTitleCall) : nullptr;
    if (!loadFromFile || !gameOptionsConstructor || !g_OptionsConstructor || !g_SetDialogTitle || !g_GetSingleton || !g_OpenWindow
        || reinterpret_cast<const uint8_t *>(g_OpenWindow) != openWindow || !g_FindChildByName || !g_SetCurrentSelection)
    {
        std::cout << "[Hooks] menus not found (other game version?): no VR options in the settings\n";
        return;
    }

    char directory[MAX_PATH];
    GetCurrentDirectoryA(MAX_PATH, directory);
    const std::string menu = std::string(directory) + "\\VR\\menu";
    CreateDirectoryA(menu.c_str(), nullptr);
    g_OptionsFile = menu + "\\options.res";
    g_VRFile = menu + "\\vroptions.res";
    if (!Write(g_OptionsFile, kOptionsRes) || !Write(g_VRFile, VRRes()))
    {
        std::cout << "[Hooks] can't write VR\\menu\\: no VR options in the settings\n";
        return;
    }

    InstallHook("KeyValues LoadFromFile", const_cast<uint8_t *>(loadFromFile), reinterpret_cast<void *>(&hkLoadFromFile), reinterpret_cast<void **>(&oLoadFromFile));
    InstallHook("GameOptions constructor", reinterpret_cast<void *>(gameOptionsConstructor), reinterpret_cast<void *>(&hkGameOptionsConstructor),
                reinterpret_cast<void **>(&oGameOptionsConstructor));
    InstallHook("Options destructor", options[kOptions_Destructor], reinterpret_cast<void *>(&hkOptionsDestructor), reinterpret_cast<void **>(&oOptionsDestructor));
    InstallHook("Options OnCommand", options[kOptions_OnCommand], reinterpret_cast<void *>(&hkOptionsOnCommand), reinterpret_cast<void **>(&oOptionsOnCommand));
}

void VRMenu::Update(VR &vr)
{
    if (!g_VRWindow || g_SelectionsShown)
        return;
    // The controls exist once the window has read its layout (a frame or so after OpenWindow).
    for (const Control &control : Controls())
    {
        void *button = g_FindChildByName(g_VRWindow, control.name, true);
        if (!button)
            return;
        g_SetCurrentSelection(button, Closest(control, vr).text.c_str());
    }
    g_SelectionsShown = true;
}
