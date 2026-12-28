#include "vr.h"
#include <Windows.h>
#include "sdk.h"
#include "game.h"
#include "hooks.h"
#include "trace.h"
#include "convars.h"
#include "vr_menu.h"
#include "video.h"
#include "log.h"
#include "partner_view.h"
#include "roomscale.h"
#include <iostream>
#include <fstream>
#include <sstream>
#include <unordered_map>
#include <string>
#include <filesystem>
#include <thread>
#include <type_traits>
#include <algorithm>
#include <array>
#include <iterator>
#include <d3d9_vr.h>

VR::VR(Game *game) 
{
    m_Game = game;

    // dxvk has initialized OpenVR (D3D9InterfaceEx::CreateDevice, which ends the game if that fails).
    // Not again: the startup overlay is up meanwhile (Video::StartupFrame, in the game's thread).
    while (!g_D3DVR9) 
        Sleep(10);

    if (!vr::VRCompositor())
    {
        Game::errorMsg("Compositor initialization failed.");
        return;
    }

    m_Input = vr::VRInput();
    m_System = vr::VRSystem();

    m_System->GetRecommendedRenderTargetSize(&m_RenderWidth, &m_RenderHeight);
    char model[vr::k_unMaxPropertyStringSize] = "?";
    m_System->GetStringTrackedDeviceProperty(vr::k_unTrackedDeviceIndex_Hmd, vr::Prop_ModelNumber_String, model, sizeof(model));
    std::cout << "[OpenVR] initialized, runtime " << m_System->GetRuntimeVersion() << ", headset " << model
              << ", render target " << m_RenderWidth << "x" << m_RenderHeight << "\n";

    float l_left = 0.0f, l_right = 0.0f, l_top = 0.0f, l_bottom = 0.0f;
    m_System->GetProjectionRaw(vr::EVREye::Eye_Left, &l_left, &l_right, &l_top, &l_bottom);

    float r_left = 0.0f, r_right = 0.0f, r_top = 0.0f, r_bottom = 0.0f;
    m_System->GetProjectionRaw(vr::EVREye::Eye_Right, &r_left, &r_right, &r_top, &r_bottom);

    float tanHalfFov[2];

    tanHalfFov[0] = std::max({ -l_left, l_right, -r_left, r_right });
    tanHalfFov[1] = std::max({ -l_top, l_bottom, -r_top, r_bottom });

    m_TextureBounds[0].uMin = 0.5f + 0.5f * l_left / tanHalfFov[0];
    m_TextureBounds[0].uMax = 0.5f + 0.5f * l_right / tanHalfFov[0];
    m_TextureBounds[0].vMin = 0.5f - 0.5f * l_bottom / tanHalfFov[1];
    m_TextureBounds[0].vMax = 0.5f - 0.5f * l_top / tanHalfFov[1];

    m_TextureBounds[1].uMin = 0.5f + 0.5f * r_left / tanHalfFov[0];
    m_TextureBounds[1].uMax = 0.5f + 0.5f * r_right / tanHalfFov[0];
    m_TextureBounds[1].vMin = 0.5f - 0.5f * r_bottom / tanHalfFov[1];
    m_TextureBounds[1].vMax = 0.5f - 0.5f * r_top / tanHalfFov[1];

    m_Aspect = tanHalfFov[0] / tanHalfFov[1];
    m_Fov = 2.0f * atan(tanHalfFov[0]) * 360 / (3.14159265358979323846 * 2);

    InstallApplicationManifest("manifest.vrmanifest");
    SetActionManifest("action_manifest.json");

    CompleteConfigFile();
    std::thread configParser(&VR::WaitForConfigUpdate, this);
    configParser.detach();

    g_D3DVR9->GetBackBufferData(&m_VKBackBuffer);
    m_Overlay = vr::VROverlay();
    m_Overlay->CreateOverlay("MenuOverlayKey", "MenuOverlay", &m_MainMenuHandle);
    //m_Overlay->CreateOverlay("HUDOverlayKey", "HUDOverlay", &m_HUDHandle);
    m_Overlay->SetOverlayInputMethod(m_MainMenuHandle, vr::VROverlayInputMethod_Mouse);
   // m_Overlay->SetOverlayInputMethod(m_HUDHandle, vr::VROverlayInputMethod_Mouse);
    m_Overlay->SetOverlayFlag(m_MainMenuHandle, vr::VROverlayFlags_SendVRDiscreteScrollEvents, true);
    //m_Overlay->SetOverlayFlag(m_HUDHandle, vr::VROverlayFlags_SendVRDiscreteScrollEvents, true);

    int windowWidth, windowHeight;
    m_Game->m_MaterialSystem->GetRenderContext()->GetWindowSize(windowWidth, windowHeight);

    //const vr::HmdVector2_t mouseScaleHUD = {windowWidth, windowHeight};
    //m_Overlay->SetOverlayMouseScale(m_HUDHandle, &mouseScaleHUD);

    const vr::HmdVector2_t mouseScaleMenu = {m_RenderWidth, m_RenderHeight};
    m_Overlay->SetOverlayCurvature(m_MainMenuHandle, 0.075f);
    m_Overlay->SetOverlayMouseScale(m_MainMenuHandle, &mouseScaleMenu);
    CreateAimDot();
    CreateVignette();
    CreateHudOverlay();
    CreatePartnerOverlay();

    {
        const auto lock = Video::LockStartup();
        vr::VRCompositor()->SetTrackingSpace(m_SeatedMode
            ? vr::TrackingUniverseSeated
            : vr::TrackingUniverseStanding);

        WaitGetPoses(m_Poses);
        UpdateActions();
    }

    m_IsInitialized = true;
    m_IsVREnabled = true;
}

namespace
{
    // The action sets of action_manifest.json without base, by LeftHanded + 2 * WalkWithRightStick.
    const char *const kActionSets[VR::kSetCount] = { "gunright_walkleft", "gunleft_walkleft", "gunright_walkright", "gunleft_walkright" };
    // The actions in each of them.
    const std::pair<vr::VRActionHandle_t VR::*, const char *> kActions[] = {
        {&VR::m_ActionActivateVR, "ActivateVR"}, {&VR::m_ActionJump, "Jump"}, {&VR::m_ActionPrimaryAttack, "PrimaryAttack"},
        {&VR::m_ActionReload, "Reload"}, {&VR::m_ActionUse, "Use"}, {&VR::m_ActionWalk, "Walk"}, {&VR::m_ActionTurn, "Turn"},
        {&VR::m_ActionSecondaryAttack, "SecondaryAttack"}, {&VR::m_ActionNextItem, "NextItem"}, {&VR::m_ActionPrevItem, "PrevItem"},
        {&VR::m_ActionResetPosition, "ResetPosition"}, {&VR::m_ActionCrouch, "Crouch"}, {&VR::m_ActionFlashlight, "Flashlight"},
        {&VR::m_ActionQuickPing, "QuickPing"}, {&VR::m_ActionRemoteView, "RemoteView"}, {&VR::m_MenuSelect, "MenuSelect"},
        {&VR::m_MenuBack, "MenuBack"}, {&VR::m_MenuUp, "MenuUp"}, {&VR::m_MenuDown, "MenuDown"}, {&VR::m_MenuLeft, "MenuLeft"},
        {&VR::m_MenuRight, "MenuRight"}, {&VR::m_Spray, "Spray"}, {&VR::m_Scoreboard, "Scoreboard"}, {&VR::m_ShowHUD, "ShowHUD"},
        {&VR::m_Pause, "Pause"}, {&VR::m_ThirdAttack, "ThirdAttack"},
    };
}

int VR::SetActionManifest(const char *fileName)
{
    char currentDir[MAX_STR_LEN];
    GetCurrentDirectory(MAX_STR_LEN, currentDir);
    char path[MAX_STR_LEN];
    sprintf_s(path, MAX_STR_LEN, "%s\\VR\\SteamVRActionManifest\\%s", currentDir, fileName);

    if (m_Input->SetActionManifestPath(path) != vr::VRInputError_None) 
    {
        Game::errorMsg("SetActionManifestPath failed");
    }

    for (int set = 0; set < kSetCount; ++set)
    {
        const std::string setPath = std::string("/actions/") + kActionSets[set];
        m_Input->GetActionSetHandle(setPath.c_str(), &m_ActionSets[set]);
        m_SetActionHandles[set].clear();
        for (const auto &action : kActions)
        {
            vr::VRActionHandle_t handle = vr::k_ulInvalidActionHandle;
            m_Input->GetActionHandle((setPath + "/in/" + action.second).c_str(), &handle);
            m_SetActionHandles[set].push_back(handle);
        }
    }

    m_Input->GetActionHandle("/actions/base/out/vibration_left", &m_ActionVibrationLeft);
    m_Input->GetActionHandle("/actions/base/out/vibration_right", &m_ActionVibrationRight);
    m_Input->GetActionHandle("/actions/base/in/pose_righthand", &m_ActionPoseRaw[0]);
    m_Input->GetActionHandle("/actions/base/in/pose_lefthand", &m_ActionPoseRaw[1]);
    m_Input->GetActionHandle("/actions/base/in/PointerRight", &m_ActionPointer[0]);
    m_Input->GetActionHandle("/actions/base/in/PointerLeft", &m_ActionPointer[1]);

    m_ActiveActionSets[1] = {};
    m_Input->GetActionSetHandle("/actions/base", &m_ActiveActionSets[1].ulActionSet);
    m_ActiveSet = -1;
    UpdateActiveActionSet();

    return 0;
}

void VR::UpdateActiveActionSet()
{
    const int active = (m_LeftHanded ? 1 : 0) + (m_WalkWithRightStick ? 2 : 0);
    if (active == m_ActiveSet)
        return;
    m_ActiveSet = active;
    m_ActiveActionSets[0] = {};
    m_ActiveActionSets[0].ulActionSet = m_ActionSets[active];
    for (size_t i = 0; i < std::size(kActions); ++i)
        this->*kActions[i].first = m_SetActionHandles[active][i];
    std::cout << "[VR] action set: " << kActionSets[active] << "\n";
}

float VR::WalkYaw() const
{
    if (m_HeadOrientedWalking)
        return m_HmdAngAbs.y;
    // m_RightController is the gun hand (GetPoses swaps them for LeftHanded): the walk stick is on
    // it if exactly one of the two settings is set.
    return m_WalkWithRightStick != m_LeftHanded ? m_RightControllerAngAbs.y : m_LeftControllerAngAbs.y;
}

void VR::InstallApplicationManifest(const char *fileName)
{
    char currentDir[MAX_STR_LEN];
    GetCurrentDirectory(MAX_STR_LEN, currentDir);
    char path[MAX_STR_LEN];
    sprintf_s(path, MAX_STR_LEN, "%s\\VR\\%s", currentDir, fileName);

    vr::VRApplications()->AddApplicationManifest(path);
}

void VR::SetScreenSizeOverride(bool bState) {
    bool isOverriding = m_Game->m_VguiSurface->IsScreenSizeOverrideActive();

    if (bState && !isOverriding || !bState && isOverriding) {
        int iOldWidth, iOldHeight;
        m_Game->m_VguiSurface->GetScreenSize(iOldWidth, iOldHeight);
        m_Game->m_VguiSurface->ForceScreenSizeOverride(bState, m_RenderWidth, m_RenderHeight);
       /*int x = 0, y = 0, w = m_RenderWidth, h = m_RenderHeight;

        if (m_Game->m_ClientMode->GetViewport())
            m_Game->m_ClientMode->AdjustEngineViewport(x, y, w, h);*/

        if (bState) {
            /*IMatRenderContext* renderContext = m_Game->m_MaterialSystem->GetRenderContext();
            renderContext->Viewport(0, 0, m_RenderWidth, m_RenderHeight);
            renderContext->Release();*/
        }

        m_Game->m_VguiSurface->OnScreenSizeChanged(iOldWidth, iOldHeight);
    }
}

