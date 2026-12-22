// Videos in the headset. As in Portal: Revolution VR (ce96bf4, c948116).
//
// Full screen videos (logic_playmovie: finale.bik and credits.bik at the end, the coop intros) play
// in a VGUI VideoPanel in the window's part of the back buffer. The game renders no view meanwhile:
// the menu overlay shows that part (VR::SubmitVRTextures), and the window keeps it (VR::WindowView).
//
// The startup video (media/startup.bik) plays before client.dll is loaded, so before the mod's VR
// exists; dxvk has initialized OpenVR already (CreateDevice). dxvk's Present calls StartupFrame
// meanwhile: an overlay of its own shows the window's part of the back buffer where the menu will
// be, the eyes are black.
#include "video.h"
#include "vr.h"
#include "vtables.h"
#include "MinHook.h"
#include <Windows.h>
#include <d3d9_vr.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <iostream>
#include <mutex>

namespace
{
    // client.dll of Portal Reloaded (PE timestamp 2021-03-02): VideoPanel vtable rva 0x787e54, 212
    // entries. [100] Paint, rva 0x1d0a40 (55 8B EC 51 56 8B F1 E8): draws the video (rva 0x1d0370,
    // reads the Bink material at +0x190) and sets the volume of its sounds. Its other overrides use
    // "resource/UI/VideoPanel.res" and "VideoBIKMaterial%i".
    constexpr int kVideoPanel_VTableLength = 212, kVideoPanel_Paint = 100;
    constexpr ULONGLONG kVisibleMs = 250; // since the last Paint

    using tPaint = void(__thiscall *)(void *thisptr);
    tPaint oPaint = nullptr;
    std::atomic<ULONGLONG> g_Painted{0};

    void __fastcall hkPaint(void *thisptr, void *)
    {
        g_Painted = GetTickCount64();
        oPaint(thisptr);
    }

    // The startup overlay, all of it under g_StartupMutex: Present (main thread) shows it, while the
    // mod's thread makes VR::VR.
    std::mutex g_StartupMutex;
    bool g_StartupEnded = false;
    bool g_StartupPlaced = false;
    vr::VROverlayHandle_t g_StartupOverlay = vr::k_ulOverlayHandleInvalid;
    IDirect3DSurface9 *g_Black = nullptr;
    SharedTextureHolder g_BlackTexture{}, g_BackBuffer{};

    const HANDLE g_ModReady = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    bool g_WaitedForMod = false; // game's thread only

    // The menu's size and place (VR::RepositionOverlays): 1.5 m high, 3 m ahead, 0.25 m low.
    constexpr float kOverlayHeight = 1.5f, kOverlayDistance = 3.0f, kOverlayBelowHead = 0.25f;

    // Level in front of the head. False while the head's pose isn't known yet.
    bool PlaceStartupOverlay()
    {
        const vr::ETrackingUniverseOrigin origin = vr::VRCompositor()->GetTrackingSpace();
        vr::TrackedDevicePose_t pose = {};
        vr::VRSystem()->GetDeviceToAbsoluteTrackingPose(origin, 0, &pose, 1);
        if (!pose.bPoseIsValid)
            return false;
        const vr::HmdMatrix34_t &head = pose.mDeviceToAbsoluteTracking;
        const float yaw = atan2f(head.m[0][2], head.m[2][2]);
        const vr::HmdMatrix34_t transform =
        {
            cosf(yaw),  0.0f, sinf(yaw), head.m[0][3] - kOverlayDistance * sinf(yaw),
            0.0f,       1.0f, 0.0f,      head.m[1][3] - kOverlayBelowHead,
            -sinf(yaw), 0.0f, cosf(yaw), head.m[2][3] - kOverlayDistance * cosf(yaw)
        };
        vr::VROverlay()->SetOverlayTransformAbsolute(g_StartupOverlay, origin, &transform);
        return true;
    }

