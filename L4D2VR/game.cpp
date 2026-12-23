#include "game.h"
#include <Windows.h>
#include <iostream>
#include <string>
#include "sdk.h"
#include "vr.h"
#include "hooks.h"
#include "offsets.h"
#include "sigscanner.h"

Game::Game()
{
    while (!(m_BaseClient = (uintptr_t)GetModuleHandle("client.dll")))
        Sleep(50);
    while (!(m_BaseEngine = (uintptr_t)GetModuleHandle("engine.dll")))
        Sleep(50);
    while (!(m_BaseMaterialSystem = (uintptr_t)GetModuleHandle("materialsystem.dll")))
        Sleep(50);
    while (!(m_BaseServer = (uintptr_t)GetModuleHandle("server.dll")))
        Sleep(50);
    while (!(m_BaseVgui2 = (uintptr_t)GetModuleHandle("vgui2.dll")))
        Sleep(50);

    CheckGameVersion();

    m_ClientEntityList = (IClientEntityList *)GetInterface("client.dll", "VClientEntityList003");
    m_EngineTrace = (IEngineTrace *)GetInterface("engine.dll", "EngineTraceClient004");
    m_EngineClient = (IEngineClient *)GetInterface("engine.dll", "VEngineClient015");
    m_MaterialSystem = (IMaterialSystem *)GetInterface("MaterialSystem.dll", "VMaterialSystem080");
    m_ClientViewRender = (IViewRender *)GetInterface("client.dll", "VEngineRenderView013");
    m_EngineViewRender = (IViewRender *)GetInterface("engine.dll", "VEngineRenderView013");
    m_ModelInfo = (IModelInfo *)GetInterface("engine.dll", "VModelInfoClient004");
    m_ModelRender = (IModelRender *)GetInterface("engine.dll", "VEngineModel016");
    m_VguiInput = (IInput *)GetInterface("vgui2.dll", "VGUI_InputInternal001");
    m_VguiSurface = (ISurface *)GetInterface("vguimatsurface.dll", "VGUI_Surface031");

    m_Offsets = new Offsets();

    m_ClientMode = **(IClientMode***)(m_Offsets->g_pClientMode.address);

    m_VR = new VR(this);
    m_Hooks = new Hooks(this);

    m_Initialized = true;
}

// The mod depends on fixed positions in the game's DLLs (offsets, vtable indices), checked with
// Steam build 11430826 of the game. After an update they may have moved: the build times of the
// DLLs tell.
void Game::CheckGameVersion()
{
    static const struct
    {
        const char *dll;
        DWORD built;
    } kTested[] = { // PE TimeDateStamp, Unix time: all 2021-03-02 12:19-12:23 UTC
        {"client.dll", 1614687761},  {"engine.dll", 1614687719},         {"server.dll", 1614687726},
        {"vstdlib.dll", 1614687576}, {"tier0.dll", 1614687565},          {"materialsystem.dll", 1614687584},
        {"vgui2.dll", 1614687586},   {"vguimatsurface.dll", 1614687605}, {"inputsystem.dll", 1614687675},
    };
    std::string differing;
    for (const auto &tested : kTested)
    {
        const auto base = reinterpret_cast<uintptr_t>(GetModuleHandle(tested.dll));
        if (!base)
        {
            differing += std::string(" ") + tested.dll + " not loaded;";
            continue;
        }
        const auto dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(base);
        const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS *>(base + dos->e_lfanew);
        const DWORD built = nt->FileHeader.TimeDateStamp;
        if (built != tested.built)
            differing += std::string(" ") + tested.dll + " built at " + std::to_string(built) + ", tested " + std::to_string(tested.built) + ";";
    }
    m_UntestedGameVersion = !differing.empty();
    if (m_UntestedGameVersion)
        std::cout << "[Game] WARNING: not the game version the mod was tested with (Steam build 11430826):" << differing << "\n";
    else
        std::cout << "[Game] the game version the mod was tested with (Steam build 11430826)\n";
}

void *Game::GetInterface(const char *dllname, const char *interfacename)
{
    tCreateInterface CreateInterface = (tCreateInterface)GetProcAddress(GetModuleHandle(dllname), "CreateInterface");

    int returnCode = 0;
    void *createdInterface = CreateInterface(interfacename, &returnCode);

    return createdInterface;
}

void Game::errorMsg(const char *msg)
{
    MessageBox(0, msg, "L4D2VR", MB_ICONERROR | MB_OK);
}

CBaseEntity *Game::GetClientEntity(int entityIndex)
{
    return (CBaseEntity *)(m_ClientEntityList->GetClientEntity(entityIndex));
}

char *Game::getNetworkName(uintptr_t *entity)
{
    uintptr_t *IClientNetworkableVtable = (uintptr_t *)*(entity + 0x8);
    uintptr_t *GetClientClassPtr = (uintptr_t *)*(IClientNetworkableVtable + 0x8);
    uintptr_t *ClientClassPtr = (uintptr_t *)*(GetClientClassPtr + 0x1);
    char *m_pNetworkName = (char *)*(ClientClassPtr + 0x8);
    int classID = (int)*(ClientClassPtr + 0x10);
    std::cout << "ClassID: " << classID << std::endl;
    return m_pNetworkName;
}

void Game::ClientCmd(const char *szCmdString)
{
    m_EngineClient->ClientCmd(szCmdString);
}

void Game::ClientCmd_Unrestricted(const char *szCmdString)
{
    m_EngineClient->ClientCmd_Unrestricted(szCmdString);
}


