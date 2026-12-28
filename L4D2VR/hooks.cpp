#include "hooks.h"
#include "buttons.h"
#include "carry.h"
#include "convars.h"
#include "game.h"
#include "gun_hold.h"
#include "hints.h"
#include "log.h"
#include "texture.h"
#include "sdk.h"
#include "sdk_server.h"
#include "vr.h"
#include "offsets.h"
#include "partner_view.h"
#include "player_arms.h"
#include "player_scale.h"
#include "portal_view.h"
#include "portal_vis.h"
#include "roomscale.h"
#include "rumble.h"
#include "video.h"
#include "vr_menu.h"
#include "vtables.h"
#include <iostream>

namespace
{
    // CModAppSystemGroup (engine.dll, vtable rva 0x392b6c, 11 entries; [0] Create uses
    // "CModAppSystemGroup::Create() - Start"). [8] is a jmp (rva 0x224c90) to
    // CAppSystemGroup::Shutdown, rva 0x224770: 56 8B F1 89 35 ? ? ? ? 8B 46 60 57 83 F8 04. Run
    // (rva 0x2251a0) calls it directly after [3] Main, when the main loop has ended, so the
    // function itself is hooked, for the mod's group only (other groups share it).
    constexpr int kModAppSystemGroup_VTableLength = 11, kModAppSystemGroup_Shutdown = 8;
    void **g_ModAppSystemGroupVTable = nullptr;
    using tAppSystemGroupShutdown = void(__thiscall *)(void *thisptr);
    tAppSystemGroupShutdown oAppSystemGroupShutdown = nullptr;

    void __fastcall hkAppSystemGroupShutdown(void *thisptr, void *)
    {
        if (*static_cast<void ***>(thisptr) == g_ModAppSystemGroupVTable && Hooks::m_VR)
            Hooks::m_VR->Shutdown();
        oAppSystemGroupShutdown(thisptr);
    }

    void InstallShutdownHook()
    {
        g_ModAppSystemGroupVTable = VTables::FindChecked("engine.dll", "CModAppSystemGroup", kModAppSystemGroup_VTableLength);
        void *shutdown = g_ModAppSystemGroupVTable ? VTables::FollowJump(g_ModAppSystemGroupVTable[kModAppSystemGroup_Shutdown]) : nullptr;
        if (!shutdown || MH_CreateHook(shutdown, reinterpret_cast<void *>(&hkAppSystemGroupShutdown), reinterpret_cast<void **>(&oAppSystemGroupShutdown)) != MH_OK
            || MH_EnableHook(shutdown) != MH_OK)
            std::cout << "[Hooks] CAppSystemGroup Shutdown not hooked: SteamVR shows the last frame until the game has quit\n";
    }

    // The game's portal indicator in the middle of the HUD: the aim dot replaces it in VR, as in
    // Portal: Revolution VR (2e09e8c); CHudCrosshair already stays hidden (dCHudCrosshair_ShouldDraw).
    // CHUDQuickInfo and CHudPortalCrosshair (client.dll): vgui::Panel subobject at 0x38, its vtable
    // 183 entries (CHUDQuickInfo rva 0x7bb6a4, CHudPortalCrosshair 0x7bd604). [100] Paint, the
    // entry that differs from other HUD elements and uses ScreenWidth() / 2; [60] is
    // ApplySchemeSettings (CHudCrosshair's loads "crosshair_default").
    // CHUDQuickInfo::Paint rva 0x288560: 53 8B DC 83 EC 08 83 E4 F0 83 C4 04 55 8B 6B 04 89 6C 24 04 8B EC 81 EC 48 02 00 00
    // CHudPortalCrosshair::Paint rva 0x29d550: 55 8B EC 83 EC 38 56 8B F1 83 BE 5C 01 00 00 00 0F 84
    constexpr uint32_t kHudElement_Panel = 0x38;
    constexpr int kPanel_VTableLength = 183, kPanel_Paint = 100;
    using tPanelPaint = void(__thiscall *)(void *thisptr);
    tPanelPaint oQuickInfoPaint = nullptr;
    tPanelPaint oPortalCrosshairPaint = nullptr;

    void __fastcall hkQuickInfoPaint(void *thisptr, void *)
    {
        if (!Hooks::m_HudPainting)
            oQuickInfoPaint(thisptr);
    }

    void __fastcall hkPortalCrosshairPaint(void *thisptr, void *)
    {
        if (!Hooks::m_HudPainting)
            oPortalCrosshairPaint(thisptr);
    }

    void InstallPanelPaintHook(const char *className, void *hook, tPanelPaint &original)
    {
        void **vtable = VTables::FindChecked("client.dll", className, kPanel_VTableLength, kHudElement_Panel);
        void *paint = vtable ? vtable[kPanel_Paint] : nullptr;
        if (!paint || MH_CreateHook(paint, hook, reinterpret_cast<void **>(&original)) != MH_OK || MH_EnableHook(paint) != MH_OK)
            std::cout << "[Hooks] " << className << " Paint not hooked: it shows on the HUD overlay\n";
    }
}

Hooks::Hooks(Game *game)
{
	if (MH_Initialize() != MH_OK)
	{
		Game::errorMsg("Failed to init MinHook");
	}

	m_Game = game;
	m_VR = m_Game->m_VR;

	m_PushHUDStep = -999;
	m_PushedHud = true;

	initSourceHooks();
	Rumble::Install();
	Video::Install();
	Hints::Install();
	PortalVis::Install();
	PlayerScale::Install();
	PlayerArms::Install();
	GunHold::Install();
	Buttons::Install();
	Carry::Install();
	InstallShutdownHook();
	InstallPanelPaintHook("CHUDQuickInfo", reinterpret_cast<void *>(&hkQuickInfoPaint), oQuickInfoPaint);
	InstallPanelPaintHook("CHudPortalCrosshair", reinterpret_cast<void *>(&hkPortalCrosshairPaint), oPortalCrosshairPaint);
	VRMenu::Install();

	//hkGetRenderTarget.enableHook();
	hkCalcViewModelView.enableHook();
	hkCalcViewModelLag.enableHook();
	hkAddViewmodelBob.enableHook();
	hkParticleSimulate.enableHook();

	hkProcessUsercmds.enableHook();
	hkReadUsercmd.enableHook();

	//hkWriteUsercmdDeltaToBuffer.enableHook();
	hkWriteUsercmd.enableHook();

	hkCreateMove.enableHook();
	hkEyePosition.enableHook();
	hkRenderView.enableHook();
	hkVgui_Paint.enableHook();


	hkWeapon_ShootPosition.enableHook();
	hkTraceFirePortal.enableHook();
	hkCWeaponPortalgun_FirePortal.enableHook();
	hkPingMenuTarget.enableHook();
	hkEyeVectors.enableHook();
	hkPortalPlayerEyePosition.enableHook();

	hkPlayerPortalled.enableHook();

	//hkComputeError.enableHook();
	hkUpdateObject.enableHook();
	hkUpdateObjectVM.enableHook();
	//hkRotateObject.enableHook();
	hkEyeAngles.enableHook();

	hkGetDefaultFOV.enableHook();
	hkGetFOV.enableHook();
	hkGetViewModelFOV.enableHook();

	hkSetDrawOnlyForSplitScreenUser.enableHook();
	//kClientThink.enableHook();
	hkPrecache.enableHook();
	hkCHudCrosshair_ShouldDraw.enableHook();
}