    // The overlay and a black surface for the eyes. False (and the startup overlay is given up)
    // if that fails.
    bool CreateStartupOverlay(IDirect3DDevice9 *device)
    {
        const vr::EVROverlayError error = vr::VROverlay()->CreateOverlay("StartupVideoOverlayKey", "Startup video", &g_StartupOverlay);
        if (error != vr::VROverlayError_None)
        {
            std::cout << "[Video] startup overlay: " << vr::VROverlay()->GetOverlayErrorNameFromEnum(error) << "\n";
            return false;
        }
        D3D9_TEXTURE_VR_DESC desc = {};
        if (FAILED(device->CreateRenderTarget(16, 16, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &g_Black, nullptr))
            || FAILED(device->ColorFill(g_Black, nullptr, D3DCOLOR_ARGB(255, 0, 0, 0)))
            || FAILED(g_D3DVR9->GetVRDesc(g_Black, &desc)))
        {
            std::cout << "[Video] startup overlay: no black surface for the eyes\n";
            return false;
        }
        memcpy(&g_BlackTexture.m_VulkanData, &desc, sizeof(vr::VRVulkanTextureData_t));
        g_BlackTexture.m_VRTexture = { &g_BlackTexture.m_VulkanData, vr::TextureType_Vulkan, vr::ColorSpace_Auto };
        std::cout << "[Video] startup overlay shown\n";
        return true;
    }

    // The window's size: the game lays out for it, in the back buffer's top left corner (which has
    // the eyes' size, dxvk-patches/0001).
    bool WindowSize(IDirect3DDevice9 *device, int &width, int &height)
    {
        IDirect3DSwapChain9 *swapChain = nullptr;
        D3DPRESENT_PARAMETERS params = {};
        if (FAILED(device->GetSwapChain(0, &swapChain)))
            return false;
        const HRESULT got = swapChain->GetPresentParameters(&params);
        swapChain->Release();
        RECT client = {};
        if (FAILED(got) || !params.hDeviceWindow || !GetClientRect(params.hDeviceWindow, &client))
            return false;
        width = client.right - client.left;
        height = client.bottom - client.top;
        return width > 0 && height > 0;
    }

    void DestroyStartupOverlay()
    {
        if (g_StartupOverlay != vr::k_ulOverlayHandleInvalid)
            vr::VROverlay()->DestroyOverlay(g_StartupOverlay);
        g_StartupOverlay = vr::k_ulOverlayHandleInvalid;
        if (g_Black)
            g_Black->Release();
        g_Black = nullptr;
    }
}

void Video::Install()
{
    void **vtable = VTables::FindChecked("client.dll", "VideoPanel", kVideoPanel_VTableLength);
    void *paint = vtable ? vtable[kVideoPanel_Paint] : nullptr;
    if (!paint || MH_CreateHook(paint, reinterpret_cast<void *>(&hkPaint), reinterpret_cast<void **>(&oPaint)) != MH_OK
        || MH_EnableHook(paint) != MH_OK)
        std::cout << "[Hooks] VideoPanel Paint not hooked: full screen videos stay invisible in the headset\n";
}

bool Video::Visible()
{
    const ULONGLONG painted = g_Painted;
    return painted && GetTickCount64() - painted < kVisibleMs;
}

