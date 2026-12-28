// The eyes to SteamVR in a thread of their own. SteamVR under Linux needs them finished when Submit
// is called (stale frames otherwise, 74b7ecb), so the game's thread used to wait for the GPU in every
// Present: CPU and GPU worked one after the other (with portals 12.5 ms, over the 11.1 ms of 90 Hz).
// Now the game's thread hands the frame over and renders on; the submit thread waits for the GPU
// to finish the eyes, submits them and gets the poses for the next frame (WaitGetPoses). Two sets
// of textures take turns: the next frame renders into the other one.
// The game's thread waits for those poses before it renders the eyes (Hooks::dRenderView), unless
// RenderAhead: then it renders with the newest poses there are and SteamVR gets the pose they were
// rendered with; more frames per second, one frame more latency.
#include "vr.h"
#include "game.h"
#include <Windows.h>
#include <d3d9_vr.h>
#include <cstring>
#include <iostream>

void VR::SelectFrameSet(int set)
{
    m_FrameSet = set;
    const FrameTextures &textures = m_FrameTextures[set];
    m_LeftEyeTexture = textures.left;
    m_RightEyeTexture = textures.right;
    m_HUDTexture = textures.hud;
    m_D9LeftEyeSurface = textures.d9Left;
    m_D9RightEyeSurface = textures.d9Right;
    m_D9HUDSurface = textures.d9Hud;
}

void VR::HandOffFrame()
{
    FrameTextures &textures = m_FrameTextures[m_FrameSet];
    FrameSubmitJob job;
    job.set = m_FrameSet;
    job.bounds[0] = m_TextureBounds[0];
    job.bounds[1] = m_TextureBounds[1];
    job.hud = TakeHud(job.hudBounds);
    job.partner = TakePartnerView(job.partnerBounds);
    if (m_RenderAhead)
    {
        job.withPose = true;
        job.pose = m_Poses[vr::k_unTrackedDeviceIndex_Hmd].mDeviceToAbsoluteTracking;
    }

    textures.submitted[0] = textures.d9Left;
    textures.submitted[1] = textures.d9Right;
    textures.submitted[2] = job.hud || job.partner ? textures.d9Hud : nullptr;
    g_D3DVR9->PrepareSubmit(textures.submitted, 3);
    textures.submitLayout = true;

    if (!m_SubmitThread.joinable())
        m_SubmitThread = std::thread(&VR::SubmitThread, this);
    {
        // Only one frame ahead: the frame before has been handed to SteamVR then, its set is free.
        std::unique_lock<std::mutex> lock(m_SubmitMutex);
        m_SubmitCond.wait(lock, [this] { return !m_SubmitPending && !m_SubmitBusy; });
        m_SubmitJob = job;
        m_SubmitPending = true;
    }
    m_SubmitCond.notify_all();

    const int next = 1 - m_FrameSet;
    FrameTextures &other = m_FrameTextures[next];
    if (other.submitLayout)
    {
        g_D3DVR9->RestoreLayout(other.submitted, 3);
        other.submitLayout = false;
    }
    SelectFrameSet(next);
}

void VR::SubmitThread()
{
    for (;;)
    {
        FrameSubmitJob job;
        {
            std::unique_lock<std::mutex> lock(m_SubmitMutex);
            m_SubmitCond.wait(lock, [this] { return m_SubmitPending || m_SubmitStop; });
            if (m_SubmitStop)
                return;
            job = m_SubmitJob;
            m_SubmitPending = false;
            m_SubmitBusy = true;
        }

        const FrameTextures &textures = m_FrameTextures[job.set];
        g_D3DVR9->LockSubmit(textures.submitted, 3);
        const SharedTextureHolder *eyes[2] = {&textures.vkLeft, &textures.vkRight};
        for (int eye = 0; eye < 2; eye++)
        {
            vr::VRTextureWithPose_t texture;
            static_cast<vr::Texture_t &>(texture) = eyes[eye]->m_VRTexture;
            texture.mDeviceToAbsoluteTracking = job.pose;
            vr::VRCompositor()->Submit(eye == 0 ? vr::Eye_Left : vr::Eye_Right, &texture, &job.bounds[eye],
                job.withPose ? vr::Submit_TextureWithPose : vr::Submit_Default);
        }
        ShowHud(job.hud ? &textures.vkHud.m_VRTexture : nullptr, job.hudBounds);
        ShowPartnerView(job.partner ? &textures.vkHud.m_VRTexture : nullptr, job.partnerBounds);
        g_D3DVR9->UnlockSubmit();

        vr::TrackedDevicePose_t poses[vr::k_unMaxTrackedDeviceCount];
        WaitGetPoses(poses);
        {
            std::lock_guard<std::mutex> lock(m_SubmitMutex);
            memcpy(m_SubmitPoses, poses, sizeof(poses));
            ++m_SubmitPosesSerial;
            m_SubmitBusy = false;
        }
        m_SubmitCond.notify_all();
    }
}

bool VR::TakeNewPoses(bool wait)
{
    std::unique_lock<std::mutex> lock(m_SubmitMutex);
    if (wait)
        m_SubmitCond.wait(lock, [this] { return m_SubmitPosesSerial != m_TakenPosesSerial || (!m_SubmitPending && !m_SubmitBusy); });
    if (m_SubmitPosesSerial == m_TakenPosesSerial)
        return false;
    memcpy(m_Poses, m_SubmitPoses, sizeof(m_Poses));
    m_TakenPosesSerial = m_SubmitPosesSerial;
    return true;
}

// SteamVR uses the Vulkan queue of the eye textures in WaitGetPoses too: while the game rendered
// meanwhile (RenderAhead) on the same queue, NVIDIA reported a corrupted command stream and the
// game and SteamVR hung. dxvk gives SteamVR a queue of its own (dxvk-patches/0013); locked here
// only where it has to share dxvk's (graphics family with a single queue).
void VR::WaitGetPoses(vr::TrackedDevicePose_t *poses)
{
    if (g_D3DVR9)
        g_D3DVR9->LockQueue();
    vr::VRCompositor()->WaitGetPoses(poses, vr::k_unMaxTrackedDeviceCount, NULL, 0);
    if (g_D3DVR9)
        g_D3DVR9->UnlockQueue();
}

void VR::FinishSubmits()
{
    {
        std::unique_lock<std::mutex> lock(m_SubmitMutex);
        m_SubmitCond.wait(lock, [this] { return !m_SubmitPending && !m_SubmitBusy; });
    }
    for (FrameTextures &textures : m_FrameTextures)
    {
        if (textures.submitLayout && g_D3DVR9)
            g_D3DVR9->RestoreLayout(textures.submitted, 3);
        textures.submitLayout = false;
    }
}

void VR::StopSubmitThread()
{
    if (!m_SubmitThread.joinable())
        return;
    {
        std::lock_guard<std::mutex> lock(m_SubmitMutex);
        m_SubmitStop = true;
    }
    m_SubmitCond.notify_all();
    m_SubmitThread.join();
}
