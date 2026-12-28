#pragma once

class CViewSetup;

// The partner's view in coop (+remote_view, held): the game renders it as the view of a second split
// screen player, small in a corner of the window, after the player's own view. In VR it's a flat
// picture where the HUD is, like a monitor (shown by hud.cpp).
namespace PartnerView
{
    constexpr int kPicture_Width = 1280, kPicture_Height = 720;

    // Called by Hooks::dRenderView with what the game renders. True if it was the partner's view,
    // which is then done; the eyes have been rendered before.
    bool Render(void *viewRender, const CViewSetup &setup, const CViewSetup &hudViewSetup, int clearFlags, int whatToDraw);
}