Hooks::~Hooks()
{
	if (MH_Uninitialize() != MH_OK)
	{
		Game::errorMsg("Failed to uninitialize MinHook");
	}
}


int Hooks::initSourceHooks()
{
	/*LPVOID pGetRenderTargetVFunc = (LPVOID)(m_Game->m_Offsets->GetRenderTarget.address);
	hkGetRenderTarget.createHook(pGetRenderTargetVFunc, &dGetRenderTarget);*/

	LPVOID pRenderViewVFunc = (LPVOID)(m_Game->m_Offsets->RenderView.address);
	hkRenderView.createHook(pRenderViewVFunc, &dRenderView);

	LPVOID calcViewModelViewAddr = (LPVOID)(m_Game->m_Offsets->CalcViewModelView.address);
	hkCalcViewModelView.createHook(calcViewModelViewAddr, &dCalcViewModelView);
	hkCalcViewModelLag.createHook((LPVOID)(m_Game->m_Offsets->CalcViewModelLag.address), &dCalcViewModelLag);
	hkAddViewmodelBob.createHook((LPVOID)(m_Game->m_Offsets->AddViewmodelBob.address), &dAddViewmodelBob);
	hkParticleSimulate.createHook((LPVOID)(m_Game->m_Offsets->ParticleSimulate.address), &dParticleSimulate);

	LPVOID ProcessUsercmdsAddr = (LPVOID)(m_Game->m_Offsets->ProcessUsercmds.address);
	hkProcessUsercmds.createHook(ProcessUsercmdsAddr, &dProcessUsercmds);

	LPVOID ReadUserCmdAddr = (LPVOID)(m_Game->m_Offsets->ReadUserCmd.address);
	hkReadUsercmd.createHook(ReadUserCmdAddr, &dReadUsercmd);

	/*LPVOID WriteUsercmdDeltaToBufferAddr = (LPVOID)(m_Game->m_Offsets->WriteUsercmdDeltaToBuffer.address);
	hkWriteUsercmdDeltaToBuffer.createHook(WriteUsercmdDeltaToBufferAddr, &dWriteUsercmdDeltaToBuffer);*/

	LPVOID WriteUsercmdAddr = (LPVOID)(m_Game->m_Offsets->WriteUsercmd.address);
	hkWriteUsercmd.createHook(WriteUsercmdAddr, &dWriteUsercmd);

	/*LPVOID AdjustEngineViewportAddr = (LPVOID)(m_Game->m_Offsets->AdjustEngineViewport.address);
	hkAdjustEngineViewport.createHook(AdjustEngineViewportAddr, &dAdjustEngineViewport);

	LPVOID ViewportAddr = (LPVOID)(m_Game->m_Offsets->Viewport.address);
	hkViewport.createHook(ViewportAddr, &dViewport);

	LPVOID GetViewportAddr = (LPVOID)(m_Game->m_Offsets->GetViewport.address);
	hkGetViewport.createHook(GetViewportAddr, &dGetViewport);*/

	LPVOID EyePositionAddr = (LPVOID)(m_Game->m_Offsets->EyePosition.address);
	hkEyePosition.createHook(EyePositionAddr, &dEyePosition);

	/*LPVOID DrawModelExecuteAddr = (LPVOID)(m_Game->m_Offsets->DrawModelExecute.address);
	hkDrawModelExecute.createHook(DrawModelExecuteAddr, &dDrawModelExecute);*/

	LPVOID PushRenderTargetAddr = (LPVOID)(m_Game->m_Offsets->PushRenderTargetAndViewport.address);
	hkPushRenderTargetAndViewport.createHook(PushRenderTargetAddr, &dPushRenderTargetAndViewport);

	LPVOID PopRenderTargetAddr = (LPVOID)(m_Game->m_Offsets->PopRenderTargetAndViewport.address);
	hkPopRenderTargetAndViewport.createHook(PopRenderTargetAddr, &dPopRenderTargetAndViewport);

	LPVOID VGui_PaintAddr = (LPVOID)(m_Game->m_Offsets->VGui_Paint.address);
	hkVgui_Paint.createHook(VGui_PaintAddr, &dVGui_Paint);

	/*LPVOID IsSplitScreenAddr = (LPVOID)(m_Game->m_Offsets->IsSplitScreen.address);
	hkIsSplitScreen.createHook(IsSplitScreenAddr, &dIsSplitScreen);*/

	LPVOID PrePushRenderTargetAddr = (LPVOID)(m_Game->m_Offsets->PrePushRenderTarget.address);
	hkPrePushRenderTarget.createHook(PrePushRenderTargetAddr, &dPrePushRenderTarget);

	/*LPVOID GetFullScreenTextureAddr = (LPVOID)(m_Game->m_Offsets->GetFullScreenTexture.address);
	hkGetFullScreenTexture.createHook(GetFullScreenTextureAddr, &dGetFullScreenTexture);*/

	LPVOID Weapon_ShootPositionAddr = (LPVOID)(m_Game->m_Offsets->Weapon_ShootPosition.address);
	hkWeapon_ShootPosition.createHook(Weapon_ShootPositionAddr, &dWeapon_ShootPosition);
	
	LPVOID TraceFirePortalAddr = (LPVOID)(m_Game->m_Offsets->TraceFirePortalServer.address);
	hkTraceFirePortal.createHook(TraceFirePortalAddr, &dTraceFirePortal);

	hkCWeaponPortalgun_FirePortal.createHook((LPVOID)m_Game->m_Offsets->CWeaponPortalgun_FirePortal.address, &dCWeaponPortalgun_FirePortal);
	hkPingMenuTarget.createHook((LPVOID)m_Game->m_Offsets->PingMenuTarget.address, &dPingMenuTarget);
	hkEyeVectors.createHook((LPVOID)m_Game->m_Offsets->EyeVectorsClient.address, &dEyeVectors);
	hkPortalPlayerEyePosition.createHook((LPVOID)m_Game->m_Offsets->PortalPlayerEyePositionClient.address, &dPortalPlayerEyePosition);

	// Portalling
	LPVOID PlayerPortalledAddr = (LPVOID)(m_Game->m_Offsets->PlayerPortalled.address);
	hkPlayerPortalled.createHook(PlayerPortalledAddr, &dPlayerPortalled);

	UTIL_Portal_FirstAlongRay = (tUTIL_Portal_FirstAlongRay)m_Game->m_Offsets->UTIL_Portal_FirstAlongRay.address;
	UTIL_Portal_FirstAlongRay_Client = (tUTIL_Portal_FirstAlongRay)m_Game->m_Offsets->UTIL_Portal_FirstAlongRay_Client.address;
	UTIL_IntersectRayWithPortal = (tUTIL_IntersectRayWithPortal)m_Game->m_Offsets->UTIL_IntersectRayWithPortal.address;
	UTIL_Portal_AngleTransform = (tUTIL_Portal_AngleTransform)m_Game->m_Offsets->UTIL_Portal_AngleTransform.address;

	LPVOID CreateMoveAddr = (LPVOID)(m_Game->m_Offsets->CreateMove.address);
	hkCreateMove.createHook(CreateMoveAddr, &dCreateMove);

	// Grababbles
	hkComputeError.createHook((LPVOID)(m_Game->m_Offsets->ComputeError.address), &dComputeError);
	hkUpdateObject.createHook((LPVOID)(m_Game->m_Offsets->UpdateObject.address), &dUpdateObject);
	hkUpdateObjectVM.createHook((LPVOID)(m_Game->m_Offsets->UpdateObjectVM.address), &dUpdateObjectVM);
	hkRotateObject.createHook((LPVOID)(m_Game->m_Offsets->RotateObject.address), &dRotateObject);
	hkEyeAngles.createHook((LPVOID)(m_Game->m_Offsets->EyeAngles.address), &dEyeAngles);

	// Portal Gun VFX
	hkGetDefaultFOV.createHook((LPVOID)(m_Game->m_Offsets->GetDefaultFOV.address), &dGetDefaultFOV);
	hkGetFOV.createHook((LPVOID)(m_Game->m_Offsets->GetFOV.address), &dGetFOV);
	hkGetViewModelFOV.createHook((LPVOID)(m_Game->m_Offsets->GetViewModelFOV.address), &dGetViewModelFOV);
	
	// Laser Pointer
	GetPortalPlayer = (tGetPortalPlayer)m_Game->m_Offsets->GetPortalPlayer.address;
	CreatePingPointer = (tCreatePingPointer)m_Game->m_Offsets->CreatePingPointer.address;
	PrecacheParticleSystem = (tPrecacheParticleSystem)m_Game->m_Offsets->PrecacheParticleSystem.address;
	hkPrecache.createHook((LPVOID)(m_Game->m_Offsets->Precache.address), &dPrecache);
	hkSetDrawOnlyForSplitScreenUser.createHook((LPVOID)m_Game->m_Offsets->SetDrawOnlyForSplitScreenUser.address, &dSetDrawOnlyForSplitScreenUser);
	hkCHudCrosshair_ShouldDraw.createHook((LPVOID)m_Game->m_Offsets->CHudCrosshair_ShouldDraw.address, &dCHudCrosshair_ShouldDraw);

	//
	EntityIndex = (tEntindex)m_Game->m_Offsets->CBaseEntity_entindex.address;
	GetOwner = (tGetOwner)m_Game->m_Offsets->GetOwner.address;
	GetFullScreenTexture = (tGetFullScreenTexture)m_Game->m_Offsets->GetFullScreenTexture.address;
	return 1;
} 

