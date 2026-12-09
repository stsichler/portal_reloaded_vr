// The HUD (hints, chapter titles, subtitles) in the headset. The game lays it out for the window;
// drawn into the eyes it sat small in a corner. The right eye draws it into m_HUDTexture instead
// (Hooks::dVGui_Paint), a head-locked overlay shows the window's part of it: HudDistance meters in
// front of the eyes, always 60 degrees wide. Taken over from Portal: Revolution VR (2e09e8c).
#include "vr.h"
#include "game.h"
#include "sdk.h"
#include <Windows.h>
#include <d3d9_vr.h>
#include <algorithm>
#include <cmath>
#include <iostream>

namespace
{
    constexpr float kHud_Angle = 60.0f; // horizontal, degrees
    constexpr float kHud_MinDistance = 0.3f, kHud_MaxDistance = 5.0f; // meters
}

void VR::CreateHudOverlay()
{
    const vr::EVROverlayError error = m_Overlay->CreateOverlay("HudOverlayKey", "HudOverlay", &m_HudHandle);
    std::cout << "[VR] HUD overlay: " << m_Overlay->GetOverlayErrorNameFromEnum(error) << "\n";
    if (error != vr::VROverlayError_None)
    {
        m_HudHandle = vr::k_ulOverlayHandleInvalid;
        return;
    }
    PlaceHudOverlay();
    // Drawn over transparent black with alpha blended over the target's (dxvk-patches/0010): the
    // colors are premultiplied.
    m_Overlay->SetOverlayFlag(m_HudHandle, vr::VROverlayFlags_IsPremultiplied, true);
    m_Overlay->SetOverlaySortOrder(m_HudHandle, 2); // over the vignette and the aim dot
}

// At HudDistance straight ahead of the head, as wide as a monitor seen from the usual distance.
void VR::PlaceHudOverlay()
{
    const float distance = std::clamp(m_HudDistance, kHud_MinDistance, kHud_MaxDistance);
    const vr::HmdMatrix34_t inFront =
    {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, -distance
    };
    m_Overlay->SetOverlayTransformTrackedDeviceRelative(m_HudHandle, vr::k_unTrackedDeviceIndex_Hmd, &inFront);
    m_Overlay->SetOverlayWidthInMeters(m_HudHandle, 2 * distance * tanf(DEG2RAD(kHud_Angle / 2)));
    m_HudPlacedDistance = m_HudDistance;
}

// Before the HUD's VGui_Paint: m_HUDTexture as the target, cleared to transparent black, alpha
// blended over it. overHud: for the full screen panels (subtitles) after the HUD of the frame,
// which stays. False if there is nothing to draw into.
bool VR::BeginHudPaint(bool overHud)
{
    if (!m_CreatedVRTextures || !m_HUDTexture || !m_D9HUDSurface || m_HudHandle == vr::k_ulOverlayHandleInvalid || !g_D3DVR9)
        return false;
    if (overHud && !m_RenderedHud)
        return false;

    IMatRenderContext *context = m_Game->m_MaterialSystem->GetRenderContext();
    int windowWidth = 0, windowHeight = 0;
    context->GetWindowSize(windowWidth, windowHeight);
    m_HudRect[0] = 0;
    m_HudRect[1] = 0;
    m_HudRect[2] = std::clamp(windowWidth, 0, m_HudTextureSize[0]);
    m_HudRect[3] = std::clamp(windowHeight, 0, m_HudTextureSize[1]);

    // VGUI's projection follows the viewport: the whole texture keeps the HUD in window pixels.
    context->PushRenderTargetAndViewport(m_HUDTexture, 0, 0, m_HudTextureSize[0], m_HudTextureSize[1]);
    if (!overHud)
    {
        context->ClearColor4ub(0, 0, 0, 0);
        context->ClearBuffers(true, false, false);
    }
    context->Release();
    g_D3DVR9->SetOverBlend(TRUE);

    static bool logged = false;
    if (!logged)
    {
        std::cout << "[VR] HUD: window " << windowWidth << "x" << windowHeight << " in a texture of " << m_HudTextureSize[0] << "x" << m_HudTextureSize[1] << "\n";
        logged = true;
    }
    return true;
}

void VR::EndHudPaint(bool overHud)
{
    // Pop draws what the game still buffers, into the HUD texture with its blending.
    IMatRenderContext *context = m_Game->m_MaterialSystem->GetRenderContext();
    context->PopRenderTargetAndViewport();
    g_D3DVR9->SetOverBlend(FALSE);
    if (!overHud)
        context->ClearColor4ub(0, 0, 0, 255);
    context->Release();
    m_RenderedHud = true;
}

bool VR::TakeHud(vr::VRTextureBounds_t &bounds)
{
    const bool drawn = m_RenderedHud && m_HudHandle != vr::k_ulOverlayHandleInvalid && m_HudRect[2] > 0 && m_HudRect[3] > 0;
    m_RenderedHud = false;
    if (drawn)
        bounds = { (float)m_HudRect[0] / m_HudTextureSize[0], (float)m_HudRect[1] / m_HudTextureSize[1],
            (float)(m_HudRect[0] + m_HudRect[2]) / m_HudTextureSize[0], (float)(m_HudRect[1] + m_HudRect[3]) / m_HudTextureSize[1] };
    return drawn;
}

// The submit thread calls it with the eyes (frame_submit.cpp).
void VR::ShowHud(const vr::Texture_t *texture, const vr::VRTextureBounds_t &bounds)
{
    if (m_HudHandle == vr::k_ulOverlayHandleInvalid)
        return;
    if (!texture)
    {
        m_Overlay->HideOverlay(m_HudHandle);
        return;
    }
    m_Overlay->SetOverlayTextureBounds(m_HudHandle, &bounds);
    if (m_HudDistance != m_HudPlacedDistance)
        PlaceHudOverlay();
    m_Overlay->SetOverlayTexture(m_HudHandle, texture);
    m_Overlay->ShowOverlay(m_HudHandle);
}

void VR::HideHud()
{
    m_RenderedHud = false;
    if (m_HudHandle != vr::k_ulOverlayHandleInvalid)
        m_Overlay->HideOverlay(m_HudHandle);
}
