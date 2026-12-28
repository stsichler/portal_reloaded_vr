#pragma once
#include "openvr.h"
#include "vector.h"
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>

#define MAX_STR_LEN 256

class Game;
class IDirect3DTexture9;
class IDirect3DSurface9;
struct tagRECT; // RECT of Windows.h
class ITexture;


struct TrackedDevicePoseData 
{
	std::string TrackedDeviceName;
	Vector TrackedDevicePos;
	Vector TrackedDeviceVel;
	QAngle TrackedDeviceAng;
	QAngle TrackedDeviceAngVel;
};

struct SharedTextureHolder 
{
	vr::VRVulkanTextureData_t m_VulkanData;
	vr::Texture_t m_VRTexture;
};

// The textures one frame renders into. Two sets take turns: the submit thread hands one to SteamVR
// while the game renders the next frame into the other (frame_submit.cpp).
struct FrameTextures
{
	ITexture *left = nullptr, *right = nullptr, *hud = nullptr;
	IDirect3DSurface9 *d9Left = nullptr, *d9Right = nullptr, *d9Hud = nullptr; // one reference each
	SharedTextureHolder vkLeft{}, vkRight{}, vkHud{};
	// Handed to the submit thread (D3D9VR::PrepareSubmit); their layout is restored before reuse.
	IDirect3DSurface9 *submitted[3] = {};
	bool submitLayout = false;
};

// What the submit thread hands to SteamVR for a frame.
struct FrameSubmitJob
{
	int set = 0;
	vr::VRTextureBounds_t bounds[2] = {};
	bool hud = false;
	vr::VRTextureBounds_t hudBounds = {};
	bool partner = false; // the partner's view, in the HUD texture too
	vr::VRTextureBounds_t partnerBounds = {};
	bool withPose = false; // RenderAhead: the head pose the eyes were rendered with
	vr::HmdMatrix34_t pose = {};
};

class VR
{
public:
	Game *m_Game = nullptr;

	vr::IVRSystem *m_System = nullptr;
	vr::IVRInput *m_Input = nullptr;
	vr::IVROverlay *m_Overlay = nullptr;

	vr::VROverlayHandle_t m_MainMenuHandle;
	//vr::VROverlayHandle_t m_HUDHandle;
	vr::VROverlayHandle_t m_AimDotHandle = vr::k_ulOverlayHandleInvalid; // AimMode 1 (aim_dot.cpp)
	vr::VROverlayHandle_t m_VignetteHandle = vr::k_ulOverlayHandleInvalid; // vignette.cpp
	vr::VROverlayHandle_t m_HudHandle = vr::k_ulOverlayHandleInvalid; // HUD and subtitles (hud.cpp)
	vr::VROverlayHandle_t m_PartnerHandle = vr::k_ulOverlayHandleInvalid; // the partner's view (hud.cpp)
	// Above the menu after a game update, for some seconds of menu time (notice.cpp).
	vr::VROverlayHandle_t m_NoticeHandle = vr::k_ulOverlayHandleInvalid;
	float m_NoticeSeconds = 0; // shown so long
	std::chrono::steady_clock::time_point m_NoticeLast;
	bool m_NoticeDone = false;

	float m_HorizontalOffsetLeft;
	float m_VerticalOffsetLeft;
	float m_HorizontalOffsetRight;
	float m_VerticalOffsetRight;

	uint32_t m_RenderWidth;
	uint32_t m_RenderHeight;
	uint32_t m_RenderWindow;
	float m_Aspect;
	float m_Fov;

	vr::VRTextureBounds_t m_TextureBounds[2];
	vr::TrackedDevicePose_t m_Poses[vr::k_unMaxTrackedDeviceCount];

	Vector m_EyeToHeadTransformPosLeft = { 0,0,0 };
	Vector m_EyeToHeadTransformPosRight = { 0,0,0 };

	Vector m_HmdForward;
	Vector m_HmdRight;
	Vector m_HmdUp;

	Vector m_HmdPosLocalInWorld = { 0,0,0 };