static void ShowStartupFrame(IDirect3DDevice9 *device)
{
    std::lock_guard<std::mutex> lock(g_StartupMutex);
    if (g_StartupEnded || !g_D3DVR9 || !vr::VROverlay() || !vr::VRCompositor() || !vr::VRSystem())
        return;
    int width, height;
    if (!WindowSize(device, width, height))
        return;
    if (g_StartupOverlay == vr::k_ulOverlayHandleInvalid && !CreateStartupOverlay(device))
    {
        DestroyStartupOverlay();
        g_StartupEnded = true;
        return;
    }
    if (FAILED(g_D3DVR9->GetBackBufferData(&g_BackBuffer)) || !g_BackBuffer.m_VulkanData.m_nWidth || !g_BackBuffer.m_VulkanData.m_nHeight)
        return;

    // What the game has drawn: normally as large as the window, which can change its size meanwhile.
    D3DVIEWPORT9 drawn = {};
    if (SUCCEEDED(device->GetViewport(&drawn)) && !drawn.X && !drawn.Y && drawn.Width && drawn.Height
        && ((int)drawn.Width != width || (int)drawn.Height != height))
    {
        static int loggedWidth = 0, loggedHeight = 0;
        if (loggedWidth != width || loggedHeight != height)
            std::cout << "[Video] startup: window " << width << "x" << height << ", drawn " << drawn.Width << "x" << drawn.Height << "\n";
        loggedWidth = width;
        loggedHeight = height;
        width = drawn.Width;
        height = drawn.Height;
    }

    const vr::VRTextureBounds_t bounds = { 0, 0, (std::min)(1.0f, (float)width / g_BackBuffer.m_VulkanData.m_nWidth),
        (std::min)(1.0f, (float)height / g_BackBuffer.m_VulkanData.m_nHeight) };
    vr::VROverlay()->SetOverlayTextureBounds(g_StartupOverlay, &bounds);
    // As wide as the menu overlay shows the same picture, which it has stretched to the back buffer.
    const float stretch = (float)g_BackBuffer.m_VulkanData.m_nHeight / g_BackBuffer.m_VulkanData.m_nWidth;
    vr::VROverlay()->SetOverlayWidthInMeters(g_StartupOverlay, kOverlayHeight * stretch * width / height);
    if (!g_StartupPlaced)
        g_StartupPlaced = PlaceStartupOverlay();

    g_D3DVR9->LockQueue();
    vr::VRCompositor()->WaitGetPoses(nullptr, 0, nullptr, 0);
    g_D3DVR9->UnlockQueue();
    IDirect3DSurface9 *black[] = { g_Black };
    g_D3DVR9->BeginSubmit(black, 1, TRUE);
    vr::VROverlay()->SetOverlayTexture(g_StartupOverlay, &g_BackBuffer.m_VRTexture);
    vr::VRCompositor()->Submit(vr::Eye_Left, &g_BlackTexture.m_VRTexture, nullptr, vr::Submit_Default);
    vr::VRCompositor()->Submit(vr::Eye_Right, &g_BlackTexture.m_VRTexture, nullptr, vr::Submit_Default);
    g_D3DVR9->EndSubmit(black, 1, TRUE);
    vr::VROverlay()->ShowOverlay(g_StartupOverlay);
}

// The menu's first frames must not be drawn before g_Game is ready: only then dxvk stretches them to
// the whole back buffer (SetViewport), and the game's wipe from the video to the menu, which takes its
// pictures from the whole back buffer, would be small in the upper left corner. Once these DLLs are
// loaded, Game::Game needs nothing more from the game's thread.
static void WaitForMod()
{
    static bool done = false;
    if (done)
        return;
    for (const char *dll : { "client.dll", "engine.dll", "materialsystem.dll", "server.dll", "vgui2.dll" })
        if (!GetModuleHandleA(dll))
            return;
    done = true;
    const ULONGLONG start = GetTickCount64();
    g_WaitedForMod = WaitForSingleObject(g_ModReady, 5000) == WAIT_OBJECT_0;
    std::cout << "[Video] startup: mod " << (g_WaitedForMod ? "" : "not ") << "ready after " << GetTickCount64() - start << " ms\n";
}

void Video::StartupFrame(IDirect3DDevice9 *device)
{
    ShowStartupFrame(device);
    WaitForMod(); // without g_StartupMutex, VR::VR takes it
}

void Video::ModReady()
{
    SetEvent(g_ModReady);
}

bool Video::WaitedForMod()
{
    return g_WaitedForMod;
}

std::unique_lock<std::mutex> Video::LockStartup()
{
    return std::unique_lock<std::mutex>(g_StartupMutex);
}

void Video::EndStartup()
{
    std::lock_guard<std::mutex> lock(g_StartupMutex);
    if (g_StartupEnded)
        return;
    g_StartupEnded = true;
    if (g_StartupOverlay == vr::k_ulOverlayHandleInvalid)
        return;
    DestroyStartupOverlay();
    std::cout << "[Video] startup overlay removed\n";
}