// Without this SteamVR keeps showing the last frame and the overlays until the process is gone,
// which takes seconds. Update does nothing afterwards (m_IsInitialized). From Portal: Revolution
// VR (ce8d8fd).
void VR::Shutdown()
{
    if (!m_IsInitialized || !m_System)
        return;
    m_IsInitialized = false;
    m_IsVREnabled = false;
    StopSubmitThread();
    vr::VR_Shutdown();
    std::cout << "[VR] game quits, VR connection ended\n";
}

// SeatedMode can change while the game runs; the position is measured anew then, once the poses
// are from the new space: WaitGetPoses still reports the old one for a while (Revolution, c8633d9).
void VR::UpdateTrackingSpace()
{
    m_TrackingSpaceSettleFrames = (std::max)(m_TrackingSpaceSettleFrames - 1, 0);

    const vr::ETrackingUniverseOrigin wanted = m_SeatedMode ? vr::TrackingUniverseSeated : vr::TrackingUniverseStanding;
    if (vr::VRCompositor()->GetTrackingSpace() == wanted)
        return;
    vr::VRCompositor()->SetTrackingSpace(wanted);
    m_InitialPosReset = false;
    m_TrackingSpaceSettleFrames = 90;
    // The menu stays where it is: it is placed in absolute space, and a jump to the head's direction
    // a second later would surprise the player (Stefan). Its first placement waits for the settle
    // frames (m_PlaceOverlays), else it goes to the head's position in the old space.
    std::cout << "[VR] tracking space: " << (m_SeatedMode ? "seated" : "standing") << "\n";
}

void VR::Update()
{
    if (!m_IsInitialized || !m_Game->m_Initialized)
        return;
    // Unless the game has waited for the mod (Video::StartupFrame), the first frame was drawn before
    // dxvk stretched the menu (SetViewport needs g_Game): it would be small in the upper left corner.
    // The startup overlay stays until the next one.
    static bool firstFrame = !Video::WaitedForMod();
    if (firstFrame)
    {
        firstFrame = false;
        m_MenuDrawnInGame = -1;
        return;
    }
    ConVars::Sync(*this);
    VRMenu::Update(*this);

    

    if (m_IsVREnabled && g_D3DVR9)
    {
        bool inGame = m_Game->m_EngineClient->IsInGame();

        //SetScreenSizeOverride(inGame);

        // Prevents crashing at menu
        if (!inGame)
        {
            IMatRenderContext *rndrContext = m_Game->m_MaterialSystem->GetRenderContext();
            rndrContext->SetRenderTarget(NULL);
            rndrContext->Release();

            m_Game->m_CachedArmsModel = false;
            m_CreatedVRTextures = false; // Have to recreate textures otherwise some workshop maps won't render
        } 
    }

    // A frame of the game: the submit thread gets the poses (frame_submit.cpp); the newest ones it
    // has for the game's logic, fresher ones before the eyes are rendered (Hooks::dRenderView).
    const bool handedOff = SubmitVRTextures();
    Video::EndStartup();
    UpdateTrackingSpace();
    if (handedOff)
        TakeNewPoses(false);
    else
        WaitGetPoses(m_Poses);
    UpdateActions();
    UpdateTracking();

    if (!m_InitialPosReset && !m_TrackingSpaceSettleFrames && m_Poses[vr::k_unTrackedDeviceIndex_Hmd].bPoseIsValid)
    {
        if (m_SeatedMode)
            ResetPosition();
        else
            m_Center.z = 0; // standing: height above the floor
        m_InitialPosReset = true;
    }
    if (m_PlaceOverlays && !m_TrackingSpaceSettleFrames && m_Poses[vr::k_unTrackedDeviceIndex_Hmd].bPoseIsValid)
    {
        RepositionOverlays();
        m_PlaceOverlays = false;
    }

    const bool menuVisible = m_Game->m_VguiSurface->IsCursorVisible();
    if (m_InitialPosReset)
        LogHintButtons(menuVisible || !m_Game->m_EngineClient->IsInGame());

    if (menuVisible) {
        ProcessMenuInput();
    } else {
        ProcessInput();
    }
    UpdateRumble(menuVisible);
}

void VR::CreateVRTextures()
{
    int windowWidth, windowHeight;

    IMatRenderContext* rndrContext = m_Game->m_MaterialSystem->GetRenderContext();
    rndrContext->GetWindowSize(windowWidth, windowHeight);
    rndrContext->Release();

    std::cout << "RenderTexture - Width: " << m_RenderWidth << ", Height: " << m_RenderHeight << "\n";

    // The submit thread may still read the eyes; their layout back before they are made again.
    FinishSubmits();

    m_Game->m_MaterialSystem->isGameRunning = false;
    m_Game->m_MaterialSystem->BeginRenderTargetAllocation();
    m_Game->m_MaterialSystem->isGameRunning = true;

    // dxvk's CreateTexture puts the new surface into m_D9...Surface (and m_VK...): taken over into
    // its place, the former one released afterwards (an eye with 8x MSAA has hundreds of MB). Not
    // made again (the material system had the name already): the former one stays.
    const auto takeOver = [](IDirect3DSurface9 *&made, SharedTextureHolder &madeHolder, IDirect3DSurface9 *&surface, SharedTextureHolder &holder)
    {
        if (!made)
            return;
        if (surface)
            surface->Release();
        surface = made;
        made = nullptr;
        holder = madeHolder;
        holder.m_VRTexture.handle = &holder.m_VulkanData;
    };

    // The HUD is laid out for the window, which can be larger than the eyes. With alpha for the
    // overlay, no depth (VGUI doesn't test it; the shared one could be smaller). See hud.cpp.
    // Below the window's part there is room for the partner's view (CopyPartnerView).
    m_HudTextureSize[0] = (std::max)({ (int)m_RenderWidth, windowWidth, PartnerView::kPicture_Width });
    m_HudTextureSize[1] = (std::max)((int)m_RenderHeight, windowHeight + PartnerView::kPicture_Height);

    // Two sets that take turns (frame_submit.cpp). The first one keeps the former names.
    for (int set = 0; set < (int)std::size(m_FrameTextures); set++)
    {
        FrameTextures &textures = m_FrameTextures[set];
        const std::string n = std::to_string(set);
        m_D9LeftEyeSurface = m_D9RightEyeSurface = m_D9HUDSurface = nullptr;

        m_CreatingTextureID = Texture_LeftEye;
        textures.left = m_Game->m_MaterialSystem->CreateNamedRenderTargetTextureEx(("leftEye" + n).c_str(), m_RenderWidth, m_RenderHeight, RT_SIZE_NO_CHANGE, m_Game->m_MaterialSystem->GetBackBufferFormat(), MATERIAL_RT_DEPTH_SEPARATE, TEXTUREFLAGS_NOMIP);
        m_CreatingTextureID = Texture_RightEye;
        textures.right = m_Game->m_MaterialSystem->CreateNamedRenderTargetTextureEx(("rightEye" + n).c_str(), m_RenderWidth, m_RenderHeight, RT_SIZE_NO_CHANGE, m_Game->m_MaterialSystem->GetBackBufferFormat(), MATERIAL_RT_DEPTH_SEPARATE, TEXTUREFLAGS_NOMIP);
        m_CreatingTextureID = Texture_HUD;
        textures.hud = m_Game->m_MaterialSystem->CreateNamedRenderTargetTextureEx(set == 0 ? "vrHUD" : ("vrHUD" + n).c_str(), m_HudTextureSize[0], m_HudTextureSize[1], RT_SIZE_NO_CHANGE, IMAGE_FORMAT_BGRA8888, MATERIAL_RT_DEPTH_NONE, TEXTUREFLAGS_NOMIP);

        takeOver(m_D9LeftEyeSurface, m_VKLeftEye, textures.d9Left, textures.vkLeft);
        takeOver(m_D9RightEyeSurface, m_VKRightEye, textures.d9Right, textures.vkRight);
        takeOver(m_D9HUDSurface, m_VKHUD, textures.d9Hud, textures.vkHud);
    }

    // One for both sets: each frame copies it into its HUD texture. dxvk leaves it alone.
    m_CreatingTextureID = Texture_None;
    m_PartnerTexture = m_Game->m_MaterialSystem->CreateNamedRenderTargetTextureEx("vrPartnerView", PartnerView::kPicture_Width, PartnerView::kPicture_Height, RT_SIZE_NO_CHANGE, m_Game->m_MaterialSystem->GetBackBufferFormat(), MATERIAL_RT_DEPTH_SEPARATE, TEXTUREFLAGS_NOMIP);

    IDirect3DSurface9 *formerBlank = m_D9BlankSurface;
    m_D9BlankSurface = nullptr;
    m_CreatingTextureID = Texture_Blank;
    m_BlankTexture = m_Game->m_MaterialSystem->CreateNamedRenderTargetTextureEx("blankTexture", 512, 512, RT_SIZE_NO_CHANGE, m_Game->m_MaterialSystem->GetBackBufferFormat(), MATERIAL_RT_DEPTH_SHARED, TEXTUREFLAGS_NOMIP);
    m_CreatingTextureID = Texture_None;
    if (!m_D9BlankSurface)
        m_D9BlankSurface = formerBlank;
    else if (formerBlank)
        formerBlank->Release();

    SelectFrameSet(m_FrameSet);

    m_Game->m_MaterialSystem->EndRenderTargetAllocation();

    m_CreatedVRTextures = true;
}

void VR::OnDeviceReset()
{
    // The game makes its render targets again, ours too but without dxvk's hook: they get made
    // anew before the next view (Hooks::dRenderView), with the new MSAA.
    m_CreatedVRTextures = false;
    if (g_D3DVR9)
        g_D3DVR9->GetBackBufferData(&m_VKBackBuffer);
}