	Vector m_LeftControllerForward;
	Vector m_LeftControllerRight;
	Vector m_LeftControllerUp;

	Vector m_RightControllerForward;
	Vector m_RightControllerRight;
	Vector m_RightControllerUp;

	Vector m_ViewmodelForward;
	Vector m_ViewmodelRight;
	Vector m_ViewmodelUp;

	QAngle m_HmdAngAbs;

	Vector m_HmdPosRelativeRaw = { 0,0,0 };
	Vector m_HmdPosRelativeRawPrev = { 0,0,0 };

	Vector m_HmdPosRelative = { 0,0,0 };
	Vector m_HmdPosRelativePrev = { 0,0,0 };

	Vector m_AimPos = { 0, 0, 0 };
	bool m_ShotFromEyes = false; // see UpdateShotStart
	bool m_Traced = false;

	Vector m_Center = { 0,0,0 };
	Vector m_SetupOrigin = { 0,0,0 };

	float m_HeightOffset = 0.0;
	bool m_RoomscaleActive = false;

	Vector m_LeftControllerPosAbs;											
	QAngle m_LeftControllerAngAbs;
	Vector m_LeftControllerPosRel = { 0,0,0 };
	Vector m_RightControllerPosRel;
	QAngle m_RightControllerAngAbs;

	Vector m_ViewmodelPosOffset;

	Vector m_ViewmodelPosCustomOffset; // Custom (from config) viewmodel position offset applied on top of hardcoded ones
    QAngle m_ViewmodelAngCustomOffset; // Custom (from config) viewmodel angle offset applied on top of hardcoded ones

	float m_Ipd;																	
	float m_EyeZ;

	Vector m_IntendedPositionOffset = { 0,0,0 };

	enum TextureID
	{
		Texture_None = -1,
		Texture_LeftEye,
		Texture_RightEye,
		Texture_HUD,
		Texture_Blank
	};

	// The textures of the frame being rendered: the set m_FrameSet of m_FrameTextures.
	ITexture *m_LeftEyeTexture = nullptr;
	ITexture *m_RightEyeTexture = nullptr;
	ITexture *m_HUDTexture = nullptr;
	ITexture *m_BlankTexture = nullptr;

	// The eyes and the HUD: of the set m_FrameSet, which holds the references. dxvk's CreateTexture
	// (dxvk-patches/0001) puts new ones here, CreateVRTextures moves them into their set. The blank
	// texture: one reference, released when made again.
	IDirect3DSurface9 *m_D9LeftEyeSurface = nullptr;
	IDirect3DSurface9 *m_D9RightEyeSurface = nullptr;
	IDirect3DSurface9 *m_D9HUDSurface = nullptr;
	IDirect3DSurface9 *m_D9BlankSurface = nullptr;

	FrameTextures m_FrameTextures[2];
	int m_FrameSet = 0;

	// Filled by dxvk's CreateTexture, then moved into their set.
	SharedTextureHolder m_VKLeftEye;
	SharedTextureHolder m_VKRightEye;
	SharedTextureHolder m_VKBackBuffer;
	SharedTextureHolder m_VKHUD;
	SharedTextureHolder m_VKBlankTexture;

	bool m_IsVREnabled = false;
	bool m_IsInitialized = false;
	bool m_RenderedNewFrame = false;
	bool m_RenderedHud = false; // the HUD was drawn into m_HUDTexture for this frame (hud.cpp)
	int m_HudRect[4] = {}; // x, y, width, height of the HUD in m_HUDTexture: the window's size
	int m_HudTextureSize[2] = {}; // width, height of m_HUDTexture
	ITexture *m_PartnerTexture = nullptr; // the partner's view is rendered into it (partner_view.h)
	int m_PartnerTop = -1; // where it was copied to in m_HUDTexture for this frame, -1 if not
	float m_PartnerPlacedDistance = -1; // HudDistance its overlay was placed with
	bool m_CreatedVRTextures = false;
	bool m_DrawCrosshair = false;
	TextureID m_CreatingTextureID = Texture_None;