bool __fastcall Hooks::dCHudCrosshair_ShouldDraw(void* ecx, void* edx) {
	bool shouldDraw = hkCHudCrosshair_ShouldDraw.fOriginal(ecx);

	m_VR->m_DrawCrosshair = shouldDraw;

	// The game's crosshair never: AimMode 1 shows the aim dot overlay instead (aim_dot.cpp).
	return false;
}

void __fastcall Hooks::dPrecache(void* ecx, void* edx) {
	hkPrecache.fOriginal(ecx);
	PrecacheParticleSystem("robot_point_beam");
}

void __fastcall Hooks::dClientThink(void* ecx, void* edx) {
	hkClientThink.fOriginal(ecx);
}

void __fastcall Hooks::dSetDrawOnlyForSplitScreenUser(void* ecx, void* edx, int nSlot) {
	hkSetDrawOnlyForSplitScreenUser.fOriginal(ecx, -1);
}

ITexture *__fastcall Hooks::dGetFullScreenTexture()
{
	ITexture *result = hkGetFullScreenTexture.fOriginal();
	return result;
}

ITexture* __fastcall Hooks::dGetRenderTarget(void* ecx, void* edx)
{
	ITexture* result = hkGetRenderTarget.fOriginal(ecx);
	return result;
}

void __fastcall Hooks::dRenderView(void *ecx, void *edx, CViewSetup &setup, CViewSetup &hudViewSetup, int nClearFlags, int whatToDraw)
{
	if (!m_VR->m_CreatedVRTextures) {
		m_VR->CreateVRTextures();
	}

	if (m_Game->m_VguiSurface->IsCursorVisible())
	{
		Roomscale::Reset();
		m_VR->HideAimDot();
		m_VR->HideVignette();
		// The flat view behind the pause menu (shown in the headset) without the gun: it would be at
		// the controller's place in front of that camera, big over the menu.
		hkRenderView.fOriginal(ecx, setup, hudViewSetup, nClearFlags, whatToDraw & ~RENDERVIEW_DRAWVIEWMODEL);
		// Forget the guns seen this frame, as a VR frame does: a map loaded from the pause menu
		// frees them, and the next VR frame would place them again (crash in CalcViewModelView).
		PortalView::EndFrame();
		return;
	}

	if (PartnerView::Render(ecx, setup, hudViewSetup, nClearFlags, whatToDraw))
		return;

	// The poses of the frame came before the particles (dParticleSimulate). Newer ones still (only
	// RenderAhead) for the eyes and the gun; its effects stay as they were simulated.
	if (m_VR->TakeNewPoses(!m_VR->m_RenderAhead))
	{
		m_VR->UpdateTracking();
		PortalView::PlaceViewModelsAgain(m_VR);
	}

	//VPanel* g_pFullscreenRootPanel = *(VPanel**)(m_Game->m_Offsets->g_pFullscreenRootPanel.address);

	IMaterialSystem* matSystem = m_Game->m_MaterialSystem;

	hudViewSetup.width = m_VR->m_RenderWidth;
	hudViewSetup.height = m_VR->m_RenderHeight;
	hudViewSetup.fov = m_VR->m_Fov;
	//hudViewSetup.fovViewmodel = m_VR->m_Fov;
	hudViewSetup.m_flAspectRatio = m_VR->m_Aspect;

	hudViewSetup.m_nUnscaledWidth = m_VR->m_RenderWidth;
	hudViewSetup.m_nUnscaledHeight = m_VR->m_RenderHeight;

	Vector position = setup.origin;

	bool jumped = false;
	if (m_VR->m_ApplyPortalRotationOffset) {
		Vector vec = position - m_VR->m_SetupOrigin;
		float distance = sqrt(vec.x * vec.x + vec.y * vec.y + vec.z * vec.z);

		// Portalling detection: the view has jumped through the portal of the passage (the
		// former distance threshold missed short jumps between portals side by side: the view
		// then stayed turned the wrong way).
		int frames = 0;
		if (PortalView::ViewJumped(position, m_VR->m_SetupOrigin, m_VR->m_PortallingDetectionDistanceThreshold, frames)) {
			m_VR->m_RotationOffset.y += m_VR->m_PortalRotationOffset.y;

			// If enabled, the camera pitch/roll follows the direction of the portal -- might be disorienting
			// for some people:
			if (m_VR->m_ApplyPitchAndRollPortalRotationOffset) {
				m_VR->m_RotationOffset.x += m_VR->m_PortalRotationOffset.x;
				m_VR->m_RotationOffset.z += m_VR->m_PortalRotationOffset.z;
			}

			// At once for all of this frame: the eye positions (head position relative to the
			// center, rotated by m_RotationOffset) and the gun were placed with the former rotation,
			// for one frame off by up to twice the head's distance from the center.
			m_VR->UpdateTracking();
			Roomscale::ThroughPortal(PortalView::PassageMatrix());
			PortalView::PlaceViewModelsAgain(m_VR);
			// Each passage, but endlessly falling through two portals several per second.
			static LogLimit limit(20);
			if (limit.Take())
				std::cout << "[Portal] view jumped " << distance << " units after " << frames << " frame(s), turned by "
					<< m_VR->m_PortalRotationOffset.y << " deg" << limit.More() << "\n";

			m_VR->m_ApplyPortalRotationOffset = false;
			jumped = true;
		}
	}

	const float walked = jumped ? 0 : Roomscale::WalkedDistance(position, m_VR->m_SetupOrigin);
	m_VR->m_SetupOrigin = position;

	// Before the eyes are placed; the gun was placed earlier in the frame and follows the room.
	if (Roomscale::Update(position))
		PortalView::PlaceViewModelsAgain(m_VR);
	m_VR->UpdateAimDot(m_VR->GetViewOrigin(position));
	m_VR->UpdateVignette(walked);

	Vector hmdAngle = m_VR->GetViewAngle();
	QAngle inGameAngle(hmdAngle.x, hmdAngle.y, hmdAngle.z);
	m_Game->m_EngineClient->SetViewAngles(inGameAngle);

	float aspect = setup.m_flAspectRatio;

	setup.x = 0;
	setup.y = 0;
	setup.width = m_VR->m_RenderWidth;
	setup.height = m_VR->m_RenderHeight;
	setup.m_nUnscaledWidth = m_VR->m_RenderWidth;
	setup.m_nUnscaledHeight = m_VR->m_RenderHeight;
	setup.fov = m_VR->m_Fov;
	setup.fovViewmodel = m_VR->m_Fov;
	setup.m_flAspectRatio = m_VR->m_Aspect;
	setup.zNear = 6;
	setup.zNearViewmodel = 2;
	setup.angles = hmdAngle;

	CViewSetup leftEyeView = setup;
	CViewSetup rightEyeView = setup;

	// The HUD is laid out for the window; drawn into the eyes it sat small in a corner. Only the right
	// eye draws it, into the HUD texture (dVGui_Paint), the HUD overlay shows it (hud.cpp).
	const int eyeWhatToDraw = whatToDraw & ~RENDERVIEW_DRAWHUD;

	// An eye through a portal looks from its other side (PortalView::Eye, while it exists).
	auto renderEye = [&](CViewSetup &eyeView, ITexture *target, Vector origin, const char *name, int eyeDraws)
	{
		QAngle angles(setup.angles.x, setup.angles.y, setup.angles.z);
		PortalView::Eye eye(m_Game, position, origin, angles, name);
		eyeView.origin = origin;
		eyeView.angles = Vector(angles.x, angles.y, angles.z);

		IMatRenderContext* rndrContext = matSystem->GetRenderContext();
		rndrContext->SetRenderTarget(target);
		rndrContext->Release();
		const float eyeOrigin[3] = { origin.x, origin.y, origin.z };
		PortalVis::SetEye(name[0] == 'r' ? 1 : 0, eyeOrigin);
		m_HudPass = (eyeDraws & RENDERVIEW_DRAWHUD) != 0;
		hkRenderView.fOriginal(ecx, eyeView, hudViewSetup, nClearFlags, eyeDraws);
		m_HudPass = false;
		PortalVis::SetEye(-1, nullptr);
	};
	PlayerArms::BeginEyes();
	renderEye(leftEyeView, m_VR->m_LeftEyeTexture, m_VR->GetViewOriginLeft(position), "left", eyeWhatToDraw);
	renderEye(rightEyeView, m_VR->m_RightEyeTexture, m_VR->GetViewOriginRight(position), "right", whatToDraw);
	PlayerArms::EndEyes();
	Buttons::Update();
	PortalView::EndFrame();

	m_PushedHud = false;

	IMatRenderContext* rndrContext = matSystem->GetRenderContext();
	rndrContext->SetRenderTarget(NULL);
	rndrContext->Release();

	/*rndrContext = matSystem->GetRenderContext();

	ITexture* fullscreenTxt = rndrContext->GetRenderTarget();

	Rect_t srcRect;
	srcRect.x = setup.x;
	srcRect.y = setup.y;
	srcRect.width = 1920;
	srcRect.height = 1080;

	rndrContext->SetRenderTarget(m_VR->m_RightEyeTexture);
	rndrContext->CopyRenderTargetToTextureEx(fullscreenTxt, 0, &srcRect, &srcRect);

	rndrContext->SetRenderTarget(NULL);
	rndrContext->Release();*/

	if (m_VR->m_RenderWindow) {
		setup.m_flAspectRatio = aspect;

		//setup.width, setup.height
		hkRenderView.fOriginal(ecx, setup, hudViewSetup, nClearFlags, whatToDraw);
	}


	m_VR->m_RenderedNewFrame = true;
}

