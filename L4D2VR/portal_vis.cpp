// Test aid (L4D2VR_TRACE_PORTALVIS=1) for portals that show their wall for a frame on one eye:
// per portal and eye, whether the main view (recursion depth 0) drew the view through it. Logged
// when that changes, with where the eye is relative to the portal. States:
//   skip    neither function below was called for it (filtered out before: not drawn, PVS, no
//           linked portal)
//   cull    ShouldUpdatePortalView_BasedOnView said no (behind its plane, or its corners outside
//           the view)
//   pass    it said yes, but the view through it wasn't rendered
//   render  RenderPortalViewToBackBuffer was called
#include "portal_vis.h"
#include "sigscanner.h"
#include "MinHook.h"
#include <Windows.h>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <iterator>

namespace
{
    // client.dll of Portal Reloaded (PE timestamp 2021-03-02), rvas as found there.
    //
    // CPortalRender::DrawPortalsUsingStencils(CViewRender *), rva 0x2bab20, ret 4; VPROF
    // "CPortalRender::DrawPortalsUsingStencils". The fast path (r_portal_fastpath); without it,
    // it calls the old one (rva 0x2b9b80). Called by the view's scene drawing at rva 0x1ecf7c
    // with ecx = g_pPortalRender ([client+0x93d880]).
    const char *const kDrawPortals = "55 8B EC 81 EC D0 02 00 00 53 8B D9";
    constexpr int kDrawPortals_Rva = 0x2bab20;
    // CPortalRenderable_FlatBasic::ShouldUpdatePortalView_BasedOnView(const CViewSetup &,
    // const CUtlVector<VPlane> &frustum), vtable [11], rva 0x2bf0e0, ret 8: false without linked
    // portal; true at depth 0 if the view is nearer to its centre than +0x2a0; false if the view
    // isn't in front of its plane; else whether its corners (+0x224, 4) are in the frustum.
    const char *const kShouldUpdate = "55 8B EC 83 EC 10 53 56 8B F1 83 BE 58 02 00 00 00 57 89 75 FC 75 0E";
    constexpr int kShouldUpdate_Rva = 0x2bf0e0;
    // CPortalRenderable_FlatBasic::RenderPortalViewToBackBuffer(CViewRender *, const CViewSetup &),
    // vtable [4], rva 0x2c0620, ret 8; VPROF counter "PortalRenders".
    const char *const kRenderView = "55 8B EC 81 EC 14 05 00 00 83 B9 58 02 00 00 00";
    constexpr int kRenderView_Rva = 0x2c0620;

    // CPortalRender: recursion depth; all portal renderables (CUtlVector: elements, count).
    constexpr int kRender_Depth = 0xba0, kRender_Portals = 0xc10, kRender_PortalCount = 0xc1c;
    // CPortalRenderable_FlatBasic (entity + 0xdb8): corners (4 vectors), plane distance, linked
    // portal, centre, normal (forward), the distance within which the view is always updated.
    constexpr int kPortal_Corners = 0x224, kPortal_PlaneDist = 0x254, kPortal_Linked = 0x258;
    constexpr int kPortal_Origin = 0x25c, kPortal_Forward = 0x268, kPortal_NearRadius = 0x2a0;

    enum State : uint8_t { kSkip, kCull, kPass, kRender };
    const char *const kStateNames[] = { "skip", "cull", "pass", "render" };

    struct Portal
    {
        const uint8_t *renderable = nullptr;
        State now = kSkip;            // in the current pass
        State last[2] = { kSkip, kSkip };
        bool seen[2] = {};
    };
    Portal g_Portals[32];
    int g_PortalCount = 0;

    bool g_Enabled = false;
    int g_Eye = -1;
    float g_Origin[3] = {};
    unsigned g_Frame = 0;
    const uint8_t *g_PortalRender = nullptr; // while the main view draws its portals
    uintptr_t g_Client = 0;

    using tDrawPortals = bool(__thiscall *)(void *thisptr, void *viewRender);
    using tShouldUpdate = bool(__thiscall *)(void *thisptr, const void *view, const void *frustum);
    using tRenderView = void(__thiscall *)(void *thisptr, void *viewRender, const void *view);
    tDrawPortals oDrawPortals = nullptr;
    tShouldUpdate oShouldUpdate = nullptr;
    tRenderView oRenderView = nullptr;