	// /actions/base/out/vibration_left/right, bound to the physical hands
	vr::VRActionHandle_t m_ActionVibrationLeft = vr::k_ulInvalidActionHandle;
	vr::VRActionHandle_t m_ActionVibrationRight = vr::k_ulInvalidActionHandle;

	// /actions/base/in: the controller's own pose and its tip pose, SteamVR's laser. 0 = the right
	// physical hand, 1 = the left one.
	vr::VRActionHandle_t m_ActionPoseRaw[2] = {};
	vr::VRActionHandle_t m_ActionPointer[2] = {};
	vr::HmdMatrix34_t m_TipOffset[2] = {}; // the tip from the controller's pose, see LearnTipOffsets
	bool m_HaveTipOffset[2] = { false, false };
	bool m_AimFromTip[2] = { false, false }; // a hand's pose is the tip pose; 0 = the gun hand

	bool m_PressedTurn = false;
	float m_SmoothTurnRate = 0; // degrees per second the stick turns right now (vignette)
	bool m_PushingThumbstick = false;
	bool m_PointerCreated = false;

	// One action set per combination of LeftHanded and WalkWithRightStick, each with all actions
	// (action_manifest.json, made by tools/gen_action_sets.py), so that everything can be bound on
	// either hand. Index LeftHanded + 2 * WalkWithRightStick; the actions below are the handles of
	// the active set (UpdateActiveActionSet).
	static constexpr int kSetCount = 4;
	vr::VRActionSetHandle_t m_ActionSets[kSetCount] = {};
	std::vector<vr::VRActionHandle_t> m_SetActionHandles[kSetCount];
	int m_ActiveSet = -1;
	vr::VRActiveActionSet_t m_ActiveActionSets[2] = {}; // m_ActionSets[m_ActiveSet], base (poses, haptics)

	// actions (of the active set)
	vr::VRActionHandle_t m_ActionJump;
	vr::VRActionHandle_t m_ActionPrimaryAttack;
	vr::VRActionHandle_t m_ActionSecondaryAttack;
	vr::VRActionHandle_t m_ActionReload;
	vr::VRActionHandle_t m_ActionWalk;
	vr::VRActionHandle_t m_ActionTurn;
	vr::VRActionHandle_t m_ActionUse;
	vr::VRActionHandle_t m_ActionNextItem;
	vr::VRActionHandle_t m_ActionPrevItem;
	vr::VRActionHandle_t m_ActionResetPosition;
	vr::VRActionHandle_t m_ActionCrouch;
	vr::VRActionHandle_t m_ActionFlashlight;
	vr::VRActionHandle_t m_ActionActivateVR;
	vr::VRActionHandle_t m_ActionQuickPing;
	vr::VRActionHandle_t m_ActionRemoteView;
	vr::VRActionHandle_t m_MenuSelect;
	vr::VRActionHandle_t m_MenuBack;
	vr::VRActionHandle_t m_MenuUp;
	vr::VRActionHandle_t m_MenuDown;
	vr::VRActionHandle_t m_MenuLeft;
	vr::VRActionHandle_t m_MenuRight;
	vr::VRActionHandle_t m_Spray; 
	vr::VRActionHandle_t m_Scoreboard;
	vr::VRActionHandle_t m_ShowHUD;
	vr::VRActionHandle_t m_Pause;
	vr::VRActionHandle_t m_ThirdAttack;

	TrackedDevicePoseData m_HmdPose;
	TrackedDevicePoseData m_LeftControllerPose;
	TrackedDevicePoseData m_RightControllerPose;

	bool m_ApplyPortalRotationOffset = false;
	QAngle m_PortalRotationOffset = {0, 0, 0};
	QAngle m_RotationOffset = { 0, 0, 0 };
	bool m_OverrideEyeAngles = false;
	int m_MenuDrawnInGame = -1; // IsInGame when the menus of this frame were drawn (Hooks::dVGui_Paint); -1: none
	std::chrono::steady_clock::time_point m_PrevFrameTime;
	bool m_InitialPosReset = false;
	int m_TrackingSpaceSettleFrames = 0; // until the poses are from the current tracking space
	bool m_PlaceOverlays = true; // first placement, once the poses are valid and from the current tracking space

