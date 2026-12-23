// A notice above the menu if the game's DLLs aren't those the mod was tested with
// (Game::CheckGameVersion). Taken over from Portal: Revolution VR (cb03873).
#include "vr.h"
#include "game.h"
#include <Windows.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <vector>

namespace
{
    constexpr wchar_t kNotice_Text[] = L"The game was updated after this version of the VR mod. "
        L"Some things may not work. Please look for an update of the mod.";
    constexpr int kNotice_Width = 1024, kNotice_Height = 256; // pixels
    constexpr float kNotice_WidthInMeters = 2.0f;
    constexpr float kNotice_Seconds = 20; // of menu time

    // The text centered in white on dark red, as RGBA for SetOverlayRaw. Empty if GDI fails.
    std::vector<uint8_t> RenderText(const wchar_t *text, int width, int height)
    {
        std::vector<uint8_t> rgba;
        BITMAPINFO info = {};
        info.bmiHeader.biSize = sizeof(info.bmiHeader);
        info.bmiHeader.biWidth = width;
        info.bmiHeader.biHeight = -height; // top-down
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        void *bits = nullptr;
        HDC dc = CreateCompatibleDC(nullptr);
        HBITMAP bitmap = dc ? CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;
        HFONT font = CreateFontW(-height / 7, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                 CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        if (bitmap && font)
        {
            memset(bits, 0, (size_t)width * height * 4);
            const HGDIOBJ oldBitmap = SelectObject(dc, bitmap);
            const HGDIOBJ oldFont = SelectObject(dc, font);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, RGB(255, 255, 255));
            RECT rect = { width / 20, height / 10, width - width / 20, height - height / 10 };
            RECT measured = rect;
            DrawTextW(dc, text, -1, &measured, DT_CALCRECT | DT_WORDBREAK | DT_CENTER);
            rect.top += (std::max)(0L, ((rect.bottom - rect.top) - (measured.bottom - measured.top)) / 2);
            DrawTextW(dc, text, -1, &rect, DT_WORDBREAK | DT_CENTER);
            GdiFlush();
            SelectObject(dc, oldFont);
            SelectObject(dc, oldBitmap);

            // Grey antialiasing: any channel is the text's coverage.
            const uint8_t background[3] = { 70, 16, 16 };
            const uint8_t *bgra = static_cast<const uint8_t *>(bits);
            rgba.resize((size_t)width * height * 4);
            for (size_t i = 0; i < (size_t)width * height; ++i)
            {
                const int coverage = (std::max)({ bgra[i * 4], bgra[i * 4 + 1], bgra[i * 4 + 2] });
                for (int c = 0; c < 3; ++c)
                    rgba[i * 4 + c] = (uint8_t)(background[c] + (255 - background[c]) * coverage / 255);
                rgba[i * 4 + 3] = 235;
            }
        }
        if (font)
            DeleteObject(font);
        if (bitmap)
            DeleteObject(bitmap);
        if (dc)
            DeleteDC(dc);
        return rgba;
    }
}

bool VR::CreateNotice()
{
    std::vector<uint8_t> pixels = RenderText(kNotice_Text, kNotice_Width, kNotice_Height);
    const vr::EVROverlayError error =
        pixels.empty() ? vr::VROverlayError_InvalidParameter : m_Overlay->CreateOverlay("NoticeOverlayKey", "NoticeOverlay", &m_NoticeHandle);
    std::cout << "[VR] game update notice: " << m_Overlay->GetOverlayErrorNameFromEnum(error) << "\n";
    if (error != vr::VROverlayError_None)
    {
        m_NoticeHandle = vr::k_ulOverlayHandleInvalid;
        return false;
    }
    m_Overlay->SetOverlayWidthInMeters(m_NoticeHandle, kNotice_WidthInMeters);
    m_Overlay->SetOverlayRaw(m_NoticeHandle, pixels.data(), kNotice_Width, kNotice_Height, 4);
    m_NoticeLast = std::chrono::steady_clock::now();
    return true;
}

// Just above the menu, wherever RepositionOverlays put it, and a bit in front of its plane.
void VR::PlaceNotice()
{
    vr::ETrackingUniverseOrigin origin;
    vr::HmdMatrix34_t transform;
    float menuWidth = 0;
    if (m_Overlay->GetOverlayTransformAbsolute(m_MainMenuHandle, &origin, &transform) != vr::VROverlayError_None
        || m_Overlay->GetOverlayWidthInMeters(m_MainMenuHandle, &menuWidth) != vr::VROverlayError_None)
        return;

    // The menu's transform is scaled to the window's shape, the notice's must not be.
    float scale[3];
    for (int column = 0; column < 3; ++column)
    {
        scale[column] = sqrtf(transform.m[0][column] * transform.m[0][column] + transform.m[1][column] * transform.m[1][column]
            + transform.m[2][column] * transform.m[2][column]);
        if (scale[column] <= 0)
            return;
        for (int row = 0; row < 3; ++row)
            transform.m[row][column] /= scale[column];
    }
    const float menuHeight = menuWidth * scale[1] * m_RenderHeight / m_RenderWidth;
    const float up = menuHeight / 2 + kNotice_WidthInMeters * kNotice_Height / kNotice_Width / 2 + 0.05f, forward = 0.05f;
    for (int row = 0; row < 3; ++row)
        transform.m[row][3] += transform.m[row][1] * up + transform.m[row][2] * forward;
    m_Overlay->SetOverlayTransformAbsolute(m_NoticeHandle, origin, &transform);
}

// Every frame. With the menu, until it was open for kNotice_Seconds; once per game start.
void VR::UpdateNotice(bool menuVisible)
{
    if (!m_Game->m_UntestedGameVersion || m_NoticeDone)
        return;
    if (m_NoticeHandle == vr::k_ulOverlayHandleInvalid)
    {
        if (!menuVisible)
            return;
        if (!CreateNotice())
        {
            m_NoticeDone = true;
            return;
        }
    }
    const auto now = std::chrono::steady_clock::now();
    if (menuVisible)
    {
        // A frame that takes long, e.g. while a map loads, isn't time to read.
        m_NoticeSeconds += (std::min)(0.1f, std::chrono::duration<float>(now - m_NoticeLast).count());
        PlaceNotice();
        m_Overlay->ShowOverlay(m_NoticeHandle);
    }
    else
        m_Overlay->HideOverlay(m_NoticeHandle);
    m_NoticeLast = now;
    if (m_NoticeSeconds >= kNotice_Seconds)
    {
        m_Overlay->DestroyOverlay(m_NoticeHandle);
        m_NoticeHandle = vr::k_ulOverlayHandleInvalid;
        m_NoticeDone = true;
    }
}