float Hooks::PendingPortalTurn(QAngle &angles)
{
	if (!m_VR->m_ApplyPortalRotationOffset)
		return 0;
	angles.y += m_VR->m_PortalRotationOffset.y;
	if (m_VR->m_ApplyPitchAndRollPortalRotationOffset) {
		angles.x += m_VR->m_PortalRotationOffset.x;
		angles.z += m_VR->m_PortalRotationOffset.z;
	}
	angles.Normalize();
	return m_VR->m_PortalRotationOffset.y;
}

bool __fastcall Hooks::dCreateMove(void *ecx, void *edx, float flInputSampleTime, CUserCmd *cmd)
{
	if (!cmd->command_number)
		return hkCreateMove.fOriginal(ecx, flInputSampleTime, cmd);

	if (m_VR->m_IsVREnabled)
	{
		cmd->viewangles = m_VR->m_HmdAngAbs;
		// The game turned the player at a portal, the view turns some frames later, when it has
		// jumped through the portal too (dRenderView). Until then the commands already look and
		// walk as after the turn: with the former direction they walked back into the portal, and
		// slowly walking through, the player got stuck in it.
		const float pendingYaw = PendingPortalTurn(cmd->viewangles);

		// Keyboard movement is relative to the view angles (the head). The walk stick walks along
		// WalkYaw (its controller, or the head with HeadOrientedWalking), as in Portal: Revolution VR.
		float forward = cmd->forwardmove, side = cmd->sidemove;
		// A button touched with a hand or the gun: use, aimed at it for this command.
		const float headYaw = cmd->viewangles.y;
		if (Buttons::TakePress(cmd->viewangles))
		{
			cmd->buttons |= IN_USE;
			const float d = DEG2RAD(headYaw - cmd->viewangles.y);
			forward = cmd->forwardmove * cosf(d) + cmd->sidemove * sinf(d);
			side = -cmd->forwardmove * sinf(d) + cmd->sidemove * cosf(d);
		}
		// A host without the mod knows only the view angles. It holds a carried object in front of
		// the eyes along them: they point where the gun hand does. It shoots from the eyes along
		// them: for a shot they point at what the gun aims at.
		else if (!ConVars::ServerReadsHandPose())
		{
			const Vector toAim = m_VR->m_AimPos - m_VR->m_SetupOrigin;
			const bool carrying = Carry::Carrying();
			const bool shot = (cmd->buttons & (IN_ATTACK | IN_ATTACK2)) && VectorLength(toAim) > 1;
			if (carrying || shot)
			{
				if (carrying)
					cmd->viewangles = m_VR->m_RightControllerAngAbs;
				else
					QAngle::VectorAngles(toAim, cmd->viewangles);
				cmd->viewangles.y += pendingYaw;
				cmd->viewangles.Normalize();
				cmd->viewangles.z = 0;
				const float d = DEG2RAD(headYaw - cmd->viewangles.y);
				forward = cmd->forwardmove * cosf(d) + cmd->sidemove * sinf(d);
				side = -cmd->forwardmove * sinf(d) + cmd->sidemove * cosf(d);
			}
		}
		vr::InputAnalogActionData_t analogActionData;
		if (m_VR->GetAnalogActionData(m_VR->m_ActionWalk, analogActionData)) {
			const float stickForward = analogActionData.y * MAX_LINEAR_SPEED, stickSide = analogActionData.x * MAX_LINEAR_SPEED;
			// Source: forward = (cos yaw, sin yaw), right = (sin yaw, -cos yaw).
			const float d = DEG2RAD(m_VR->WalkYaw() + pendingYaw - cmd->viewangles.y);
			forward += stickForward * cosf(d) + stickSide * sinf(d);
			side += -stickForward * sinf(d) + stickSide * cosf(d);

			// We'll only be moving fwd or sideways
			cmd->upmove = 0.0f;
		}

		// The player walks after the head (roomscale.cpp; replaces m_RoomscaleActive, never set).
		Roomscale::Move(cmd->viewangles.y, forward, side);
		cmd->forwardmove = forward;
		cmd->sidemove = side;

		// On a ladder each of these buttons means full speed: a small share of a direction must not
		// set one. A direction sets its button only within about 27 degrees (sidemove > 0 is right).
		cmd->buttons &= ~(IN_FORWARD | IN_BACK | IN_MOVELEFT | IN_MOVERIGHT);
		const bool forwardButton = fabsf(forward) >= 0.5f * fabsf(side);
		const bool sideButton = fabsf(side) >= 0.5f * fabsf(forward);
		if (forwardButton && forward > 0)
			cmd->buttons |= IN_FORWARD;
		else if (forwardButton && forward < 0)
			cmd->buttons |= IN_BACK;
		if (sideButton && side > 0)
			cmd->buttons |= IN_MOVERIGHT;
		else if (sideButton && side < 0)
			cmd->buttons |= IN_MOVELEFT;
	}

	return false;
}