	// Submit thread (frame_submit.cpp). Guarded by m_SubmitMutex: the job and the poses.
	bool m_RenderAhead = true; // the next frame renders without waiting for the newest head pose
	std::thread m_SubmitThread;
	std::mutex m_SubmitMutex;
	std::condition_variable m_SubmitCond;
	FrameSubmitJob m_SubmitJob;
	bool m_SubmitPending = false, m_SubmitBusy = false, m_SubmitStop = false;
	vr::TrackedDevicePose_t m_SubmitPoses[vr::k_unMaxTrackedDeviceCount] = {};
	uint64_t m_SubmitPosesSerial = 0; // counts WaitGetPoses of the thread
	uint64_t m_TakenPosesSerial = 0;  // the poses in m_Poses

	float m_TurnSpeed = 0.15;
	bool m_SnapTurning = true;
	float m_SnapTurnAngle = 30.0;
	bool m_LeftHanded = false;
	bool m_WalkWithRightStick = false; // the right stick walks, the left one turns
	bool m_HeadOrientedWalking = false; // the walk stick walks where the head looks, not its controller
	float m_VRScale = 44.7; // source units per meter; 44.7: the game's player is 1.70 m tall
	float m_IpdScale = 1.0;
	bool m_6DOF = true;
	bool m_SeatedMode = false;
	bool m_Roomscale = true; // the player follows the head walking in the room (roomscale.cpp)
	float m_BodyHeight = 170.0f; // cm: the player's body is as tall (player_scale.cpp); seated, the eyes are kEyeBelowCrown lower
	static constexpr float kEyeBelowCrown = 11.0f; // cm, about the same for all adults
	// Not seated, the player ducks when the eyes are lower than m_CrouchEyeHeight of their standing
	// height (from m_BodyHeight). See UpdateBodyCrouch.
	bool m_BodyCrouch = true;
	float m_CrouchEyeHeight = 0.75f;
	bool m_Arms = true; // the player's own arms (player_arms.cpp)
	float m_HudDistance = 0.8f; // meters from the eyes to the HUD overlay; it always spans 60 degrees
	float m_HudPlacedDistance = 0; // the distance the HUD overlay is placed at
	bool m_HudAlwaysVisible = false;
	int m_AimMode = 1;
	float m_PortallingDetectionDistanceThreshold = 35.f; // The distance threshold used to detect portalling
	bool m_ApplyPitchAndRollPortalRotationOffset = true; // If `true`, the camera pitch/roll follows the exit portal's orientation when portalling
	float m_CameraUprightRecoveryTime = 0.25f; // If the above is `true`, the seconds until the camera is upright again after portalling, 0 = at once
	bool m_ForceFeedback = true; // the controllers vibrate with the game's rumble (rumble.cpp)
	float m_ForceFeedbackPortalGun = 0.5f; // scale of the portal gun hand's vibration, 0..1
	float m_VignetteWalking = 0.0f; // 0 = off, 1 = black
	float m_VignetteTurning = 0.8f; // 0 = off, 1 = black
	float m_VignetteAfterPortal = 1.0f; // 0 = off, 1 = black
	float m_VignetteClearAngle = 20.0f; // degrees from the center of the view that stay clear

	bool m_CrouchButton = false; // the Crouch action is held
	bool m_CrouchedByBody = false; // the player crouches, see UpdateBodyCrouch
	bool m_DuckSent = false; // +duck is in effect
	// Game units the eyes are higher than the game puts them: it lowers them when the player model
	// ducks because the player crouches, whose eyes are lower already. Set by Roomscale::Update.
	float m_EyeLift = 0;

	// Vignette state (vignette.cpp)
	float m_VignetteMoving = 0; // current alpha from walking and turning, fades in and out
	float m_VignetteAlpha = 0; // shown right now, 0 = hidden
	float m_VignettePeak = 0; // highest alpha since it was shown
	float m_VignetteTanHalfWidth = 1; // of the overlay, seen from the head
	float m_VignetteDrawnAngle = -1; // the clear angle of its texture
	std::chrono::steady_clock::time_point m_VignetteTime;
	std::chrono::steady_clock::time_point m_VignetteShownAt;