bool VR::SubmitVRTextures()
{
    // During a full screen video the menu overlay shows it (video.cpp).
    const bool video = Video::Visible();
    static bool lastVideo = false;
    if (video != lastVideo)
    {
        std::cout << "[Video] full screen video " << (video ? "shown" : "gone") << "\n";
        lastVideo = video;
    }
    IEngineClient *engine = m_Game->m_EngineClient;
    const bool loading = engine->IsDrawingLoadingImage();
    static bool wasLoading = false;
    if (loading && !wasLoading)
        LogLimit::NewMap();
    wasLoading = loading;
    if (VerboseLog())
    {
        // What decides between the loading screen or menu (overlay) and the eyes. The eyes aren't
        // rendered every frame when the game is slower than the headset.
        const std::array<bool, 5> state = { loading, engine->IsInGame(), engine->IsConnected(), m_Game->m_VguiSurface->IsCursorVisible(), m_RenderedNewFrame };
        static std::array<bool, 5> lastState = {};
        static unsigned frames = 0;
        static LogLimit limit(20);
        if (state != lastState)
        {
            if (limit.Take())
                std::cout << "[Screen] after " << frames << " frames: loading " << state[0] << ", in game " << state[1] << ", connected " << state[2]
                          << ", cursor " << state[3] << ", eyes rendered " << state[4] << limit.More() << "\n";
            lastState = state;
            frames = 0;
        }
        ++frames;
    }
    if (!m_RenderedNewFrame || video)
    {
        m_RenderedNewFrame = false;
        // The menu at once, in this thread, after the submit thread is done.
        FinishSubmits();
        if (!m_BlankTexture)
            CreateVRTextures();

        if (!vr::VROverlay()->IsOverlayVisible(m_MainMenuHandle))
            RepositionOverlays();
        HideAimDot();
        HideVignette();
        HideHud();

        vr::VRTextureBounds_t bounds{ 0, 0, 1, 1 };
        const bool inGameNow = m_Game->m_EngineClient->IsInGame();
        const bool drawnInGame = m_MenuDrawnInGame < 0 ? inGameNow : m_MenuDrawnInGame == 1;
        if (drawnInGame != inGameNow)
        {
            static LogLimit limit(10);
            if (limit.Take())
                std::cout << "[VR] menu drawn " << (drawnInGame ? "in" : "outside") << " the game, shown as drawn" << limit.More() << "\n";
        }
        m_MenuDrawnInGame = -1;
        if (drawnInGame)
        {
            // menu only renders to the window portion of the texture. Until we figure out a proper fix,
            // as a workaround only show that portion of the texture
            int windowWidth, windowHeight;
            IMatRenderContext* rndrContext = m_Game->m_MaterialSystem->GetRenderContext();
            rndrContext->GetWindowSize(windowWidth, windowHeight);
            rndrContext->Release();

            bounds.uMax = (float)windowWidth / m_RenderWidth;
            bounds.vMax = (float)windowHeight / m_RenderHeight;
            vr::VROverlay()->SetOverlayTexelAspect(m_MainMenuHandle, bounds.vMax / bounds.uMax);
        }
        else
            vr::VROverlay()->SetOverlayTexelAspect(m_MainMenuHandle, 1.0f);

        vr::VROverlay()->SetOverlayTextureBounds(m_MainMenuHandle, &bounds);
        IDirect3DSurface9 *blank[] = {m_D9BlankSurface};
        if (g_D3DVR9)
            g_D3DVR9->BeginSubmit(blank, 1, TRUE);
        vr::VROverlay()->SetOverlayTexture(m_MainMenuHandle, &m_VKBackBuffer.m_VRTexture);
        vr::VRCompositor()->Submit(vr::Eye_Left, &m_VKBlankTexture.m_VRTexture, NULL, vr::Submit_Default);
        vr::VRCompositor()->Submit(vr::Eye_Right, &m_VKBlankTexture.m_VRTexture, NULL, vr::Submit_Default);
        if (g_D3DVR9)
            g_D3DVR9->EndSubmit(blank, 1, TRUE);
        vr::VROverlay()->ShowOverlay(m_MainMenuHandle);
        UpdateNotice(!video && !loading && m_Game->m_VguiSurface->IsCursorVisible());

        return false;
    }
    vr::VROverlay()->HideOverlay(m_MainMenuHandle);
    UpdateNotice(false);

    //vr::VROverlay()->SetOverlayTexture(m_HUDHandle, &m_VKHUD.m_VRTexture);

    if (m_Game->m_VguiSurface->IsCursorVisible())
    {
        // We're in the pause menu
        //vr::VROverlay()->ShowOverlay(m_HUDHandle);
    }

    // The eyes and the HUD overlay's texture (hud.cpp) to the submit thread (frame_submit.cpp).
    m_RenderedNewFrame = false;
    m_MenuDrawnInGame = -1;
    if (!g_D3DVR9)
        return false;
    HandOffFrame();
    return true;
}

void VR::GetPoseData(vr::TrackedDevicePose_t &poseRaw, TrackedDevicePoseData &poseOut)
{
    if (poseRaw.bPoseIsValid) 
    {
        vr::HmdMatrix34_t mat = poseRaw.mDeviceToAbsoluteTracking;
        Vector pos;
        Vector vel;
        QAngle ang;
        QAngle angvel;
        pos.x = -mat.m[2][3];
        pos.y = -mat.m[0][3];
        pos.z = mat.m[1][3];
        ang.x = asin(mat.m[1][2]) * (180.0 / 3.141592654);
        ang.y = atan2f(mat.m[0][2], mat.m[2][2]) * (180.0 / 3.141592654);
        ang.z = atan2f(-mat.m[1][0], mat.m[1][1]) * (180.0 / 3.141592654);
        vel.x = -poseRaw.vVelocity.v[2];
        vel.y = -poseRaw.vVelocity.v[0];
        vel.z = poseRaw.vVelocity.v[1];
        angvel.x = -poseRaw.vAngularVelocity.v[2] * (180.0 / 3.141592654);
        angvel.y = -poseRaw.vAngularVelocity.v[0] * (180.0 / 3.141592654);
        angvel.z = poseRaw.vAngularVelocity.v[1] * (180.0 / 3.141592654);

        poseOut.TrackedDevicePos = pos;
        poseOut.TrackedDeviceVel = vel;
        poseOut.TrackedDeviceAng = ang;
        poseOut.TrackedDeviceAngVel = angvel;
    }
}

void VR::RepositionOverlays()
{
    vr::TrackedDevicePose_t hmdPose = m_Poses[vr::k_unTrackedDeviceIndex_Hmd];
    vr::HmdMatrix34_t hmdMat = hmdPose.mDeviceToAbsoluteTracking;
    Vector hmdPosition = { hmdMat.m[0][3], hmdMat.m[1][3], hmdMat.m[2][3] };
    Vector hmdForward = { -hmdMat.m[0][2], 0, -hmdMat.m[2][2] };

    int windowWidth, windowHeight;
    m_Game->m_MaterialSystem->GetRenderContext()->GetWindowSize(windowWidth, windowHeight);

    vr::HmdMatrix34_t menuTransform = 
    {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 1.0f,
        0.0f, 0.0f, 1.0f, 1.0f
    };

    vr::ETrackingUniverseOrigin trackingOrigin = vr::VRCompositor()->GetTrackingSpace();

    // Reposition main menu overlay
    float renderWidth = m_VKBackBuffer.m_VulkanData.m_nWidth;
    float renderHeight = m_VKBackBuffer.m_VulkanData.m_nHeight;

    float widthRatio = windowWidth / renderWidth;
    float heightRatio = windowHeight / renderHeight;
    menuTransform.m[0][0] *= widthRatio;
    menuTransform.m[1][1] *= heightRatio;

    hmdForward[1] = 0;
    VectorNormalize(hmdForward);

    Vector menuDistance = hmdForward * 3;
    Vector menuNewPos = menuDistance + hmdPosition;

    menuTransform.m[0][3] = menuNewPos.x;
    menuTransform.m[1][3] = menuNewPos.y - 0.25;
    menuTransform.m[2][3] = menuNewPos.z;

    float xScale = menuTransform.m[0][0];
    float hmdRotationDegrees = atan2f(hmdMat.m[0][2], hmdMat.m[2][2]);

    menuTransform.m[0][0] *= cos(hmdRotationDegrees);
    menuTransform.m[0][2] = sin(hmdRotationDegrees);
    menuTransform.m[2][0] = -sin(hmdRotationDegrees) * xScale;
    menuTransform.m[2][2] *= cos(hmdRotationDegrees);

    vr::VROverlay()->SetOverlayTransformAbsolute(m_MainMenuHandle, trackingOrigin, &menuTransform);
    vr::VROverlay()->SetOverlayWidthInMeters(m_MainMenuHandle, 1.5 * (1.0 / heightRatio));

    // Reposition HUD overlay
    /*vr::HmdMatrix34_t hudTransform =
    {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f
    };

    Vector hudDistance = hmdForward * m_HudDistance;
    Vector hudNewPos = hudDistance + hmdPosition;

    hudTransform.m[0][3] = hudNewPos.x;
    hudTransform.m[1][3] = hudNewPos.y - 0.25;
    hudTransform.m[2][3] = hudNewPos.z;

    hudTransform.m[0][0] *= cos(hmdRotationDegrees);
    hudTransform.m[0][2] = sin(hmdRotationDegrees);
    hudTransform.m[2][0] = -sin(hmdRotationDegrees);
    hudTransform.m[2][2] *= cos(hmdRotationDegrees);

    vr::VROverlay()->SetOverlayTransformAbsolute(m_HUDHandle, trackingOrigin, &hudTransform);
    vr::VROverlay()->SetOverlayWidthInMeters(m_HUDHandle, m_HudSize);*/
}

void VR::GetPoses() 
{
    vr::TrackedDevicePose_t hmdPose = m_Poses[vr::k_unTrackedDeviceIndex_Hmd];

    vr::TrackedDeviceIndex_t leftControllerIndex = m_System->GetTrackedDeviceIndexForControllerRole(vr::TrackedControllerRole_LeftHand);
    vr::TrackedDeviceIndex_t rightControllerIndex = m_System->GetTrackedDeviceIndexForControllerRole(vr::TrackedControllerRole_RightHand);

    if (m_LeftHanded)
        std::swap(leftControllerIndex, rightControllerIndex);

    // A hand without an assigned controller (not switched on yet, lost) has the index
    // k_unTrackedDeviceIndexInvalid; its pose stays invalid and GetPoseData keeps the last one.
    auto poseOf = [this](vr::TrackedDeviceIndex_t index)
    {
        vr::TrackedDevicePose_t pose = {};
        if (index < vr::k_unMaxTrackedDeviceCount)
            pose = m_Poses[index];
        return pose;
    };
    vr::TrackedDevicePose_t leftControllerPose = poseOf(leftControllerIndex);
    vr::TrackedDevicePose_t rightControllerPose = poseOf(rightControllerIndex);

    // The hands aim along SteamVR's laser (tip pose), the same as in menus, once it's known; before,
    // the controller's own pose turned down by 30 degrees (UpdateTracking). As in Portal:
    // Revolution VR (4ce2e9b). Without tracking both the pose and what it is stay.
    const auto useTip = [this](vr::TrackedDevicePose_t &pose, vr::ETrackedControllerRole role, int hand)
    {
        if (!pose.bPoseIsValid)
            return;
        const bool known = GetTipPose(role, pose, pose.mDeviceToAbsoluteTracking);
        static LogLimit limit(10);
        if (known != m_AimFromTip[hand] && limit.Take())
            std::cout << "[VR] " << (hand == 0 ? "gun hand" : "other hand") << " aims along " << (known ? "SteamVR's laser" : "the controller - 30 deg") << limit.More() << "\n";
        m_AimFromTip[hand] = known;
    };
    useTip(rightControllerPose, m_LeftHanded ? vr::TrackedControllerRole_LeftHand : vr::TrackedControllerRole_RightHand, 0);
    useTip(leftControllerPose, m_LeftHanded ? vr::TrackedControllerRole_RightHand : vr::TrackedControllerRole_LeftHand, 1);

    GetPoseData(hmdPose, m_HmdPose);
    GetPoseData(leftControllerPose, m_LeftControllerPose);
    GetPoseData(rightControllerPose, m_RightControllerPose);
}

void VR::UpdateActions()
{
    UpdateActiveActionSet();
    m_Input->UpdateActionState(m_ActiveActionSets, sizeof(vr::VRActiveActionSet_t), (uint32_t)std::size(m_ActiveActionSets));
    LearnTipOffsets();
}