void __fastcall Hooks::dEndFrame(void *ecx, void *edx)
{
	return hkEndFrame.fOriginal(ecx);
}

void __fastcall Hooks::dCalcViewModelView(void *ecx, void *edx, const Vector &eyePosition, const QAngle &eyeAngles)
{
	Vector vecNewOrigin = eyePosition;
	QAngle vecNewAngles = eyeAngles;

	//std::cout << "dCalcViewModelView: (" << m_VR->m_IsVREnabled << ")\n";

	if (m_VR->m_IsVREnabled)
	{
		vecNewOrigin = m_VR->GetRecommendedViewmodelAbsPos(eyePosition);
		vecNewAngles = m_VR->GetRecommendedViewmodelAbsAngle();
		PortalView::SeeViewModel(ecx, eyePosition, vecNewOrigin, vecNewAngles);
	}


	return hkCalcViewModelView.fOriginal(ecx, vecNewOrigin, vecNewAngles);
}

// The game's lag lets the gun drift after the hand and shifts it with its pitch. In VR the gun stays
// in the hand: the lag also shifted it by up to 20 cm at a portal, where it's placed several times
// per frame with angles turned by the portal (PortalView). As in Portal: Revolution VR.
void __fastcall Hooks::dCalcViewModelLag(void *ecx, void *edx, Vector &origin, QAngle &angles, QAngle &originalAngles)
{
	if (!m_VR->m_IsVREnabled)
		hkCalcViewModelLag.fOriginal(ecx, origin, angles, originalAngles);
}

// The game's bob swings the gun while walking (sideways up to 0.5 units, measured headless). In VR
// it stays in the hand, as in Portal: Revolution VR.
void __fastcall Hooks::dAddViewmodelBob(void *ecx, void *edx, void *viewModel, Vector &origin, QAngle &angles)
{
	if (!m_VR->m_IsVREnabled)
		hkAddViewmodelBob.fOriginal(ecx, viewModel, origin, angles);
}

// The poses of the frame (frame_submit.cpp: those SteamVR gave after the frame before), before the
// particles move: the gun (placed just before by SetUpView), its light effects, the laser and the
// eyes all with the same poses, a snap turn of this frame included. Done in RenderView, the gun's
// effects and the laser were a frame behind the gun.
void __fastcall Hooks::dParticleSimulate(void *ecx, void *edx, float frameTime)
{
	if (m_VR->m_IsVREnabled && m_Game->m_EngineClient->IsInGame() && !m_Game->m_VguiSurface->IsCursorVisible())
	{
		m_VR->TakeNewPoses(!m_VR->m_RenderAhead);
		m_VR->UpdateTracking();
		PortalView::PlaceViewModelsAgain(m_VR);
	}
	hkParticleSimulate.fOriginal(ecx, frameTime);
}

float __fastcall Hooks::dProcessUsercmds(void *ecx, void *edx, edict_t *player, void *buf, int numcmds, int totalcmds, int dropped_packets, bool ignore, bool paused)
{
	Server_BaseEntity *pPlayer = (Server_BaseEntity*)player->m_pUnk->GetBaseEntity();

	int index = EntityIndex(pPlayer);
	m_Game->m_CurrentUsercmdID = index;
	ConVars::OfferHandPose();

	return hkProcessUsercmds.fOriginal(ecx, player, buf, numcmds, totalcmds, dropped_packets, ignore, paused);
}

int Hooks::dWriteUsercmd(bf_write *buf, CUserCmd *to, CUserCmd *from)
{
	auto result =  hkWriteUsercmd.fOriginal(buf, to, from);

	// Only to a server that reads it: any other disconnects ("ProcessUsercmds: Incorrect reading frame").
	const bool send = ConVars::ServerReadsHandPose();
	static int sent = -1;
	static LogLimit limit(3);
	if (m_VR->m_IsVREnabled && sent != (int)send && limit.Take())
		std::cout << "[Coop] the server " << (send ? "has the mod: it gets the pose of the gun hand"
			: "doesn't have the mod (or an older one): shots go from the eyes to where the gun aims") << limit.More() << "\n";
	sent = send;

	// Let's write our stuff into the buffer
	if (m_VR->m_IsVREnabled && send)
	{
		// Where the shot starts, so that other players' games compute the same shot.
		Vector controllerPos = m_VR->GetShotStart();
		QAngle controllerAngles = m_VR->GetRightControllerAbsAngle();

		buf->WriteChar(-2);
		buf->WriteBitVec3Coord(controllerPos);
		buf->WriteBitAngles(controllerAngles);
	}

	return result;
}