    template <typename T> T At(const uint8_t *p, int offset) { return *reinterpret_cast<const T *>(p + offset); }
    const float *Vec(const uint8_t *p, int offset) { return reinterpret_cast<const float *>(p + offset); }
    float Dot(const float *a, const float *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

    Portal *Find(const uint8_t *renderable)
    {
        for (int i = 0; i < g_PortalCount; ++i)
            if (g_Portals[i].renderable == renderable)
                return &g_Portals[i];
        if (g_PortalCount == (int)std::size(g_Portals))
            return nullptr;
        Portal &portal = g_Portals[g_PortalCount++];
        portal.renderable = renderable;
        const float *o = Vec(renderable, kPortal_Origin), *f = Vec(renderable, kPortal_Forward);
        char line[256];
        snprintf(line, sizeof(line), "[PortalVis] portal %d: %p vtable rva 0x%x, centre %.1f,%.1f,%.1f normal %.2f,%.2f,%.2f, near radius %.1f\n",
                 g_PortalCount - 1, renderable, unsigned(At<uintptr_t>(renderable, 0) - g_Client), o[0], o[1], o[2],
                 f[0], f[1], f[2], At<float>(renderable, kPortal_NearRadius));
        std::cout << line;
        return &portal;
    }

    // Where the eye is: distance in front of the plane, whether its projection is within the
    // corners, distance to the centre.
    void Describe(const uint8_t *r, const float *eye, char *out, size_t size)
    {
        const float *f = Vec(r, kPortal_Forward), *o = Vec(r, kPortal_Origin);
        const float front = Dot(f, eye) - At<float>(r, kPortal_PlaneDist);
        int positive = 0, negative = 0;
        for (int i = 0; i < 4; ++i)
        {
            const float *a = Vec(r, kPortal_Corners + 12 * i), *b = Vec(r, kPortal_Corners + 12 * ((i + 1) % 4));
            const float edge[3] = { b[0] - a[0], b[1] - a[1], b[2] - a[2] };
            const float to[3] = { eye[0] - a[0], eye[1] - a[1], eye[2] - a[2] };
            const float cross[3] = { edge[1] * to[2] - edge[2] * to[1], edge[2] * to[0] - edge[0] * to[2],
                                     edge[0] * to[1] - edge[1] * to[0] };
            (Dot(cross, f) >= 0 ? positive : negative)++;
        }
        const float d[3] = { eye[0] - o[0], eye[1] - o[1], eye[2] - o[2] };
        snprintf(out, size, "front %.2f within %d centre %.1f linked %d eye %.2f,%.2f,%.2f", front,
                 positive == 4 || negative == 4 ? 1 : 0, std::sqrt(Dot(d, d)), At<void *>(r, kPortal_Linked) ? 1 : 0,
                 eye[0], eye[1], eye[2]);
    }

    bool __fastcall hkDrawPortals(void *thisptr, void *, void *viewRender)
    {
        const uint8_t *render = static_cast<const uint8_t *>(thisptr);
        if (g_Eye < 0 || At<int>(render, kRender_Depth) != 0)
            return oDrawPortals(thisptr, viewRender);
        for (int i = 0; i < g_PortalCount; ++i)
            g_Portals[i].now = kSkip;
        g_PortalRender = render;
        const bool result = oDrawPortals(thisptr, viewRender);
        g_PortalRender = nullptr;

        const uint8_t *const *portals = At<const uint8_t *const *>(render, kRender_Portals);
        const int count = At<int>(render, kRender_PortalCount);
        for (int i = 0; i < count && portals; ++i)
        {
            Portal *portal = Find(portals[i]);
            if (!portal)
                continue;
            State &last = portal->last[g_Eye];
            if (portal->seen[g_Eye] && last == portal->now)
                continue;
            char where[192], line[320];
            Describe(portal->renderable, g_Origin, where, sizeof(where));
            snprintf(line, sizeof(line), "[PortalVis] frame %u %s portal %d: %s -> %s, %s\n", g_Frame, g_Eye ? "right" : "left",
                     int(portal - g_Portals), portal->seen[g_Eye] ? kStateNames[last] : "-", kStateNames[portal->now], where);
            std::cout << line;
            last = portal->now;
            portal->seen[g_Eye] = true;
        }
        return result;
    }

    bool __fastcall hkShouldUpdate(void *thisptr, void *, const void *view, const void *frustum)
    {
        const bool result = oShouldUpdate(thisptr, view, frustum);
        if (g_PortalRender && At<int>(g_PortalRender, kRender_Depth) == 0)
            if (Portal *portal = Find(static_cast<const uint8_t *>(thisptr)))
                if (portal->now < kPass)
                    portal->now = result ? kPass : kCull;
        return result;
    }

    void __fastcall hkRenderView(void *thisptr, void *, void *viewRender, const void *view)
    {
        if (g_PortalRender && At<int>(g_PortalRender, kRender_Depth) == 0)
            if (Portal *portal = Find(static_cast<const uint8_t *>(thisptr)))
                portal->now = kRender;
        oRenderView(thisptr, viewRender, view);
    }

    void *Function(const char *name, const char *signature, int rva)
    {
        const int found = SigScanner::VerifyOffset("client.dll", rva, signature);
        if (found < 0)
        {
            std::cout << "[PortalVis] " << name << (found == -2 ? " not unique" : " not found") << "\n";
            return nullptr;
        }
        return reinterpret_cast<void *>(g_Client + (found > 0 ? found : rva));
    }

    bool Hook(void *target, void *detour, void **original)
    {
        return target && MH_CreateHook(target, detour, original) == MH_OK && MH_EnableHook(target) == MH_OK;
    }
}

void PortalVis::Install()
{
    char env[8] = {};
    if (GetEnvironmentVariableA("L4D2VR_TRACE_PORTALVIS", env, sizeof(env)) == 0 || atoi(env) == 0)
        return;
    g_Client = reinterpret_cast<uintptr_t>(GetModuleHandleA("client.dll"));
    void *draw = Function("DrawPortalsUsingStencils", kDrawPortals, kDrawPortals_Rva);
    void *should = Function("ShouldUpdatePortalView_BasedOnView", kShouldUpdate, kShouldUpdate_Rva);
    void *render = Function("RenderPortalViewToBackBuffer", kRenderView, kRenderView_Rva);
    g_Enabled = Hook(draw, reinterpret_cast<void *>(&hkDrawPortals), reinterpret_cast<void **>(&oDrawPortals))
        && Hook(should, reinterpret_cast<void *>(&hkShouldUpdate), reinterpret_cast<void **>(&oShouldUpdate))
        && Hook(render, reinterpret_cast<void *>(&hkRenderView), reinterpret_cast<void **>(&oRenderView));
    std::cout << "[PortalVis] " << (g_Enabled ? "tracing portal views per eye" : "not hooked") << "\n";
}

void PortalVis::SetEye(int eye, const float *origin)
{
    if (!g_Enabled)
        return;
    g_Eye = eye;
    if (eye == 0)
        ++g_Frame;
    if (origin)
        for (int i = 0; i < 3; ++i)
            g_Origin[i] = origin[i];
}