// SteamVR gives the tip pose as an action, which is off while its laser is on the menu. So it's
// kept as an offset to the controller's pose. Both from actions, for the same moment: m_Poses can
// be of another frame (frame_submit.cpp).
void VR::LearnTipOffsets()
{
    for (int hand = 0; hand < 2; ++hand)
    {
        const auto getPose = [this](vr::VRActionHandle_t action, vr::HmdMatrix34_t &pose)
        {
            vr::InputPoseActionData_t data = {};
            if (m_Input->GetPoseActionDataForNextFrame(action, vr::VRCompositor()->GetTrackingSpace(), &data, sizeof(data), vr::k_ulInvalidInputValueHandle) != vr::VRInputError_None
                || !data.bActive || !data.pose.bPoseIsValid)
                return false;
            pose = data.pose.mDeviceToAbsoluteTracking;
            return true;
        };
        vr::HmdMatrix34_t raw, tip;
        if (!getPose(m_ActionPoseRaw[hand], raw) || !getPose(m_ActionPointer[hand], tip))
            continue;
        // inverse(raw) * tip
        vr::HmdMatrix34_t offset = {};
        for (int i = 0; i < 3; ++i)
            for (int k = 0; k < 3; ++k)
            {
                for (int j = 0; j < 3; ++j)
                    offset.m[i][j] += raw.m[k][i] * tip.m[k][j];
                offset.m[i][3] += raw.m[k][i] * (tip.m[k][3] - raw.m[k][3]);
            }
        m_TipOffset[hand] = offset;
        if (!m_HaveTipOffset[hand])
            std::cout << "[VR] " << (hand == 0 ? "right" : "left") << " laser: " << asinf(std::clamp(-offset.m[1][2], -1.0f, 1.0f)) * 180 / 3.14159265f
                      << " deg up from the controller, starts at " << 100 * offset.m[0][3] << "," << 100 * offset.m[1][3] << "," << 100 * offset.m[2][3] << " cm\n";
        m_HaveTipOffset[hand] = true;
    }
}

bool VR::GetTipPose(vr::ETrackedControllerRole controllerRole, const vr::TrackedDevicePose_t &controllerPose, vr::HmdMatrix34_t &tip) const
{
    const int hand = controllerRole == vr::TrackedControllerRole_LeftHand ? 1 : 0;
    if (!m_HaveTipOffset[hand] || !controllerPose.bPoseIsValid)
        return false;
    const vr::HmdMatrix34_t pose = controllerPose.mDeviceToAbsoluteTracking, &offset = m_TipOffset[hand];
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 4; ++j)
            tip.m[i][j] = pose.m[i][0] * offset.m[0][j] + pose.m[i][1] * offset.m[1][j] + pose.m[i][2] * offset.m[2][j] + (j == 3 ? pose.m[i][3] : 0);
    return true;
}

void VR::GetViewParameters() 
{
    vr::HmdMatrix34_t eyeToHeadLeft = m_System->GetEyeToHeadTransform(vr::Eye_Left);
    vr::HmdMatrix34_t eyeToHeadRight = m_System->GetEyeToHeadTransform(vr::Eye_Right);
    m_EyeToHeadTransformPosLeft.x = eyeToHeadLeft.m[0][3];
    m_EyeToHeadTransformPosLeft.y = eyeToHeadLeft.m[1][3];
    m_EyeToHeadTransformPosLeft.z = eyeToHeadLeft.m[2][3];

    m_EyeToHeadTransformPosRight.x = eyeToHeadRight.m[0][3];
    m_EyeToHeadTransformPosRight.y = eyeToHeadRight.m[1][3];
    m_EyeToHeadTransformPosRight.z = eyeToHeadRight.m[2][3];
}

bool VR::CheckDigitalActionChanged(vr::VRActionHandle_t &actionHandle, bool &state)
{
    vr::InputDigitalActionData_t digitalActionData;
    vr::EVRInputError result = m_Input->GetDigitalActionData(actionHandle, &digitalActionData, sizeof(digitalActionData), vr::k_ulInvalidInputValueHandle);
    
    if (result == vr::VRInputError_None)
    {
        state = digitalActionData.bState;
        return digitalActionData.bChanged;
    }

    state = false;
    return false;
}

bool VR::GetAnalogActionData(vr::VRActionHandle_t &actionHandle, vr::InputAnalogActionData_t &analogDataOut)
{
    vr::EVRInputError result = m_Input->GetAnalogActionData(actionHandle, &analogDataOut, sizeof(analogDataOut), vr::k_ulInvalidInputValueHandle);

    if (result == vr::VRInputError_None)
        return true;

    return false;
}

void VR::ProcessMenuInput()
{
    //vr::VROverlayHandle_t currentOverlay = m_Game->m_EngineClient->IsInGame() ? m_HUDHandle : m_MainMenuHandle;
    vr::VROverlayHandle_t currentOverlay = m_MainMenuHandle;

    // Check if left or right hand controller is pointing at the overlay
    const bool isHoveringOverlay = CheckOverlayIntersectionForController(currentOverlay, vr::TrackedControllerRole_LeftHand) ||
                                   CheckOverlayIntersectionForController(currentOverlay, vr::TrackedControllerRole_RightHand);

    // Overlays can't process action inputs if the laser is active, so
    // only activate laser if a controller is pointing at the overlay
    if (isHoveringOverlay)
    {
        vr::VROverlay()->SetOverlayFlag(currentOverlay, vr::VROverlayFlags_MakeOverlaysInteractiveIfVisible, true);

        int windowWidth, windowHeight;
        m_Game->m_MaterialSystem->GetRenderContext()->GetWindowSize(windowWidth, windowHeight);

        vr::VREvent_t vrEvent;
        while (vr::VROverlay()->PollNextOverlayEvent(currentOverlay, &vrEvent, sizeof(vrEvent)))
        {
            INPUT input{};
            switch (vrEvent.eventType)
            {
            case vr::VREvent_MouseMove:
            {
                float laserX = vrEvent.data.mouse.x;
                float laserY = vrEvent.data.mouse.y;

                if (m_Game->m_EngineClient->IsInGame())
                {
                    laserY -= (m_RenderHeight - windowHeight);
                    laserY = windowHeight - laserY;
                }
                else // main menu (uses render sized texture)
                {
                    laserX = (laserX / m_RenderWidth) * windowWidth;
                    laserY = ((-laserY + m_RenderHeight) / m_RenderHeight) * windowHeight;
                }

                m_Game->m_VguiInput->SetCursorPos(laserX, laserY);
                break;
            }

            case vr::VREvent_MouseButtonDown:
                // Don't allow holding down the mouse down in the pause menu. The resume button can be clicked before
                // the MouseButtonUp event is polled, which causes issues with the overlay.
                if (currentOverlay == m_MainMenuHandle)
                {
                    input.type = INPUT_MOUSE;
                    input.mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
                    SendInput(1, &input, sizeof(INPUT));
                }
                break;

            case vr::VREvent_MouseButtonUp:
                /*if (currentOverlay == m_HUDHandle)
                {
                    input.type = INPUT_MOUSE;
                    input.mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
                    SendInput(1, &input, sizeof(INPUT));
                }*/
                input.type = INPUT_MOUSE;
                input.mi.dwFlags = MOUSEEVENTF_LEFTUP;
                SendInput(1, &input, sizeof(INPUT));
                break;

            case vr::VREvent_ScrollDiscrete:
                m_Game->m_VguiInput->InternalMouseWheeled((int)vrEvent.data.scroll.ydelta);
                break;
            }
        }
    }
    else
    {
        vr::VROverlay()->SetOverlayFlag(currentOverlay, vr::VROverlayFlags_MakeOverlaysInteractiveIfVisible, false);
        
        bool state;
        if (CheckDigitalActionChanged(m_MenuSelect, state) && state)
        {
            INPUT input {};
            input.type = INPUT_KEYBOARD;
            input.ki.wVk = VK_RETURN;
            SendInput(1, &input, sizeof(INPUT));
            input.ki.dwFlags = KEYEVENTF_KEYUP;
            SendInput(1, &input, sizeof(INPUT));
        }
        if ((CheckDigitalActionChanged(m_MenuBack, state) && state) || (CheckDigitalActionChanged(m_Pause, state) && state))
        {
            INPUT input {};
            input.type = INPUT_KEYBOARD;
            input.ki.wVk = VK_ESCAPE;
            SendInput(1, &input, sizeof(INPUT));
            input.ki.dwFlags = KEYEVENTF_KEYUP;
            SendInput(1, &input, sizeof(INPUT));
        }
        if (CheckDigitalActionChanged(m_MenuUp, state) && state)
        {
            INPUT input {};
            input.type = INPUT_KEYBOARD;
            input.ki.wVk = VK_UP;
            SendInput(1, &input, sizeof(INPUT));
            input.ki.dwFlags = KEYEVENTF_KEYUP;
            SendInput(1, &input, sizeof(INPUT));
        }
        if (CheckDigitalActionChanged(m_MenuDown, state) && state)
        {
            INPUT input {};
            input.type = INPUT_KEYBOARD;
            input.ki.wVk = VK_DOWN;
            SendInput(1, &input, sizeof(INPUT));
            input.ki.dwFlags = KEYEVENTF_KEYUP;
            SendInput(1, &input, sizeof(INPUT));
        }
        if (CheckDigitalActionChanged(m_MenuLeft, state) && state)
        {
            INPUT input {};
            input.type = INPUT_KEYBOARD;
            input.ki.wVk = VK_LEFT;
            SendInput(1, &input, sizeof(INPUT));
            input.ki.dwFlags = KEYEVENTF_KEYUP;
            SendInput(1, &input, sizeof(INPUT));
        }
        if (CheckDigitalActionChanged(m_MenuRight, state) && state)
        {
            INPUT input {};
            input.type = INPUT_KEYBOARD;
            input.ki.wVk = VK_RIGHT;
            SendInput(1, &input, sizeof(INPUT));
            input.ki.dwFlags = KEYEVENTF_KEYUP;
            SendInput(1, &input, sizeof(INPUT));
        }
    }
}

