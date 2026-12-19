// AimMode 1: a dot where the shot would land, as an OpenVR overlay. The game's crosshair can't be
// used: it's part of the HUD, which isn't shown in the headset. Taken over from Portal: Revolution
// VR (09b13d8, 4a98af4).
#include "vr.h"
#include "game.h"
#include "sdk.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <vector>

namespace
{
    constexpr int kAimMode_Dot = 1;
    constexpr float kDot_Alpha = 0.4f;
    constexpr float kDot_WidthPerMeter = 0.006f; // about 0.35 degrees
    constexpr float kDot_MaxDistance = 100.0f; // meters; no difference for the eyes beyond that

    // The gun as a cylinder from the muzzle to the model's origin in the hand, radius in game units.
    constexpr float kGun_Radius = 4.5f;
    constexpr int kGun_Samples = 8;

    float Dot(const Vector &a, const Vector &b)
    {
        return a.x * b.x + a.y * b.y + a.z * b.z;
    }
}

// A white dot with a dark edge, visible on any background.
void VR::CreateAimDot()
{
    constexpr int size = 32;
    constexpr float pixel = 2.0f / size;
    std::vector<uint8_t> pixels(size * size * 4);
    for (int y = 0; y < size; ++y)
    {
        for (int x = 0; x < size; ++x)
        {
            const float dx = (x + 0.5f) * pixel - 1, dy = (y + 0.5f) * pixel - 1;
            const float radius = sqrtf(dx * dx + dy * dy);
            uint8_t *rgba = &pixels[(y * size + x) * 4];
            rgba[0] = rgba[1] = rgba[2] = static_cast<uint8_t>(255 * std::clamp((0.7f - radius) / pixel + 0.5f, 0.0f, 1.0f));
            rgba[3] = static_cast<uint8_t>(255 * std::clamp((0.95f - radius) / pixel + 0.5f, 0.0f, 1.0f));
        }
    }

    m_Overlay->CreateOverlay("AimDotOverlayKey", "AimDotOverlay", &m_AimDotHandle);
    m_Overlay->SetOverlayAlpha(m_AimDotHandle, kDot_Alpha);
    const vr::EVROverlayError error = m_Overlay->SetOverlayRaw(m_AimDotHandle, pixels.data(), size, size, 4);
    std::cout << "[VR] aim dot overlay: " << m_Overlay->GetOverlayErrorNameFromEnum(error) << "\n";
}

void VR::HideAimDot()
{
    if (m_AimDotHandle != vr::k_ulOverlayHandleInvalid)
        m_Overlay->HideOverlay(m_AimDotHandle);
}

// Shows the dot at m_AimPos, seen from the view of this frame (viewOrigin, the middle between the
// eyes): always the same size to the eye, turned towards it. As an overlay it's in front of
// everything, so it's hidden where the gun is in front of it. Under the same rule as the laser:
// only with a portal gun whose crosshair the game would show.
void VR::UpdateAimDot(const Vector &viewOrigin)
{
    if (m_AimDotHandle == vr::k_ulOverlayHandleInvalid)
        return;

    // Not while the shot starts at the eyes (UpdateShotStart): seen from the muzzle it would mislead.
    // Not while carrying (m_GunCarrying).
    bool show = m_AimMode == kAimMode_Dot && m_DrawCrosshair && !m_ShotFromEyes && !m_GunCarrying;
    if (show)
    {
        auto player = reinterpret_cast<uintptr_t *>(m_Game->GetClientEntity(m_Game->m_EngineClient->GetLocalPlayer()));
        // GetActiveWeapon, as for the laser (UpdateTracking).
        show = player && (*reinterpret_cast<int(__thiscall **)(void *)>(*player + 968))(player);
    }
    if (show)
    {
        // Whether the gun is on the line from the eyes to the aim point.
        Vector line = m_AimPos - viewOrigin;
        const float length = sqrtf(Dot(line, line));
        if (length >= 1.0f)
        {
            line = line * (1.0f / length);
            const Vector muzzle = GetMuzzle(m_SetupOrigin);
            const Vector grip = GetRecommendedViewmodelAbsPos(m_SetupOrigin);
            for (int i = 0; i <= kGun_Samples && show; ++i)
            {
                const Vector along = muzzle + (grip - muzzle) * (static_cast<float>(i) / kGun_Samples);
                const Vector toGun = along - viewOrigin;
                const float ahead = Dot(toGun, line);
                show = !(ahead > 0 && Dot(toGun, toGun) - ahead * ahead < kGun_Radius * kGun_Radius);
            }
        }
    }

    const vr::TrackedDevicePose_t &hmdPose = m_Poses[vr::k_unTrackedDeviceIndex_Hmd];
    const Vector delta = m_AimPos - viewOrigin;
    // From the eyes in meters, head coordinates: x right, y up, z backward.
    const float offset[3] = { Dot(delta, m_HmdRight) / m_VRScale, Dot(delta, m_HmdUp) / m_VRScale, -Dot(delta, m_HmdForward) / m_VRScale };
    const float length = sqrtf(offset[0] * offset[0] + offset[1] * offset[1] + offset[2] * offset[2]);
    if (!show || !hmdPose.bPoseIsValid || length < 0.001f)
        return HideAimDot();

    const float distance = (std::min)(length, kDot_MaxDistance);
    const float z[3] = { -offset[0] / length, -offset[1] / length, -offset[2] / length };
    const float flat = sqrtf(z[0] * z[0] + z[2] * z[2]);
    const float x[3] = { flat > 0.001f ? z[2] / flat : 1.0f, 0.0f, flat > 0.001f ? -z[0] / flat : 0.0f };
    const float y[3] = { z[1] * x[2] - z[2] * x[1], z[2] * x[0] - z[0] * x[2], z[0] * x[1] - z[1] * x[0] };
    const float position[3] = { -z[0] * distance, -z[1] * distance, m_EyeZ - z[2] * distance };

    // Head pose * dot in the head
    const vr::HmdMatrix34_t &head = hmdPose.mDeviceToAbsoluteTracking;
    vr::HmdMatrix34_t transform;
    const float *columns[4] = { x, y, z, position };
    for (int row = 0; row < 3; ++row)
    {
        for (int column = 0; column < 4; ++column)
        {
            const float *c = columns[column];
            transform.m[row][column] = head.m[row][0] * c[0] + head.m[row][1] * c[1] + head.m[row][2] * c[2];
        }
        transform.m[row][3] += head.m[row][3];
    }

    m_Overlay->SetOverlayTransformAbsolute(m_AimDotHandle, vr::VRCompositor()->GetTrackingSpace(), &transform);
    m_Overlay->SetOverlayWidthInMeters(m_AimDotHandle, distance * kDot_WidthPerMeter);
    m_Overlay->ShowOverlay(m_AimDotHandle);
}
