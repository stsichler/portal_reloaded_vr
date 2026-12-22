// Comfort vignette: darkens the edge of the view against nausea while walking with the stick,
// turning smoothly or turning upright after a portal. Taken over from Portal: Revolution VR
// (11a7610, 4a5dc3f, 3090969).
#include "vr.h"
#include "log.h"
#include "sdk.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <vector>

// Fixed to the head, its edge outside the view. Fades only with its alpha, so no shaders.
void VR::CreateVignette()
{
    constexpr float distance = 2.0f; // meters; further away the eyes disagree less about its center

    m_Overlay->CreateOverlay("VignetteOverlayKey", "VignetteOverlay", &m_VignetteHandle);

    const vr::HmdMatrix34_t inFront =
    {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, -distance
    };
    std::cout << "[VR] vignette transform: " << m_Overlay->GetOverlayErrorNameFromEnum(
        m_Overlay->SetOverlayTransformTrackedDeviceRelative(m_VignetteHandle, vr::k_unTrackedDeviceIndex_Hmd, &inFront)) << "\n";

    const float tanHalfFov = tanf(DEG2RAD(m_Fov) / 2);
    m_VignetteTanHalfWidth = 1.2f * (std::max)(tanHalfFov, tanHalfFov / m_Aspect);
    m_Overlay->SetOverlayWidthInMeters(m_VignetteHandle, 2 * distance * m_VignetteTanHalfWidth);

    // Same order and distance would sort by distance only; the aim dot has to stay visible.
    m_Overlay->SetOverlaySortOrder(m_AimDotHandle, 1);
}

// Black with a soft round opening: clear up to the angle from the center of the view, opaque from
// softAngle further out.
void VR::DrawVignette(float clearAngle)
{
    constexpr int size = 256; // OpenVR limits the data of SetOverlayRaw
    constexpr float softAngle = 16;

    const float clearRadius = tanf(DEG2RAD(clearAngle)) / m_VignetteTanHalfWidth;
    const float opaqueRadius = tanf(DEG2RAD(clearAngle + softAngle)) / m_VignetteTanHalfWidth;
    std::vector<uint8_t> pixels(size * size * 4);
    for (int y = 0; y < size; ++y)
    {
        for (int x = 0; x < size; ++x)
        {
            const float dx = (x + 0.5f) * 2 / size - 1, dy = (y + 0.5f) * 2 / size - 1;
            const float t = std::clamp((sqrtf(dx * dx + dy * dy) - clearRadius) / (opaqueRadius - clearRadius), 0.0f, 1.0f);
            pixels[(y * size + x) * 4 + 3] = static_cast<uint8_t>(255 * t * t * (3 - 2 * t));
        }
    }

    const vr::EVROverlayError error = m_Overlay->SetOverlayRaw(m_VignetteHandle, pixels.data(), size, size, 4);
    std::cout << "[VR] vignette clear up to " << clearAngle << " degrees: " << m_Overlay->GetOverlayErrorNameFromEnum(error) << "\n";
    m_VignetteDrawnAngle = clearAngle;
}

// Once per frame in the game. walkedDistance: how far the view moved with the stick or keyboard.
void VR::UpdateVignette(float walkedDistance)
{
    constexpr float fullSpeed = 120; // units per second, estimated; walking is up to 175
    constexpr float fullTurnRate = 60; // degrees per second, estimated; the stick turns up to 150
    constexpr float fullTilt = 20; // degrees, estimated
    constexpr float fadeInSeconds = 0.15f, fadeOutSeconds = 0.4f;

    const auto now = std::chrono::steady_clock::now();
    const float seconds = std::chrono::duration<float>(now - m_VignetteTime).count();
    m_VignetteTime = now;

    const float walking = std::clamp(walkedDistance / (std::max)(seconds, 0.001f) / fullSpeed, 0.0f, 1.0f);
    const float turning = (std::min)(1.0f, m_SmoothTurnRate / fullTurnRate);
    const float target = (std::max)(walking * m_VignetteWalking, turning * m_VignetteTurning);
    m_VignetteMoving = target > m_VignetteMoving
        ? (std::min)(target, m_VignetteMoving + seconds / fadeInSeconds)
        : (std::max)(target, m_VignetteMoving - seconds / fadeOutSeconds);

    // Straight from the tilt left, without a fade: it's gone again within a fraction of a second.
    const float tilt = (std::min)(1.0f, (std::max)(std::abs(m_RotationOffset.x), std::abs(m_RotationOffset.z)) / fullTilt);

    const float alpha = (std::max)(m_VignetteMoving, tilt * m_VignetteAfterPortal);
    if (alpha <= 0.001f)
        return HideVignette();
    if (alpha == m_VignetteAlpha)
        return;

    m_Overlay->SetOverlayAlpha(m_VignetteHandle, alpha);
    if (m_VignetteAlpha == 0)
    {
        // The config can change while the game runs.
        const float clearAngle = std::clamp(m_VignetteClearAngle, 0.0f, 70.0f);
        if (clearAngle != m_VignetteDrawnAngle)
            DrawVignette(clearAngle);
        m_Overlay->ShowOverlay(m_VignetteHandle);
        m_VignetteShownAt = now;
        m_VignettePeak = 0;
    }
    m_VignetteAlpha = alpha;
    m_VignettePeak = (std::max)(m_VignettePeak, alpha);
}

void VR::HideVignette()
{
    m_VignetteMoving = 0;
    if (m_VignetteAlpha == 0 || m_VignetteHandle == vr::k_ulOverlayHandleInvalid)
        return;

    m_Overlay->HideOverlay(m_VignetteHandle);
    m_VignetteAlpha = 0;
    static LogLimit limit(10);
    if (VerboseLog() && limit.Take())
        std::cout << "[VR] vignette for " << std::chrono::duration<float>(std::chrono::steady_clock::now() - m_VignetteShownAt).count()
                  << " s, up to " << m_VignettePeak << limit.More() << "\n";
}