void VR::ProcessInput()
{
    if (!m_IsVREnabled)
        return;

    //vr::VROverlay()->SetOverlayFlag(m_HUDHandle, vr::VROverlayFlags_MakeOverlaysInteractiveIfVisible, false);

    typedef std::chrono::duration<float, std::milli> duration;
    auto currentTime = std::chrono::steady_clock::now();
    duration elapsed = currentTime - m_PrevFrameTime;
    float deltaTime = elapsed.count();
    m_PrevFrameTime = currentTime;

    vr::InputAnalogActionData_t analogActionData;

    m_SmoothTurnRate = 0;
    if (GetAnalogActionData(m_ActionTurn, analogActionData))
    {
        if (m_SnapTurning)
        {
            if (!m_PressedTurn && analogActionData.x > 0.5)
            {
                m_RotationOffset.y -= m_SnapTurnAngle;
                m_PressedTurn = true;
            }
            else if (!m_PressedTurn && analogActionData.x < -0.5)
            {
                m_RotationOffset.y += m_SnapTurnAngle;
                m_PressedTurn = true;
            }
            else if (analogActionData.x < 0.3 && analogActionData.x > -0.3)
                m_PressedTurn = false;
        }
        // Smooth turning
        else
        {
            float deadzone = 0.2;
            // smoother turning
            float xNormalized = (abs(analogActionData.x) - deadzone) / (1 - deadzone);
            if (abs(analogActionData.x) > deadzone)
                m_SmoothTurnRate = m_TurnSpeed * 1000 * xNormalized; // deltaTime is in ms
            if (analogActionData.x > deadzone)
            {
                m_RotationOffset.y -= m_TurnSpeed * deltaTime * xNormalized;
            }
            if (analogActionData.x < -deadzone)
            {
                m_RotationOffset.y += m_TurnSpeed * deltaTime * xNormalized;
            }
        }

        // Wrap from 0 to 360
        m_RotationOffset.y -= 360 * std::floor(m_RotationOffset.y / 360);
    }

    // Re-align camera upright after portalling
    if (m_RotationOffset.x != 0.f || m_RotationOffset.z != 0.f)
    {
        // Last valid yaw angle, in case we need to revert to it.
        const float lastYaw = m_RotationOffset.y;

        const QAngle targetRotation(0, lastYaw, 0);

        const auto lerp = [](float a, float b, float f) -> float {
            return a * (1.0 - f) + (b * f);
        };

        // After the recovery time 1% of the tilt is left, whatever the frame rate.
        const float share = m_CameraUprightRecoveryTime > 0 ? 1.0f - std::pow(0.01f, deltaTime / 1000 / m_CameraUprightRecoveryTime) : 1.0f;

        float lerpedPitch = lerp(m_RotationOffset.x, targetRotation.x, share);
        float lerpedYaw = lerp(m_RotationOffset.y, targetRotation.y, share);
        float lerpedRoll = lerp(m_RotationOffset.z, targetRotation.z, share);

        m_RotationOffset = QAngle(lerpedPitch, lerpedYaw, lerpedRoll);

        if (abs(m_RotationOffset.x) < 0.0001)
            m_RotationOffset.x = 0;
        if (abs(m_RotationOffset.z) < 0.0001)
            m_RotationOffset.z = 0;

        // Just in case any calculation went awry, revert to an upright vector:
        if (std::isnan(m_RotationOffset.x) || std::isnan(m_RotationOffset.y) || std::isnan(m_RotationOffset.z))
        {
            m_RotationOffset = QAngle(0.f, lastYaw, 0.f);
        }
    }

    bool state;
    if (CheckDigitalActionChanged(m_ActionPrimaryAttack, state))
    {
        m_Game->ClientCmd_Unrestricted(state ? "+attack" : "-attack");
    }

    if (CheckDigitalActionChanged(m_ActionSecondaryAttack, state))
    {
        m_Game->ClientCmd_Unrestricted(state ? "+attack2" : "-attack2");
    }

    if (CheckDigitalActionChanged(m_ThirdAttack, state) && state)
    {
        m_Game->ClientCmd_Unrestricted("ent_fire @att3 trigger");
    }

    if (CheckDigitalActionChanged(m_ActionJump, state))
    {
        m_Game->ClientCmd_Unrestricted(state ? "+jump" : "-jump");
    }

    // The Crouch button and crouching for real: either one ducks.
    if (CheckDigitalActionChanged(m_ActionCrouch, state))
        m_CrouchButton = state;
    UpdateBodyCrouch();
    if ((m_CrouchButton || m_CrouchedByBody) != m_DuckSent)
    {
        m_DuckSent = !m_DuckSent;
        m_Game->ClientCmd_Unrestricted(m_DuckSent ? "+duck" : "-duck");
    }

    if (CheckDigitalActionChanged(m_ActionUse, state))
    {
        m_Game->ClientCmd_Unrestricted(state ? "+use" : "-use");
    }

    if (CheckDigitalActionChanged(m_ActionQuickPing, state))
    {
        m_Game->ClientCmd_Unrestricted(state ? "+quick_ping" : "-quick_ping");
    }

    if (CheckDigitalActionChanged(m_ActionRemoteView, state))
    {
        m_Game->ClientCmd_Unrestricted(state ? "+remote_view" : "-remote_view");
    }

    if (CheckDigitalActionChanged(m_ActionReload, state))
    {
        m_Game->ClientCmd_Unrestricted(state ? "+reload" : "-reload");
    }

    if (CheckDigitalActionChanged(m_ActionPrevItem, state) && state)
    {
        m_Game->ClientCmd_Unrestricted("invprev");
    }
    else if (CheckDigitalActionChanged(m_ActionNextItem, state) && state)
    {
        m_Game->ClientCmd_Unrestricted("invnext");
    }

    if (CheckDigitalActionChanged(m_ActionResetPosition, state) && state)
    {
        ResetPosition();
    }

    if (CheckDigitalActionChanged(m_ActionFlashlight, state) && state)
    {
        m_Game->ClientCmd_Unrestricted("impulse 100");
    }

    if (CheckDigitalActionChanged(m_Spray, state) && state)
    {
        m_Game->ClientCmd_Unrestricted("impulse 201");
    }
    
    /*bool isControllerVertical = m_RightControllerAngAbs.x > 60 || m_RightControllerAngAbs.x < -45;
    if ((PressedDigitalAction(m_ShowHUD) || PressedDigitalAction(m_Scoreboard) || isControllerVertical || m_HudAlwaysVisible)
        && m_RenderedHud)
    {
        if (!vr::VROverlay()->IsOverlayVisible(m_HUDHandle) || m_HudAlwaysVisible)
            RepositionOverlays();

        if (PressedDigitalAction(m_Scoreboard))
            m_Game->ClientCmd_Unrestricted("+showscores");
        else
            m_Game->ClientCmd_Unrestricted("-showscores");

        vr::VROverlay()->ShowOverlay(m_HUDHandle);
    }
    else
    {
        vr::VROverlay()->HideOverlay(m_HUDHandle);
    }*/

    m_RenderedHud = false;

    if (CheckDigitalActionChanged(m_Pause, state) && state)
    {
        m_Game->ClientCmd_Unrestricted("gameui_activate");
        RepositionOverlays();
    }
}

// BodyCrouch, not seated: the player ducks while the player's eyes are lower than CrouchEyeHeight
// of their standing height, and stands up a bit above it. Only on the ground: in the air the game
// ducks without lowering the eyes, which would make m_EyeLift lift them. As in Portal: Revolution VR
// (e100ca8).
void VR::UpdateBodyCrouch()
{
    constexpr float kStandUpAbove = 0.05f; // share of the standing eye height above CrouchEyeHeight
    const float standing = (m_BodyHeight - kEyeBelowCrown) / 100; // meters
    const float eyes = m_HmdPose.TrackedDevicePos.z;
    bool crouched = m_CrouchedByBody; // stays without tracking
    if (m_SeatedMode || !m_BodyCrouch)
        crouched = false;
    else if (!m_Poses[vr::k_unTrackedDeviceIndex_Hmd].bPoseIsValid)
        ;
    else if (eyes < standing * m_CrouchEyeHeight)
        crouched = true;
    else if (eyes > standing * (m_CrouchEyeHeight + kStandUpAbove))
        crouched = false;

    if (crouched == m_CrouchedByBody || !Roomscale::OnGround())
        return;
    m_CrouchedByBody = crouched;
    static LogLimit limit(10);
    if (limit.Take())
        std::cout << "[VR] body crouch: " << (crouched ? "ducks" : "stands up") << ", eyes at " << eyes << " m of " << standing << limit.More() << "\n";
}

VMatrix VR::VMatrixFromHmdMatrix(const vr::HmdMatrix34_t &hmdMat)
{
    // VMatrix has a different implicit coordinate system than HmdMatrix34_t, but this function does not convert between them
    VMatrix vMat(
        hmdMat.m[0][0], hmdMat.m[1][0], hmdMat.m[2][0], 0.0f,
        hmdMat.m[0][1], hmdMat.m[1][1], hmdMat.m[2][1], 0.0f,
        hmdMat.m[0][2], hmdMat.m[1][2], hmdMat.m[2][2], 0.0f,
        hmdMat.m[0][3], hmdMat.m[1][3], hmdMat.m[2][3], 1.0f
    );

    return vMat;
}

vr::HmdMatrix34_t VR::GetControllerTipMatrix(vr::ETrackedControllerRole controllerRole)
{
    vr::VRInputValueHandle_t inputValue = vr::k_ulInvalidInputValueHandle;

    if (controllerRole == vr::TrackedControllerRole_RightHand)
    {
        m_Input->GetInputSourceHandle("/user/hand/right", &inputValue);
    }
    else if (controllerRole == vr::TrackedControllerRole_LeftHand)
    {
        m_Input->GetInputSourceHandle("/user/hand/left", &inputValue);
    }

    if (inputValue != vr::k_ulInvalidInputValueHandle)
    {
        char buffer[vr::k_unMaxPropertyStringSize];

        m_System->GetStringTrackedDeviceProperty(vr::VRSystem()->GetTrackedDeviceIndexForControllerRole(controllerRole), vr::Prop_RenderModelName_String, 
                                                 buffer, vr::k_unMaxPropertyStringSize);

        vr::RenderModel_ControllerMode_State_t controllerState = {0};
        vr::RenderModel_ComponentState_t componentState = {0};

        if (vr::VRRenderModels()->GetComponentStateForDevicePath(buffer, vr::k_pch_Controller_Component_Tip, inputValue, &controllerState, &componentState))
        {
            return componentState.mTrackingToComponentLocal;
        }
    }

    // Not a hand controller role or tip lookup failed, return identity
    const vr::HmdMatrix34_t identity = 
    {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f
    };

    return identity;
}

bool VR::CheckOverlayIntersectionForController(vr::VROverlayHandle_t overlayHandle, vr::ETrackedControllerRole controllerRole)
{
    vr::TrackedDeviceIndex_t deviceIndex = m_System->GetTrackedDeviceIndexForControllerRole(controllerRole);

    if (deviceIndex == vr::k_unTrackedDeviceIndexInvalid)
        return false;

    vr::TrackedDevicePose_t &controllerPose = m_Poses[deviceIndex];

    if (!controllerPose.bPoseIsValid)
        return false;

    VMatrix controllerVMatrix = VMatrixFromHmdMatrix(controllerPose.mDeviceToAbsoluteTracking);
    VMatrix tipVMatrix        = VMatrixFromHmdMatrix(GetControllerTipMatrix(controllerRole));
    tipVMatrix.MatrixMul(controllerVMatrix, controllerVMatrix);

    vr::VROverlayIntersectionParams_t  params  = {0};
    vr::VROverlayIntersectionResults_t results = {0};

    params.eOrigin    = vr::VRCompositor()->GetTrackingSpace();
    params.vSource    = { controllerVMatrix.m[3][0],  controllerVMatrix.m[3][1],  controllerVMatrix.m[3][2]};
    params.vDirection = {-controllerVMatrix.m[2][0], -controllerVMatrix.m[2][1], -controllerVMatrix.m[2][2]};

    // The laser SteamVR shows; some render models have no tip (GetControllerTipMatrix).
    vr::HmdMatrix34_t tip;
    if (GetTipPose(controllerRole, controllerPose, tip))
    {
        params.vSource    = { tip.m[0][3], tip.m[1][3], tip.m[2][3] };
        params.vDirection = { -tip.m[0][2], -tip.m[1][2], -tip.m[2][2] };
    }

    return m_Overlay->ComputeOverlayIntersection(overlayHandle, &params, &results);
}

QAngle VR::GetRightControllerAbsAngle()
{
    return m_RightControllerAngAbs;
}

