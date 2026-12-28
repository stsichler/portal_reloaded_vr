#include "partner_view.h"
#include "game.h"
#include "hooks.h"
#include "log.h"
#include "sdk.h"
#include "vr.h"
#include <iostream>

namespace
{
    // IVEngineClient (engine.dll) GetActiveSplitScreenPlayerSlot: 0 for the player's own view, 1 for
    // the partner's. The game asks it e.g. in C_BasePlayer::GetLocalPlayer (client.dll rva 0x8db90:
    // 55 8B EC 8B 45 08 83 F8 FF 75 ? 8B 0D ? ? ? ? 8B 01 8B 90 FC 01 00 00 FF D2).
    constexpr int kEngineClient_GetActiveSlot = 0x1fc / 4;

    constexpr float kPicture_Fov = 90; // horizontal, degrees; the game's 120 looks distorted
}

bool PartnerView::Render(void *viewRender, const CViewSetup &setup, const CViewSetup &hudViewSetup, int clearFlags, int whatToDraw)
{
    void *engine = Hooks::m_Game->m_EngineClient;
    if ((*reinterpret_cast<int(__thiscall ***)(void *)>(engine))[kEngineClient_GetActiveSlot](engine) == 0)
        return false;

    VR *vr = Hooks::m_VR;
    if (!vr->m_PartnerTexture)
        return true;

    CViewSetup view = setup, hud = hudViewSetup;
    view.fovViewmodel = kPicture_Fov;
    for (CViewSetup *v : { &view, &hud })
    {
        v->x = v->y = 0;
        v->width = v->m_nUnscaledWidth = kPicture_Width;
        v->height = v->m_nUnscaledHeight = kPicture_Height;
        v->m_flAspectRatio = (float)kPicture_Width / kPicture_Height;
        v->fov = kPicture_Fov;
    }

    IMaterialSystem *materials = Hooks::m_Game->m_MaterialSystem;
    IMatRenderContext *context = materials->GetRenderContext();
    context->SetRenderTarget(vr->m_PartnerTexture);
    context->Release();
    Hooks::hkRenderView.fOriginal(viewRender, view, hud, clearFlags, whatToDraw & ~RENDERVIEW_DRAWHUD);
    vr->CopyPartnerView(); // sets the render target back

    static LogLimit limit(1);
    if (limit.Take())
        std::cout << "[Partner] the partner's view is shown\n";
    return true;
}