int Hooks::dReadUsercmd(bf_read *buf, CUserCmd* move, CUserCmd* from)
{
	auto result = hkReadUsercmd.fOriginal(buf, move, from);

	int i = m_Game->m_CurrentUsercmdID;
	auto& vrPlayer = m_Game->m_PlayersVRInfo[i];

	// After the last command of a player without the mod the data can end: reading on would set the
	// buffer's overflow flag, and the engine disconnects the player.
	const auto pos = buf->Tell();
	bool isPose = buf->GetNumBitsLeft() >= 8 && buf->ReadChar() == -2;

	// A game's command can begin with the same bits: 0 (the next command number), 1 (the tick follows)
	// and the 32 bits of the tick. It is one if that makes a tick close to this command's; the
	// coordinates of a pose make far higher numbers.
	if (isPose && buf->GetNumBitsLeft() >= 34 - 8)
	{
		buf->Seek(pos + 2);
		const int64_t tick = buf->ReadUBitLong(32);
		isPose = std::abs(tick - move->tick_count) > 1000;
		buf->Seek(pos + 8);
	}

	// This means we got a VR player on the other side
	if (isPose)
	{
		vrPlayer.isUsingVR = true;
		buf->ReadBitVec3Coord(vrPlayer.controllerPos);
		buf->ReadBitAngles(vrPlayer.controllerAngle);
	}
	else {
		vrPlayer.isUsingVR = false;
		buf->Seek(pos);
	}

	return result;
}


void Hooks::dAdjustEngineViewport(int &x, int &y, int &width, int &height)
{
	width = m_VR->m_RenderWidth;
	height = m_VR->m_RenderHeight;

	hkAdjustEngineViewport.fOriginal(x, y, width, height);
}

void Hooks::dGetViewport(void *ecx, void *edx, int &x, int &y, int &width, int &height)
{
	hkGetViewport.fOriginal(ecx, x, y, width, height);

	width = m_VR->m_RenderWidth;
	height = m_VR->m_RenderHeight;
}

int Hooks::dGetPrimaryAttackActivity(void *ecx, void *edx, void *meleeInfo)
{
	return hkGetPrimaryAttackActivity.fOriginal(ecx, meleeInfo);
}

Vector *Hooks::dEyePosition(void *ecx, void *edx, Vector *eyePos)
{
	Vector *result = hkEyePosition.fOriginal(ecx, eyePos);
	return result;
}

// We'll keep this for... future reference!
void Hooks::dDrawModelExecute(void *ecx, void *edx, void *state, const ModelRenderInfo_t &info, void *pCustomBoneToWorld)
{
	if (info.pModel)
	{
		std::string modelName = m_Game->m_ModelInfo->GetModelName(info.pModel);
		if (modelName.find("/arms/") != std::string::npos)
		{
			m_Game->m_ArmsMaterial = m_Game->m_MaterialSystem->FindMaterial(modelName.c_str(), "Model textures");
			m_Game->m_ArmsModel = info.pModel;
			m_Game->m_CachedArmsModel = true;
		}
	}

	if (info.pModel && info.pModel == m_Game->m_ArmsModel)
	{
		m_Game->m_ArmsMaterial->SetMaterialVarFlag(MATERIAL_VAR_NO_DRAW, true);
		m_Game->m_ModelRender->ForcedMaterialOverride(m_Game->m_ArmsMaterial);
		hkDrawModelExecute.fOriginal(ecx, state, info, pCustomBoneToWorld);
		m_Game->m_ModelRender->ForcedMaterialOverride(NULL);
		return;
	}

	hkDrawModelExecute.fOriginal(ecx, state, info, pCustomBoneToWorld);
}

void Hooks::dPushRenderTargetAndViewport(void *ecx, void *edx, ITexture *pTexture, ITexture *pDepthTexture, int nViewX, int nViewY, int nViewW, int nViewH)
{
	if (m_VR->m_CreatedVRTextures && !m_PushedHud)
	{
		pTexture = m_VR->m_HUDTexture;

		//pTexture = m_VR->m_RightEyeTexture;

		IMatRenderContext *renderContext = m_Game->m_MaterialSystem->GetRenderContext();
		renderContext->ClearBuffers(false, true, true);
		renderContext->Release();

		hkPushRenderTargetAndViewport.fOriginal(ecx, pTexture, pDepthTexture, nViewX, nViewY, nViewW, nViewH);

		renderContext = m_Game->m_MaterialSystem->GetRenderContext();
		renderContext->OverrideAlphaWriteEnable(true, true);
		renderContext->ClearColor4ub(0, 0, 0, 0);
		renderContext->ClearBuffers(true, false);
		renderContext->Release();

		m_VR->m_RenderedHud = true;
		m_PushedHud = true;
	}
	else
	{
		hkPushRenderTargetAndViewport.fOriginal(ecx, pTexture, pDepthTexture, nViewX, nViewY, nViewW, nViewH);
	}
}

void Hooks::dPopRenderTargetAndViewport(void *ecx, void *edx)
{
	if (!m_VR->m_CreatedVRTextures)
		return hkPopRenderTargetAndViewport.fOriginal(ecx);

	//std::cout << "dPopRenderTargetAndViewport: " << m_PushHUDStep << "\n";

	m_PushHUDStep = 0;

	if (m_PushedHud)
	{
		IMatRenderContext* renderContext = m_Game->m_MaterialSystem->GetRenderContext();
		renderContext->OverrideAlphaWriteEnable(false, true);
		renderContext->ClearColor4ub(0, 0, 0, 255);
		renderContext->Release();
	}

	hkPopRenderTargetAndViewport.fOriginal(ecx);
}

// CVRenderView::VGui_Paint(mode) (engine.dll, rva 0x126d70, offsets.h VGui_Paint): calls
// EngineVGui()->Paint(mode) through [14] (55 8B EC E8 ? ? ? ? 8B 10 8B C8 8B 52 38 5D FF E2).
// CViewRender::RenderView calls it with PAINT_INGAMEPANELS when whatToDraw has RENDERVIEW_DRAWHUD:
// the VGUI HUD with hints and subtitles. dRenderView lets only the right eye draw it, here into
// the HUD texture (hud.cpp). After RenderView the engine paints the full screen panels with
// PAINT_UIPANELS, among them the full screen viewport with the subtitles (CHudCloseCaption): in
// the game they go over the frame's HUD in the HUD texture, in menus to the back buffer as before.
// As in Portal: Revolution VR (2e09e8c).
void Hooks::dVGui_Paint(void *ecx, void *edx, int mode)
{
	static int loggedModes = 0;
	if (!(loggedModes & (1 << ((mode & 7) + (m_HudPass ? 8 : 0)))))
	{
		loggedModes |= 1 << ((mode & 7) + (m_HudPass ? 8 : 0));
		std::cout << "[Hooks] VGui_Paint mode " << mode << (m_HudPass ? " in the HUD pass" : "") << "\n";
	}
	// Menus: dxvk stretches them to the whole back buffer outside the game (SetViewport); the menu
	// overlay shows the part they were drawn to, not what IsInGame says at the submit.
	if (!m_HudPass && (mode & PAINT_UIPANELS))
		m_VR->m_MenuDrawnInGame = m_Game->m_EngineClient->IsInGame() ? 1 : 0;
	if (!m_HudPass && (mode & PAINT_UIPANELS) && !m_Game->m_VguiSurface->IsCursorVisible() && m_VR->BeginHudPaint(true))
	{
		m_HudPainting = true;
		hkVgui_Paint.fOriginal(ecx, mode);
		m_HudPainting = false;
		m_VR->EndHudPaint(true);
		return;
	}
	if (!m_HudPass || !(mode & PAINT_INGAMEPANELS))
		return hkVgui_Paint.fOriginal(ecx, mode);
	m_HudPass = false;
	if (!m_VR->BeginHudPaint())
		return; // in the eye it would sit in a corner
	m_HudPainting = true;
	hkVgui_Paint.fOriginal(ecx, mode);
	m_HudPainting = false;
	m_VR->EndHudPaint();
}