QAngle& VR::GetRightControllerAbsAngleConst()
{
    return m_RightControllerAngAbs;
}

Vector VR::GetRightControllerAbsPos(Vector eyePosition)
{
    Vector offset = eyePosition;

    if (offset.x == 0 && offset.y == 0 && offset.z == 0) {
        /*int playerIndex = m_Game->m_EngineClient->GetLocalPlayer();
        C_BasePlayer* localPlayer = (C_BasePlayer*)m_Game->GetClientEntity(playerIndex);
        if (!localPlayer)
            return {0, 0, 0};

        offset = localPlayer->EyePosition();*/

        offset = m_SetupOrigin;
    }

    Vector position = offset + m_RightControllerPosRel;

    if (m_6DOF)
        position += m_HmdPosRelative;

    return position;
}

Vector VR::GetLeftControllerAbsPos(Vector eyePosition)
{
    Vector position = eyePosition + m_LeftControllerPosRel;

    if (m_6DOF)
        position += m_HmdPosRelative;

    return position;
}

Vector VR::HandGrip(bool rightHand) const
{
    // Meters; tuned in the headset for Portal: Revolution VR (Quest 2 controllers), the left hand
    // is the mirror image of the right one. The same place from the tip pose and, while that isn't
    // known, from the controller's own pose turned down by 30 degrees.
    const Vector grip = m_AimFromTip[rightHand == m_LeftHanded ? 1 : 0] ? Vector(-0.1346f, 0.0338f, -0.0403f) : Vector(-0.1475f, 0.0171f, -0.0568f);
    return Vector(grip.x, rightHand ? grip.y : -grip.y, grip.z) * m_VRScale;
}

Vector VR::GetRecommendedViewmodelAbsPos(Vector eyePosition)
{
    Vector viewmodelPos = GetRightControllerAbsPos(eyePosition);
    viewmodelPos -= m_ViewmodelForward * m_ViewmodelPosOffset.x;
    viewmodelPos -= m_ViewmodelRight * m_ViewmodelPosOffset.y;
    viewmodelPos -= m_ViewmodelUp * m_ViewmodelPosOffset.z;

    return viewmodelPos;
}

// Where the aim trace and the shot start: on the line through the gun's muzzle along the
// controller, level with the controller (the muzzle itself may already be in a wall). From the
// controller, the laser ran from the muzzle at a slant to a point about 1.4 units off its barrel.
Vector VR::GetAimStart(Vector eyePosition)
{
    const Vector controller = GetRightControllerAbsPos(eyePosition);
    const Vector muzzle = GetMuzzle(eyePosition);
    const Vector toMuzzle = muzzle - controller;
    return muzzle - m_RightControllerForward * DotProduct(toMuzzle, m_RightControllerForward);
}

Vector VR::GetMuzzle(Vector eyePosition)
{
    // Attachment "muzzle" of v_portalgun.mdl, held as in gun_hold.cpp,
    // model coordinates (x forward, y left, z up). It's on the barrel's axis (within 0.1 units), but
    // doesn't point along it (UpdateTracking). Measured with dev-notes/portal_reloaded_vr/tools
    // (gun_axis.py, barrel_axis.py).
    const Vector muzzleInModel = { 25.19f, -0.14f, 2.24f };

    return GetRecommendedViewmodelAbsPos(eyePosition) + m_ViewmodelForward * muzzleInModel.x -
           m_ViewmodelRight * muzzleInModel.y + m_ViewmodelUp * muzzleInModel.z;
}

QAngle VR::GetRecommendedViewmodelAbsAngle()
{
    QAngle result{};

    QAngle::VectorAngles(m_ViewmodelForward, m_ViewmodelUp, result);

    return result;
}

void VR::UpdateHMDAngles() {
    QAngle hmdAngLocal = m_HmdPose.TrackedDeviceAng;

    //hmdAngLocal += m_RotationOffset;
    hmdAngLocal.x += m_RotationOffset.x;
    hmdAngLocal.y += m_RotationOffset.y;
    hmdAngLocal.z += m_RotationOffset.z;

    //hmdAngLocal.Normalize();

    QAngle::AngleVectors(hmdAngLocal, &m_HmdForward, &m_HmdRight, &m_HmdUp);

    //hmdAngLocal.x = (hmdAngLocal.x > 180 ? 180)
    hmdAngLocal.Normalize();

    m_HmdAngAbs = hmdAngLocal;
}

void VR::ResetPosition()
{
    m_Center = m_HmdPose.TrackedDevicePos;
    if (!m_SeatedMode)
        m_Center.z = 0;
}

void VR::UpdateTracking()
{
    GetPoses();

    int playerIndex = m_Game->m_EngineClient->GetLocalPlayer();
    C_BasePlayer* localPlayer = (C_BasePlayer*)m_Game->GetClientEntity(playerIndex);
    if (!localPlayer)
        return;

    // HMD tracking
    Vector hmdPosLocal = m_HmdPose.TrackedDevicePos;
    Vector hmdPosCentered = hmdPosLocal - m_Center;

    m_HmdPosRelativeRaw = hmdPosCentered;

    //std::cout << "HMD - X: " << hmdWorldPos.x << ", Y: " << hmdWorldPos.y << ", Z: " << hmdWorldPos.z << "\n";

    Vector hmdPosCorrected = hmdPosCentered;
    VectorPivotXY(hmdPosCorrected, { 0, 0, 0 }, m_RotationOffset.y);
    
    UpdateHMDAngles();

    m_HmdPosRelative = hmdPosCorrected * m_VRScale;
    // 64 is the game's eye height above the player's feet. Standing, the HMD's height above the
    // floor counts; seated, its height above the reset position plus the eyes of the body height.
    if (!m_SeatedMode)
        m_HmdPosRelative.z -= 64;
    else
        m_HmdPosRelative.z += (m_BodyHeight - kEyeBelowCrown) / 100 * m_VRScale - 64;
    m_HmdPosRelative.z += m_EyeLift;

    // Roomscale setup
    /*Vector cameraMovingDirection = m_Center - m_SetupOriginPrev;
    Vector cameraToPlayer = m_HmdPosAbsPrev - m_SetupOriginPrev;
    cameraMovingDirection.z = 0;
    cameraToPlayer.z = 0;
    float cameraFollowing = DotProduct(cameraMovingDirection, cameraToPlayer);
    float cameraDistance = VectorLength(cameraToPlayer);

    if (localPlayer->m_hGroundEntity != -1 && localPlayer->m_vecVelocity.IsZero())
        m_RoomscaleActive = true;

    // TODO: Get roomscale to work while using thumbstick
    if ((cameraFollowing < 0 && cameraDistance > 1) || (m_PushingThumbstick))
        m_RoomscaleActive = false;*/

    // Check if camera is clipping inside wall
    /*CGameTrace trace;
    Ray_t ray;
    CTraceFilterSkipNPCsAndPlayers tracefilter((IHandleEntity*)localPlayer, 0);

    Vector extendedHmdPos = m_HmdPosAbs - m_SetupOrigin;
    VectorNormalize(extendedHmdPos);
    extendedHmdPos = m_HmdPosAbs + (extendedHmdPos * 10);
    ray.Init(m_SetupOrigin, extendedHmdPos);

    m_Game->m_EngineTrace->TraceRay(ray, STANDARD_TRACE_MASK, &tracefilter, &trace);
    if (trace.fraction < 1 && trace.fraction > 0)
    {
        Vector distanceInsideWall = trace.endpos - extendedHmdPos;
        m_CameraAnchor += distanceInsideWall;
        m_HmdPosAbs = m_CameraAnchor - Vector(0, 0, 64) + m_HmdPosLocalInWorld;
    }

    // Reset camera if it somehow gets too far
    m_SetupOriginToHMD = m_HmdPosAbs - m_SetupOrigin;
    if (VectorLength(m_SetupOriginToHMD) > 150)
        ResetPosition();

    m_HmdPosAbsPrev = m_HmdPosAbs;
    m_SetupOriginPrev = m_SetupOrigin;*/

    GetViewParameters();
    m_Ipd = m_EyeToHeadTransformPosRight.x * 2;
    m_EyeZ = m_EyeToHeadTransformPosRight.z;

    // Hand tracking
    Vector leftControllerPosLocal = m_LeftControllerPose.TrackedDevicePos;
    QAngle leftControllerAngLocal = m_LeftControllerPose.TrackedDeviceAng;

    Vector rightControllerPosLocal = m_RightControllerPose.TrackedDevicePos;
    QAngle rightControllerAngLocal = m_RightControllerPose.TrackedDeviceAng;

    //std::cout << "Right Controller - X: " << rightControllerPosLocal.x << "Y: " << rightControllerPosLocal.y << "Z: " << rightControllerPosLocal.z << "\n";

    Vector hmdToController = rightControllerPosLocal - hmdPosLocal;
    //Vector rightControllerPosCorrected = hmdPosCorrected + hmdToController;

    // When using stick turning, pivot the controllers around the HMD
    VectorPivotXY(hmdToController, { 0, 0, 0 }, m_RotationOffset.y);

    m_RightControllerPosRel = hmdToController * m_VRScale;

    Vector hmdToLeftController = leftControllerPosLocal - hmdPosLocal;
    VectorPivotXY(hmdToLeftController, { 0, 0, 0 }, m_RotationOffset.y);
    m_LeftControllerPosRel = hmdToLeftController * m_VRScale;

    //rightControllerAngLocal += m_RotationOffset;
    rightControllerAngLocal.x += m_RotationOffset.x;
    rightControllerAngLocal.y += m_RotationOffset.y;
    rightControllerAngLocal.z += m_RotationOffset.z;
    // Same for the left hand: it sets the walking direction (WalkYaw).
    leftControllerAngLocal.x += m_RotationOffset.x;
    leftControllerAngLocal.y += m_RotationOffset.y;
    leftControllerAngLocal.z += m_RotationOffset.z;

    // Wrap angle from -180 to 180
    //rightControllerAngLocal.Normalize();

    QAngle::AngleVectors(leftControllerAngLocal, &m_LeftControllerForward, &m_LeftControllerRight, &m_LeftControllerUp);
    QAngle::AngleVectors(rightControllerAngLocal, &m_RightControllerForward, &m_RightControllerRight, &m_RightControllerUp);

    // The controller's own pose points above where the hand aims: turned downward. Not needed with
    // the tip pose (GetPoses).
    const float leftOffset = m_AimFromTip[1] ? 0.0f : -30.0f, rightOffset = m_AimFromTip[0] ? 0.0f : -30.0f;

    m_LeftControllerForward = VectorRotate(m_LeftControllerForward, m_LeftControllerRight, leftOffset);
    m_LeftControllerUp = VectorRotate(m_LeftControllerUp, m_LeftControllerRight, leftOffset);

    m_RightControllerForward = VectorRotate(m_RightControllerForward, m_RightControllerRight, rightOffset);
    m_RightControllerUp = VectorRotate(m_RightControllerUp, m_RightControllerRight, rightOffset);

    // controller angles
    QAngle::VectorAngles(m_LeftControllerForward, m_LeftControllerUp, m_LeftControllerAngAbs);
    QAngle::VectorAngles(m_RightControllerForward, m_RightControllerUp, m_RightControllerAngAbs);
    m_RightControllerAngAbs.Normalize();

    m_ViewmodelForward = m_RightControllerForward;
    m_ViewmodelUp = m_RightControllerUp;
    m_ViewmodelRight = m_RightControllerRight;
    const auto turnGun = [this](const QAngle &angles) // x: up, y: left, z: roll
    {
        m_ViewmodelForward = VectorRotate(m_ViewmodelForward, m_ViewmodelUp, angles.y);
        m_ViewmodelRight = VectorRotate(m_ViewmodelRight, m_ViewmodelUp, angles.y);
        m_ViewmodelForward = VectorRotate(m_ViewmodelForward, m_ViewmodelRight, angles.x);
        m_ViewmodelUp = VectorRotate(m_ViewmodelUp, m_ViewmodelRight, angles.x);
        m_ViewmodelRight = VectorRotate(m_ViewmodelRight, m_ViewmodelForward, angles.z);
        m_ViewmodelUp = VectorRotate(m_ViewmodelUp, m_ViewmodelForward, angles.z);
    };

    // The shot goes along the controller. The barrel as drawn points 1.37 degrees right and 1.09 down
    // of the gun's bones and of its attachment "muzzle", along which the model lies (measured at the
    // mesh: dev-notes/portal_reloaded_vr/tools/barrel_axis.py): turned back, around the hand's grip.
    turnGun({ 1.09f, 1.37f, 0 });
    const Vector grip = HandGrip(!m_LeftHanded);
    const Vector gripInWorld = m_RightControllerForward * grip.x + m_RightControllerRight * grip.y + m_RightControllerUp * grip.z;
    const Vector gripInGun(DotProduct(gripInWorld, m_ViewmodelForward), DotProduct(gripInWorld, m_ViewmodelRight), DotProduct(gripInWorld, m_ViewmodelUp));
    // The gun lies in the hand: its bone Base from the hand's grip (forward, right, up, units), tuned
    // in the headset for Portal: Revolution VR. The offset is subtracted from the controller's
    // position. The left hand is mirrored, the gun's model isn't: its middle, not Base, has to be
    // in the mirrored place.
    constexpr float kMiddleLeftOfBase = 0.615f; // measured in the game, in both hands
    const Vector gunInHand = { -4.45f, m_LeftHanded ? 0.05f + 2 * kMiddleLeftOfBase : -0.05f, 0.89f };
    m_ViewmodelPosOffset = kGunBaseInModel - (gripInGun + gunInHand) + m_ViewmodelPosCustomOffset;
    turnGun(m_ViewmodelAngCustomOffset);

    // The aim trace needs the controller pose of this frame (position relative to the HMD and
    // direction, both rotated by m_RotationOffset). Done before they were updated, the laser was
    // one frame behind, which showed after a snap turn.
    UpdateShotStart((uint32_t*)localPlayer);
    m_AimPos = Trace((uint32_t*)localPlayer);

    // No aim help while carrying an object: no portals can be placed then (as in Revolution).
    const bool carrying = GunCarrying();
    static LogLimit carryingLimit(10);
    if (carrying != m_GunCarrying && VerboseLog() && carryingLimit.Take())
        std::cout << "[VR] gun carrying: " << carrying << carryingLimit.More() << "\n";
    m_GunCarrying = carrying;

    if (m_AimMode == 2) {
        C_Portal_Player* portalPlayer = (C_Portal_Player*)localPlayer;

        auto activeWeaponAddr = (*(int(__thiscall**)(void*))(*(uintptr_t*)portalPlayer + 968))(portalPlayer);
        //auto activeWeaponAddr = (*(int(__thiscall**)(void*))(*(uintptr_t*)m_Game->m_Offsets->GetActivePortalWeapon.address))(portalPlayer);

        // No laser while the shot starts at the eyes: it would start at the muzzle.
        if (activeWeaponAddr && m_DrawCrosshair && !m_ShotFromEyes && !m_GunCarrying) {
            CWeaponPortalBase* activeWeapon = (CWeaponPortalBase*)activeWeaponAddr;

            if (portalPlayer->m_PointLaser) {
                portalPlayer->m_PointLaser->SetControlPoint(1, m_AimPos);
                portalPlayer->m_PointLaser->SetControlPoint(2, m_Game->m_singlePlayerPortalColors[activeWeapon->m_iLastFiredPortal] * 0.5f);
            }
            else {
                static LogLimit limit(10);
                if (limit.Take())
                    std::cout << "[VR] aim laser created" << limit.More() << "\n";
                m_Game->m_Hooks->CreatePingPointer(localPlayer, m_AimPos);
            }
        }
        else if (portalPlayer->m_PointLaser){
            portalPlayer->m_PointLaser->StopEmission(false, true, false);
            portalPlayer->m_PointLaser = NULL;
        }
    }
}