	VR() {};
	VR(Game *game);
	int SetActionManifest(const char *fileName);
	void InstallApplicationManifest(const char *fileName);
	void Update();
	// The game is quitting, its main loop has ended: the VR connection ends (main thread).
	void Shutdown();
	void SetScreenSizeOverride(bool bState);
	void CreateVRTextures();
	// dxvk's Reset (dxvk-patches/0008): new back buffers, maybe with other MSAA.
	void OnDeviceReset();
	// True if the frame went to the submit thread, false for the menu (submitted at once).
	bool SubmitVRTextures();
	// Submit thread (frame_submit.cpp): SteamVR's Submit and WaitGetPoses outside the game's thread.
	// HandOffFrame: the frame's set to the thread, the other set becomes the frame's (game thread).
	void HandOffFrame();
	void SubmitThread();
	// Waits until the thread has handed everything to SteamVR, restores the sets' layout.
	void FinishSubmits();
	void StopSubmitThread();
	void SelectFrameSet(int set);
	// The newest poses of the submit thread into m_Poses; wait: until those after the last frame
	// handed off are there. True if they are new.
	bool TakeNewPoses(bool wait);
	// IVRCompositor::WaitGetPoses, safe for dxvk's queue (frame_submit.cpp).
	void WaitGetPoses(vr::TrackedDevicePose_t *poses);
	void RepositionOverlays();
	void GetPoses();
	void UpdateActions();
	// Activates the action set of LeftHanded and WalkWithRightStick; both can change while the
	// game runs (config.txt).
	void UpdateActiveActionSet();
	// The yaw the walk stick walks along: its controller's, or the head's (HeadOrientedWalking).
	float WalkYaw() const;
	void GetViewParameters();
	void ProcessMenuInput();
	void ProcessInput();
	void UpdateBodyCrouch();
	VMatrix VMatrixFromHmdMatrix(const vr::HmdMatrix34_t &hmdMat);
	vr::HmdMatrix34_t GetControllerTipMatrix(vr::ETrackedControllerRole controllerRole);
	// Where SteamVR's laser starts and points for a controller pose. False while that isn't known.
	void LearnTipOffsets();
	bool GetTipPose(vr::ETrackedControllerRole controllerRole, const vr::TrackedDevicePose_t &controllerPose, vr::HmdMatrix34_t &tip) const;
	bool CheckOverlayIntersectionForController(vr::VROverlayHandle_t overlayHandle, vr::ETrackedControllerRole controllerRole);
	QAngle GetRightControllerAbsAngle();
	QAngle& GetRightControllerAbsAngleConst();
	Vector GetRightControllerAbsPos(Vector eyePosition = {0, 0, 0});
	Vector GetLeftControllerAbsPos(Vector eyePosition);
	// Where a hand grips, from its controller's position along its axes (forward, right, up), in
	// units. The arms' hands are there (player_arms.cpp), the gun lies in the gun hand.
	Vector HandGrip(bool rightHand) const;
	// The gun's bone Base (its body) in v_portalgun.mdl, where gun_hold.cpp puts it: forward, right, up.
	static inline const Vector kGunBaseInModel = { -0.27f, 0.15f, 0.0f };
	Vector GetRecommendedViewmodelAbsPos(Vector eyePosition);
	Vector GetAimStart(Vector eyePosition = {0, 0, 0});
	// Where the shot starts: GetAimStart, or the game's eyes if a wall is between them.
	Vector GetShotStart();
	void UpdateShotStart(uint32_t *localPlayer);
	Vector GetMuzzle(Vector eyePosition = {0, 0, 0});
	// AimMode 1: a dot where the shot would land, as an overlay (aim_dot.cpp).
	void CreateAimDot();
	void UpdateAimDot(const Vector &viewOrigin);
	void HideAimDot();
	// The monitor (window_view.cpp), called by dxvk's Present: the window shows windowRect of the
	// back buffer, its top left corner in the window's size; eyeRect of the right eye goes there
	// first (empty in menus). False: present as the game asked.
	bool WindowView(tagRECT &eyeRect, tagRECT &windowRect);
	// The game's rumble in the controllers, once per frame (rumble.cpp).
	void UpdateRumble(bool menuVisible);
	// A short pulse in the hand that pressed a button; the physical hand, not swapped for LeftHanded.
	void PulseButtonPress(bool rightHand);
	bool HasPortalGun();
	bool GunCarrying();
	bool m_GunCarrying = false; // GunCarrying in this frame's UpdateTracking: no aim dot, no laser
	// The VR button for a hint of the game instructor, named by SteamVR, for a command of a lesson
	// ("+use"); nullptr if the mod doesn't send that command. The text stays valid (hints.cpp).
	const char *HintButtonName(const char *binding);
	// The first button of the action in the active set that SteamVR names; nullptr if none.
	const char *ActionButtonName(vr::VRActionHandle_t action);
	void LogHintButtons(bool menuVisible);
	int m_HintButtonsLogged = -1; // set whose buttons are in the log
	int m_HintButtonsSet = -1;    // set LogHintButtons waits for since m_HintButtonsSince
	std::chrono::steady_clock::time_point m_HintButtonsSince;
	// Comfort vignette (vignette.cpp); UpdateVignette once per game frame.
	void CreateVignette();
	void DrawVignette(float clearAngle);
	void UpdateVignette(float walkedDistance);
	void HideVignette();
	// HUD and subtitles: drawn into m_HUDTexture while the right eye renders, shown by a head-locked
	// overlay (hud.cpp). Begin/EndHudPaint around the HUD's VGui_Paint; ShowHud with the eyes.
	void CreateHudOverlay();
	void PlaceHudOverlay();
	bool BeginHudPaint(bool overHud = false);
	void EndHudPaint(bool overHud = false);
	// The HUD's part of m_HUDTexture if it was drawn this frame; resets that.
	bool TakeHud(vr::VRTextureBounds_t &bounds);
	// With the eyes of the frame, the queue locked; texture nullptr hides it. Any thread.
	void ShowHud(const vr::Texture_t *texture, const vr::VRTextureBounds_t &bounds);
	void HideHud();
	// The partner's view: copied from m_PartnerTexture below the HUD in m_HUDTexture, after the HUD
	// was painted, shown by an overlay of its own. Take and Show as for the HUD.
	void CreatePartnerOverlay();
	void CopyPartnerView();
	bool TakePartnerView(vr::VRTextureBounds_t &bounds);
	void ShowPartnerView(const vr::Texture_t *texture, const vr::VRTextureBounds_t &bounds);
	bool CreateNotice();
	void PlaceNotice();
	void UpdateNotice(bool menuVisible);
	QAngle GetRecommendedViewmodelAbsAngle();
	void UpdateHMDAngles();
	void UpdateTracking();
	Vector GetViewAngle();
	Vector GetViewOrigin(Vector setupOrigin);
	Vector GetViewOriginLeft(Vector setupOrigin);
	Vector GetViewOriginRight(Vector setupOrigin);
	bool CheckDigitalActionChanged(vr::VRActionHandle_t& actionHandle, bool& state);
	bool GetAnalogActionData(vr::VRActionHandle_t &actionHandle, vr::InputAnalogActionData_t &analogDataOut);
	void ResetPosition();
	void UpdateTrackingSpace();
	// The room moves along with the player's eyes by step (world units): the head stays (roomscale.cpp).
	void MoveRoom(const Vector &step);
	void GetPoseData(vr::TrackedDevicePose_t &poseRaw, TrackedDevicePoseData &poseOut);
	// Makes and completes VR\config.txt from VR\config.default.txt (config_file.cpp).
	static void CompleteConfigFile();
	void ParseConfigFile();
	void WaitForConfigUpdate();
	Vector Trace(uint32_t* localPlayer);
	Vector TraceEye(uint32_t* localPlayer, Vector cameraPos, Vector eyePos, QAngle& eyeAngle);
};