int Hooks::dIsSplitScreen()
{
	//std::cout << "dIsSplitScreen: " << m_PushHUDStep << "\n";

	if (m_PushHUDStep == 0)
		++m_PushHUDStep;
	else
		m_PushHUDStep = -999;

	return hkIsSplitScreen.fOriginal();
}

DWORD *Hooks::dPrePushRenderTarget(void *ecx, void *edx, int a2)
{
	//std::cout << "dPrePushRenderTarget: " << m_PushHUDStep << "\n";

	if (m_PushHUDStep == 1)
		++m_PushHUDStep;
	else
		m_PushHUDStep = -999;

	return hkPrePushRenderTarget.fOriginal(ecx, a2);
}

Vector* Hooks::dWeapon_ShootPosition(void* ecx, void* edx, Vector* eyePos)
{
	Vector* result = hkWeapon_ShootPosition.fOriginal(ecx, eyePos);

	int localIndex = m_Game->m_EngineClient->GetLocalPlayer();
	int index = EntityIndex(ecx);

	auto& vrPlayer = m_Game->m_PlayersVRInfo[index];

	if (m_VR->m_IsVREnabled && localIndex == index) {
		*result = m_VR->GetShotStart();
	}
	else if (vrPlayer.isUsingVR)
	{
		*result = vrPlayer.controllerPos;
	}

	return result;
}

void* Hooks::dCWeaponPortalgun_FirePortal(void* ecx, void* edx, bool bPortal2, Vector* pVector) {
	bool wasTrue = m_VR->m_OverrideEyeAngles;

	m_VR->m_OverrideEyeAngles = true;

	auto result = hkCWeaponPortalgun_FirePortal.fOriginal(ecx, bPortal2, pVector);

	if (!wasTrue)
		m_VR->m_OverrideEyeAngles = false;

	return result;
}

// The coop ping (the ping menu's target, which the client sends to the server) goes where the shot
// would go: from the shot start along the gun, like the aim laser. Only during that call: elsewhere
// (e.g. where the partner sees the player look) the eyes stay the eyes.
bool __cdecl Hooks::dPingMenuTarget(int slot, int mode)
{
	if (m_VR->m_IsVREnabled)
		m_PingingPlayer = m_Game->GetClientEntity(m_Game->m_EngineClient->GetLocalPlayer());
	const bool result = hkPingMenuTarget.fOriginal(slot, mode);
	m_PingingPlayer = nullptr;
	return result;
}

void __fastcall Hooks::dEyeVectors(void* ecx, void* edx, Vector* forward, Vector* right, Vector* up)
{
	if (!m_PingingPlayer || ecx != m_PingingPlayer)
		return hkEyeVectors.fOriginal(ecx, forward, right, up);
	if (forward)
		*forward = m_VR->m_RightControllerForward;
	if (right)
		*right = m_VR->m_RightControllerRight;
	if (up)
		*up = m_VR->m_RightControllerUp;
}

Vector* __fastcall Hooks::dPortalPlayerEyePosition(void* ecx, void* edx, Vector* eyePos)
{
	Vector* result = hkPortalPlayerEyePosition.fOriginal(ecx, eyePos);
	if (m_PingingPlayer && ecx == m_PingingPlayer)
		*result = m_VR->GetShotStart();
	return result;
}

bool __fastcall Hooks::dTraceFirePortal(void* ecx, void* edx, const Vector& vTraceStart, const Vector& vDirection, bool bPortal2, int iPlacedBy, void* tr) //trace_tx& tr, Vector& vFinalPosition //  , Vector& vFinalPosition, QAngle& qFinalAngles, int iPlacedBy, bool bTest /*= false*/
{
	Vector vNewTraceStart = vTraceStart;
	Vector vNewDirection = vDirection;

	if (iPlacedBy == 2) {
		int localIndex = m_Game->m_EngineClient->GetLocalPlayer();

		auto owner = GetOwner(ecx);

		if (owner) {
			int index = EntityIndex(owner);

			auto& vrPlayer = m_Game->m_PlayersVRInfo[index];

			if (m_VR->m_IsVREnabled && localIndex == index) {
				vNewTraceStart = m_VR->GetShotStart();
				vNewDirection = m_VR->m_RightControllerForward;
			}
			else if (vrPlayer.isUsingVR)
			{
				vNewTraceStart = vrPlayer.controllerPos;
				Vector fwd, rt, up;
				QAngle::AngleVectors(vrPlayer.controllerAngle, &fwd, &rt, &up);
				vNewDirection = fwd;
			}
		}
	}

	return hkTraceFirePortal.fOriginal(ecx, vNewTraceStart, vNewDirection, bPortal2, iPlacedBy, tr);
}

void __fastcall Hooks::dPlayerPortalled(void* ecx, void* edx, void* a2, __int64 a3)
{
	CBaseEntity* pBaseEntity = (CBaseEntity*)ecx;

	QAngle angAbsRotationBefore;
	m_Game->m_EngineClient->GetViewAngles(angAbsRotationBefore);

	hkPlayerPortalled.fOriginal(ecx, a2, a3);

	QAngle angAbsRotationAfter;
	m_Game->m_EngineClient->GetViewAngles(angAbsRotationAfter);

	if (angAbsRotationBefore != angAbsRotationAfter) {
		// A second passage before the view jumped for the first (quickly back and forth): turn for
		// the first now, or that turn is lost and the view stays turned the wrong way.
		if (m_VR->m_ApplyPortalRotationOffset) {
			m_VR->m_RotationOffset.y += m_VR->m_PortalRotationOffset.y;
			if (m_VR->m_ApplyPitchAndRollPortalRotationOffset) {
				m_VR->m_RotationOffset.x += m_VR->m_PortalRotationOffset.x;
				m_VR->m_RotationOffset.z += m_VR->m_PortalRotationOffset.z;
			}
			static LogLimit limit(20);
			if (limit.Take())
				std::cout << "[Portal] next passage before the view jumped, turned by " << m_VR->m_PortalRotationOffset.y << " deg now" << limit.More() << "\n";
		}
		m_VR->m_PortalRotationOffset = angAbsRotationAfter - angAbsRotationBefore;
		m_VR->m_ApplyPortalRotationOffset = true;
		// a2 is the portal entered (C_Portal_Base2D): the function reads its linked portal and matrix.
		PortalView::SeePassage(a2);
		static LogLimit limit(20);
		if (limit.Take())
			std::cout << "[Portal] player portalled" << (a2 ? "" : " (no portal)") << ", view to turn by "
				<< m_VR->m_PortalRotationOffset.y << " deg at the jump" << limit.More() << "\n";
	}

	return;
}