Vector VR::GetViewAngle()
{
    return Vector( m_HmdAngAbs.x, m_HmdAngAbs.y, m_HmdAngAbs.z );
}

Vector VR::GetViewOrigin(Vector setupOrigin)
{
    Vector center = setupOrigin;

    if (m_6DOF)
        center += m_HmdPosRelative;

    return center + (m_HmdForward * -(m_EyeZ * m_VRScale));
}

Vector VR::GetViewOriginLeft(Vector setupOrigin)
{
    Vector viewOriginLeft = GetViewOrigin(setupOrigin);
    viewOriginLeft -= m_HmdRight * ((m_Ipd * m_IpdScale * m_VRScale) / 2);

    return viewOriginLeft;
}

Vector VR::GetViewOriginRight(Vector setupOrigin)
{
    Vector viewOriginRight = GetViewOrigin(setupOrigin);
    viewOriginRight += m_HmdRight * ((m_Ipd * m_IpdScale * m_VRScale) / 2);

    return viewOriginRight;
}

// The hand can reach through a wall or a portal while the player's eyes in the game are still in
// front of it. If something is between the eyes and the muzzle, the shot starts at the eyes, so
// that it can't land behind the wall (as in Revolution). Aim dot and laser are off then.
void VR::UpdateShotStart(uint32_t *localPlayer)
{
    CGameTrace trace;
    Ray_t ray;
    CTraceFilterSkipNPCsAndPlayers tracefilter((IHandleEntity*)localPlayer, 0);
    ray.Init(m_SetupOrigin, GetMuzzle());
    m_Game->m_EngineTrace->TraceRay(ray, MASK_SHOT | MASK_SHOT_HULL, &tracefilter, &trace);

    // Changes often with the muzzle at an edge.
    const bool blocked = trace.fraction < 1.0f;
    static LogLimit limit(10);
    if (blocked != m_ShotFromEyes && limit.Take())
        std::cout << "[VR] shot starts at the " << (blocked ? "eyes" : "muzzle") << limit.More() << "\n";
    m_ShotFromEyes = blocked;
}

Vector VR::GetShotStart()
{
    return m_ShotFromEyes ? m_SetupOrigin : GetAimStart();
}

Vector VR::Trace(uint32_t* localPlayer) {
    Vector vecStart = GetShotStart();
    Vector vecEnd = vecStart + m_RightControllerForward * MAX_TRACE_LENGTH;

    CGameTrace trace;
    Ray_t ray;
    CTraceFilterSkipNPCsAndPlayers tracefilter((IHandleEntity*)localPlayer, 0);

    ray.Init(vecStart, vecEnd);

    m_Game->m_EngineTrace->TraceRay(ray, MASK_SHOT | MASK_SHOT_HULL, &tracefilter, &trace);

    return trace.endpos;
}

void AngleMatrix(const QAngle& angles, matrix3x4_t& matrix)
{
    float sr, sp, sy, cr, cp, cy;

    SinCos(DEG2RAD(angles[YAW]), &sy, &cy);
    SinCos(DEG2RAD(angles[PITCH]), &sp, &cp);
    SinCos(DEG2RAD(angles[ROLL]), &sr, &cr);

    // matrix = (YAW * PITCH) * ROLL
    matrix[0][0] = cp * cy;
    matrix[1][0] = cp * sy;
    matrix[2][0] = -sp;

    // NOTE: Do not optimize this to reduce multiplies! optimizer bug will screw this up.
    matrix[0][1] = sr * sp * cy + cr * -sy;
    matrix[1][1] = sr * sp * sy + cr * cy;
    matrix[2][1] = sr * cp;
    matrix[0][2] = (cr * sp * cy + -sr * -sy);
    matrix[1][2] = (cr * sp * sy + -sr * cy);
    matrix[2][2] = cr * cp;

    matrix[0][3] = 0.0f;
    matrix[1][3] = 0.0f;
    matrix[2][3] = 0.0f;
}

void MatrixCopy(const matrix3x4_t& in, matrix3x4_t& out)
{
    memcpy(out.Base(), in.Base(), sizeof(float) * 3 * 4);
}


/*
================
R_ConcatTransforms
================
*/

void ConcatTransforms(const matrix3x4_t& in1, const matrix3x4_t& in2, matrix3x4_t& out)
{
    if (&in1 == &out)
    {
        matrix3x4_t in1b;
        MatrixCopy(in1, in1b);
        ConcatTransforms(in1b, in2, out);
        return;
    }
    if (&in2 == &out)
    {
        matrix3x4_t in2b;
        MatrixCopy(in2, in2b);
        ConcatTransforms(in1, in2b, out);
        return;
    }
    out[0][0] = in1[0][0] * in2[0][0] + in1[0][1] * in2[1][0] +
        in1[0][2] * in2[2][0];
    out[0][1] = in1[0][0] * in2[0][1] + in1[0][1] * in2[1][1] +
        in1[0][2] * in2[2][1];
    out[0][2] = in1[0][0] * in2[0][2] + in1[0][1] * in2[1][2] +
        in1[0][2] * in2[2][2];
    out[0][3] = in1[0][0] * in2[0][3] + in1[0][1] * in2[1][3] +
        in1[0][2] * in2[2][3] + in1[0][3];
    out[1][0] = in1[1][0] * in2[0][0] + in1[1][1] * in2[1][0] +
        in1[1][2] * in2[2][0];
    out[1][1] = in1[1][0] * in2[0][1] + in1[1][1] * in2[1][1] +
        in1[1][2] * in2[2][1];
    out[1][2] = in1[1][0] * in2[0][2] + in1[1][1] * in2[1][2] +
        in1[1][2] * in2[2][2];
    out[1][3] = in1[1][0] * in2[0][3] + in1[1][1] * in2[1][3] +
        in1[1][2] * in2[2][3] + in1[1][3];
    out[2][0] = in1[2][0] * in2[0][0] + in1[2][1] * in2[1][0] +
        in1[2][2] * in2[2][0];
    out[2][1] = in1[2][0] * in2[0][1] + in1[2][1] * in2[1][1] +
        in1[2][2] * in2[2][1];
    out[2][2] = in1[2][0] * in2[0][2] + in1[2][1] * in2[1][2] +
        in1[2][2] * in2[2][2];
    out[2][3] = in1[2][0] * in2[0][3] + in1[2][1] * in2[1][3] +
        in1[2][2] * in2[2][3] + in1[2][3];
}

