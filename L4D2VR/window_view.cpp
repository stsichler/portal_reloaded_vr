// The view on the monitor. The back buffer has the eyes' size (dxvk-patches/0001), but the game
// lays out its menus and HUD for the window's size. In the game they are in the back buffer's
// top left corner: the window shows just that corner, so the menu keeps its size and the mouse
// hits where it points; without a menu the corner first gets the middle of the right eye. As in
// Portal: Revolution VR (edfc755, 16e9826).
#include <Windows.h>
#include "vr.h"
#include "game.h"
#include "sdk.h"
#include "video.h"
#include <algorithm>
#include <cmath>

bool VR::WindowView(RECT &eyeRect, RECT &windowRect)
{
    if (!m_IsInitialized || !m_Game->m_MaterialSystem)
        return false;

    int windowWidth = 0, windowHeight = 0;
    IMatRenderContext *context = m_Game->m_MaterialSystem->GetRenderContext();
    context->GetWindowSize(windowWidth, windowHeight);
    context->Release();
    windowWidth = std::clamp(windowWidth, 1, (int)m_RenderWidth);
    windowHeight = std::clamp(windowHeight, 1, (int)m_RenderHeight);
    windowRect = { 0, 0, windowWidth, windowHeight };
    eyeRect = { 0, 0, 0, 0 };

    // Outside the game dxvk stretches the viewport to the whole back buffer (SetViewport,
    // dxvk-patches/0001): the main menu, laid out for the window, fills it. The whole of it on the
    // monitor undoes the stretching.
    if (!m_Game->m_EngineClient->IsInGame())
    {
        windowRect = { 0, 0, (LONG)m_RenderWidth, (LONG)m_RenderHeight };
        return true;
    }

    // Menus and full screen videos in the game: the corner as the game drew it.
    if (!m_CreatedVRTextures || !m_D9RightEyeSurface || m_Game->m_VguiSurface->IsCursorVisible() || Video::Visible())
        return true;

    // The largest part with the window's aspect ratio around the view's direction (the middle of
    // the texture) that the headset shows of the right eye (m_TextureBounds).
    const vr::VRTextureBounds_t &bounds = m_TextureBounds[1];
    const float halfWidth = (std::min)(0.5f - (std::min)(bounds.uMin, bounds.uMax), (std::max)(bounds.uMin, bounds.uMax) - 0.5f) * m_RenderWidth;
    const float halfHeight = (std::min)(0.5f - (std::min)(bounds.vMin, bounds.vMax), (std::max)(bounds.vMin, bounds.vMax) - 0.5f) * m_RenderHeight;
    const float aspect = (float)windowWidth / windowHeight;
    const float width = 2 * (std::min)(halfWidth, halfHeight * aspect);
    const float height = width / aspect;
    const LONG left = std::lround((m_RenderWidth - width) / 2), top = std::lround((m_RenderHeight - height) / 2);
    eyeRect = { left, top, left + std::lround(width), top + std::lround(height) };
    return true;
}