int Hooks::dGetModeHeight(void* ecx, void* edx) {
	//std::cout << "dGetModeHeight\n";
	return m_VR->m_RenderHeight;
}

void __cdecl Hooks::dVGui_GetHudBounds(int slot, int& x, int& y, int& w, int& h) {
	if (m_VR->m_IsVREnabled && !m_Game->m_VguiSurface->IsCursorVisible())
	{
		x = y = 0;
		w = m_VR->m_RenderWidth;
		h = m_VR->m_RenderHeight;
	} else {
		hkVGui_GetHudBounds.fOriginal(slot, x, y, w, h);
	}

	//std::cout << "dVGui_GetHudBounds - X: " << x << ", Y: " << y << ", W: " << w << ", H: " << h << "\n";
}

void __cdecl Hooks::dVGui_GetPanelBounds(int slot, int& x, int& y, int& w, int& h) {
	if (m_VR->m_IsVREnabled && !m_Game->m_VguiSurface->IsCursorVisible())
	{
		x = y = 0;
		w = m_VR->m_RenderWidth;
		h = m_VR->m_RenderHeight;
	}
	else {
		hkVGui_GetPanelBounds.fOriginal(slot, x, y, w, h);
	}

	//std::cout << "dVGui_GetPanelBounds - X: " << x << ", Y: " << y << ", W: " << w << ", H: " << h << "\n";
}

void __cdecl Hooks::dVGUI_UpdateScreenSpaceBounds(int nNumSplits, int sx, int sy, int sw, int sh) {
	hkVGUI_UpdateScreenSpaceBounds.fOriginal(nNumSplits, sx, sy, m_VR->m_RenderWidth, m_VR->m_RenderHeight);
}

void __cdecl Hooks::dVGui_GetTrueScreenSize(int &w, int &h) {
	w = m_VR->m_RenderWidth;
	h = m_VR->m_RenderHeight;
}

void __fastcall Hooks::dGetScreenSize(void* ecx, void* edx, int& wide, int& tall) {
	//hkGetScreenSize.fOriginal(ecx, wide, tall);
	wide = m_VR->m_RenderWidth;
	tall = m_VR->m_RenderHeight;
}

void __cdecl Hooks::dGetHudSize(int& w, int& h) {
	w = m_VR->m_RenderWidth;
	h = m_VR->m_RenderHeight;
}

void __fastcall Hooks::dPush2DView(void* ecx, void* edx, IMatRenderContext* pRenderContext, const CViewSetup& view, int nFlags, ITexture* pRenderTarget, void* frustumPlanes) {
	m_PushedHud = false;

	return hkPush2DView.fOriginal(ecx, pRenderContext, view, nFlags, pRenderTarget, frustumPlanes);
}

void __fastcall Hooks::dRender(void* ecx, void* edx, vrect_t* rect) {
	//std::cout << "dRender - X: " << rect->x << ", Y: " << rect->y << ", W: " << rect->width << ", H: " << rect->height  << "\n";

	return hkRender.fOriginal(ecx, rect);
}

void __fastcall Hooks::dSetBounds(void* ecx, void* edx, int x, int y, int w, int h) {
	std::cout << "dSetBounds - X: " << x << ", Y: " << y << ", W: " << w << ", H: " << h << "\n";

	hkSetBounds.fOriginal(ecx, x, y, m_VR->m_RenderWidth, m_VR->m_RenderHeight);
}

void __fastcall Hooks::dSetSize(void* ecx, void* edx, int wide, int tall) {
	hkSetSize.fOriginal(ecx, wide, tall);

	//std::cout << "dSetSize - Wide: " << wide << ", Tall: " << tall  << "\n";
}

void __fastcall Hooks::dGetClipRect(void* ecx, void* edx, int& x0, int& y0, int& x1, int& y1) {
	hkGetClipRect.fOriginal(ecx, x0, y0, x1, y1);

	//std::cout << "dGetClipRect - X: " << x0 << ", Y: " << y0 << ", W: " << x1 << ", H: " << y1  << "\n";
}

double __fastcall Hooks::dComputeError(void* ecx, void* edx) {
	bool wasTrue = m_VR->m_OverrideEyeAngles;

	m_VR->m_OverrideEyeAngles = true;

	double computedError = hkComputeError.fOriginal(edx);

	if (!wasTrue)
		m_VR->m_OverrideEyeAngles = false;

	return computedError;
}

bool __fastcall Hooks::dUpdateObject(void* ecx, void* edx, void* pPlayer, float flError, bool bIsTeleport) {
	bool wasTrue = m_VR->m_OverrideEyeAngles;

	m_VR->m_OverrideEyeAngles = true;

	bool value = hkUpdateObject.fOriginal(ecx, pPlayer, flError, bIsTeleport);

	if (!wasTrue)
		m_VR->m_OverrideEyeAngles = false;

	return value;
}

bool __fastcall Hooks::dUpdateObjectVM(void* ecx, void* edx, void* pPlayer, float flError) {
	bool wasTrue = m_VR->m_OverrideEyeAngles;

	m_VR->m_OverrideEyeAngles = true;

	bool value = hkUpdateObjectVM.fOriginal(ecx, pPlayer, flError);

	if (!wasTrue)
		m_VR->m_OverrideEyeAngles = false;

	return value;
}

// This function is apparently not used by Portal 2, remove?
void __fastcall Hooks::dRotateObject(void* ecx, void* edx, void* pPlayer, float fRotAboutUp, float fRotAboutRight, bool bUseWorldUpInsteadOfPlayerUp) {
	bool wasTrue = m_VR->m_OverrideEyeAngles;

	m_VR->m_OverrideEyeAngles = true;

	hkRotateObject.fOriginal(ecx, pPlayer, fRotAboutUp, fRotAboutRight, bUseWorldUpInsteadOfPlayerUp);

	if (!wasTrue)
		m_VR->m_OverrideEyeAngles = false;
}

// This is CPlayerBase, do we also need to hook CPortalPlayer? can the same function be used by both?
// This works for release, but why was it crashing before??? TODO: buy a c++ book...
QAngle& __fastcall Hooks::dEyeAngles(void* ecx, void* edx) {
	if (m_VR->m_OverrideEyeAngles) {
		int localIndex = m_Game->m_EngineClient->GetLocalPlayer();
		int index = EntityIndex(ecx);

		auto& vrPlayer = m_Game->m_PlayersVRInfo[index];

		if (m_VR->m_IsVREnabled && localIndex == index) {
			return m_VR->GetRightControllerAbsAngleConst();
		}
		else if (vrPlayer.isUsingVR)
		{
			return vrPlayer.controllerAngle;
		}
	}

	return hkEyeAngles.fOriginal(ecx);
}

int __fastcall Hooks::dGetDefaultFOV(void* ecx, void* edx) {
	return m_VR->m_Fov;
}

double __fastcall Hooks::dGetFOV(void* ecx, void* edx) {
	return m_VR->m_Fov;
}

double __fastcall Hooks::dGetViewModelFOV(void* ecx, void* edx) {
	return m_VR->m_Fov;
}