void MatrixAngles(const matrix3x4_t& matrix, float* angles)
{
    float forward[3];
    float left[3];
    float up[3];

    //
    // Extract the basis vectors from the matrix. Since we only need the Z
    // component of the up vector, we don't get X and Y.
    //
    forward[0] = matrix[0][0];
    forward[1] = matrix[1][0];
    forward[2] = matrix[2][0];
    left[0] = matrix[0][1];
    left[1] = matrix[1][1];
    left[2] = matrix[2][1];
    up[2] = matrix[2][2];

    float xyDist = sqrtf(forward[0] * forward[0] + forward[1] * forward[1]);

    // enough here to get angles?
    if (xyDist > 0.001f)
    {
        // (yaw)	y = ATAN( forward.y, forward.x );		-- in our space, forward is the X axis
        angles[1] = RAD2DEG(atan2f(forward[1], forward[0]));

        // (pitch)	x = ATAN( -forward.z, sqrt(forward.x*forward.x+forward.y*forward.y) );
        angles[0] = RAD2DEG(atan2f(-forward[2], xyDist));

        // (roll)	z = ATAN( left.z, up.z );
        angles[2] = RAD2DEG(atan2f(left[2], up[2]));
    }
    else	// forward is mostly Z, gimbal lock-
    {
        // (yaw)	y = ATAN( -left.x, left.y );			-- forward is mostly z, so use right for yaw
        angles[1] = RAD2DEG(atan2f(-left[0], left[1]));

        // (pitch)	x = ATAN( -forward.z, sqrt(forward.x*forward.x+forward.y*forward.y) );
        angles[0] = RAD2DEG(atan2f(-forward[2], xyDist));

        // Assume no roll in this case as one degree of freedom has been lost (i.e. yaw == roll)
        angles[2] = 0;
    }
}

inline void MatrixAngles(const matrix3x4_t& matrix, QAngle& angles)
{
    MatrixAngles(matrix, &angles.x);
}



// transform a set of angles in the input space of parentMatrix to the output space
QAngle TransformAnglesToWorldSpace(const QAngle& angles, const matrix3x4_t& parentMatrix)
{
    matrix3x4_t angToParent, angToWorld;
    AngleMatrix(angles, angToParent);
    ConcatTransforms(parentMatrix, angToParent, angToWorld);
    QAngle out;
    MatrixAngles(angToWorld, out);
    return out;
}


Vector VR::TraceEye(uint32_t* localPlayer, Vector cameraPos, Vector eyePos, QAngle& eyeAngle) {
    CGameTrace trTestObstructionsNearPortals;
    Ray_t ray;
    CTraceFilterSkipNPCsAndPlayers tracefilter((IHandleEntity*)localPlayer, 0);

    ray.Init(cameraPos, eyePos);
    m_Game->m_EngineTrace->TraceRay(ray, MASK_SHOT | MASK_SHOT_HULL, &tracefilter, &trTestObstructionsNearPortals);

    float flWallHitFraction = trTestObstructionsNearPortals.fraction + 0.01f;
    CPortal_Base2D* pPortal = (CPortal_Base2D*)m_Game->m_Hooks->UTIL_Portal_FirstAlongRay(ray, flWallHitFraction);

    if (trTestObstructionsNearPortals.DidHit() && pPortal) {
        float flRayHitFraction = m_Game->m_Hooks->UTIL_IntersectRayWithPortal(ray, pPortal);
        //Vector vNewEye;
        Vector vHitPoint = ray.m_Start + ray.m_Delta * flRayHitFraction;
        //vNewEye = m_Game->m_Hooks->UTIL_Portal_PointTransform(pPortal->MatrixThisToLinked(), vHitPoint, vNewEye);

        //VMatrix matrix = *(VMatrix*)((uintptr_t)pPortal + 0x4C4);
        VMatrix matrix = pPortal->MatrixThisToLinked();

   
        /*QAngle newAngle;
        m_Game->m_Hooks->UTIL_Portal_AngleTransform(matrix, eyeAngle, newAngle);*/
        eyeAngle = TransformAnglesToWorldSpace(eyeAngle, matrix.As3x4());

        return matrix * vHitPoint;

        //return pPortal->MatrixThisToLinked() * vHitPoint;
    }

    return eyePos;
}

// [CONFIG PARSING UTILITY FUNCTION]
// Generates an error message by stringifying and concatenating 'args...'.
template <typename... Ts>
static void concatErrorMsg(Game& game, const Ts&... args)
{
    std::ostringstream oss;
    (oss << ... << args);
    game.errorMsg(oss.str().c_str());
}

// [CONFIG PARSING UTILITY FUNCTION]
// Attempts to parse an entry with key 'key' from the provided 'userConfig'. If the key is
// missing or if the parsing fails, 'defaultValue' is returned and an error message is
// generated.
template <typename T>
static T parseConfigEntry(
    const std::unordered_map<std::string, std::string>& userConfig, Game& game,
    const char* key, const T& defaultValue)
try
{
    const auto itr = userConfig.find(key);

    if (itr == userConfig.end())
    {
        concatErrorMsg(game, "Config entry with key '", key,
            "' missing -- reverting to default value of '", defaultValue, "'");

        return defaultValue;
    }

    const std::string& configValue = itr->second;

    if constexpr (std::is_same_v<T, bool>)
    {
        return configValue == "true";
    }
    else if constexpr(std::is_floating_point_v<T>)
    {
        return std::stof(configValue);
    }
    else if constexpr(std::is_integral_v<T>)
    {
        return std::stol(configValue);
    }
    else
    {
        // Just a way of generating a compilation failure in case this branch is taken.
        struct invalid_type;
        return invalid_type{};
    }
}
catch (const std::logic_error& e)
{
    concatErrorMsg(game, "Error parsing config entry with key '", key,
        "' -- reverting to default value of '", defaultValue, "' -- error: (", e.what(), ")");

    throw;
}

void VR::ParseConfigFile()
{
    std::ifstream configStream("VR\\config.txt");
    std::unordered_map<std::string, std::string> userConfig;

    std::string line;
    while (std::getline(configStream, line))
    {
        std::istringstream sLine(line);
        std::string key;
        if (std::getline(sLine, key, '='))
        {
            std::string value;
            if (std::getline(sLine, value, '#'))
            {
                // Without this, "true # comment" would not count as true.
                value.erase(value.find_last_not_of(" \t\r") + 1);
                userConfig[key] = value;
            }
        }
    }

    if (userConfig.empty())
        return;

    // Parse a single entry with key 'key' from the config into 'target'.
    // If the entry does not exist, or if the parsing fails, sets 'target' to
    // 'defaultValue'.
    // Logged once, then when it changes: the VR menu writes config.txt for each change, and each
    // write makes this run again.
    static std::unordered_map<std::string, std::string> logged;
    const auto parseOrDefault = [&](const char* key, auto& target,
                                    const auto& defaultValue)
    {
        target = parseConfigEntry(userConfig, *m_Game, key, defaultValue);
        std::ostringstream value;
        value << target;
        const auto [entry, added] = logged.try_emplace(key, value.str());
        if (added || entry->second != value.str())
        {
            entry->second = value.str();
            std::cout << "Setting '" << key << "' to '" << target << "'\n";
        }
    };

    // Parses a vector or angle from the config into 'target'. The XYZ coordinates
    // are read from three separate config entries with key 'keyPrefix' + 'X'/'Y'/'Z'.
    // If any entry does not exist, or if the parsing fails, sets the corresponding
    // coordinate in 'target' to zero.
    const auto parseXYZOrDefaultZero = [&](std::string keyPrefix, auto& target)
    {
        parseOrDefault((keyPrefix + "X").c_str(), target.x, 0.f);
        parseOrDefault((keyPrefix + "Y").c_str(), target.y, 0.f);
        parseOrDefault((keyPrefix + "Z").c_str(), target.z, 0.f);
    };

    parseOrDefault("SnapTurning", m_SnapTurning, true);
    parseOrDefault("SnapTurnAngle", m_SnapTurnAngle, 30.0f);
    parseOrDefault("TurnSpeed", m_TurnSpeed, 0.15f);
    parseOrDefault("LeftHanded", m_LeftHanded, false);
    parseOrDefault("WalkWithRightStick", m_WalkWithRightStick, false);
    parseOrDefault("HeadOrientedWalking", m_HeadOrientedWalking, false);
    parseOrDefault("VRScale", m_VRScale, 44.7f);
    parseOrDefault("IPDScale", m_IpdScale, 1.0f);
    parseOrDefault("6DOF", m_6DOF, true);
    parseOrDefault("SeatedMode", m_SeatedMode, false);
    parseOrDefault("Roomscale", m_Roomscale, true);
    parseOrDefault("BodyHeight", m_BodyHeight, 170.0f);
    parseOrDefault("BodyCrouch", m_BodyCrouch, true);
    parseOrDefault("CrouchEyeHeight", m_CrouchEyeHeight, 0.75f);
    parseOrDefault("Arms", m_Arms, true);
    parseOrDefault("HudDistance", m_HudDistance, 0.8f);
    parseOrDefault("RenderAhead", m_RenderAhead, true);
    parseOrDefault("AimMode", m_AimMode, 1);
    parseOrDefault("RenderWindow", m_RenderWindow, 0);
    parseXYZOrDefaultZero("ViewmodelPosCustomOffset", m_ViewmodelPosCustomOffset);
    parseXYZOrDefaultZero("ViewmodelAngCustomOffset", m_ViewmodelAngCustomOffset);
    parseOrDefault("PortallingDetectionDistanceThreshold", m_PortallingDetectionDistanceThreshold, 35);
    parseOrDefault("ApplyPitchAndRollPortalRotationOffset", m_ApplyPitchAndRollPortalRotationOffset, true);
    parseOrDefault("CameraUprightRecoveryTime", m_CameraUprightRecoveryTime, 0.25f);
    parseOrDefault("ForceFeedback", m_ForceFeedback, true);
    parseOrDefault("ForceFeedbackPortalGun", m_ForceFeedbackPortalGun, 0.5f);
    parseOrDefault("VignetteWalking", m_VignetteWalking, 0.0f);
    parseOrDefault("VignetteTurning", m_VignetteTurning, 0.8f);
    parseOrDefault("VignetteAfterPortal", m_VignetteAfterPortal, 1.0f);
    parseOrDefault("VignetteClearAngle", m_VignetteClearAngle, 20.0f);
}

void VR::WaitForConfigUpdate()
{
    char currentDir[MAX_STR_LEN];
    GetCurrentDirectory(MAX_STR_LEN, currentDir);
    char configDir[MAX_STR_LEN];
    sprintf_s(configDir, MAX_STR_LEN, "%s\\VR\\", currentDir);
    HANDLE fileChangeHandle = FindFirstChangeNotificationA(configDir, false, FILE_NOTIFY_CHANGE_LAST_WRITE);

    std::filesystem::file_time_type configLastModified;
    while (1)
    {
        try 
        {
            // Windows only notifies of change within a directory, so extra check here for just config.txt
            auto configModifiedTime = std::filesystem::last_write_time("VR\\config.txt");
            if (configModifiedTime != configLastModified)
            {
                configLastModified = configModifiedTime;
                ParseConfigFile();
                
                std::cout << "Successfully reloaded 'config.txt'\n";
            }
        }
        catch (const std::invalid_argument &e)
        {
            concatErrorMsg(
                *m_Game, "Failed to parse 'config.txt' (", e.what(), ")");
        }
        catch (const std::filesystem::filesystem_error &e)
        {
            concatErrorMsg(
                *m_Game, "'config.txt' not found. (", e.what(), ")");
            
            return;
        }
        
        FindNextChangeNotification(fileChangeHandle);
        WaitForSingleObject(fileChangeHandle, INFINITE);
        Sleep(100); // Sometimes the thread tries to read config.txt before it's finished writing
    }
}
