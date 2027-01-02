#pragma once

#include "Anchors.h"
#include "NSTBridge.h"
#include "Settings.h"
#include "BipedRig.h"
#include "VRPlayerPlacement.h"

#include <unordered_set>

namespace OAA
{
	// What we copy out of the framework (OStim listener callbacks, SexLab mod events), so the
	// main-thread update never has to touch framework objects.
	struct SceneSnapshot
	{
		struct RawAction
		{
			std::string id;
			int32_t actor = -1;
			int32_t target = -1;
			int32_t group = -1;  // >= 0: candidate; only the nearest rule of each group is used
			bool body = true;    // used for an anchors.json "actions" rule (body offset)
			bool hand = true;    // used for a "handActions" rule (arm IK)
		};

		int32_t threadID = -1;
		std::string nodeID;
		std::vector<RE::ActorHandle> actors;
		std::vector<RawAction> actions;

		// SexLab: animation tags (lower case) and position genders (0 male, 1 female, 2 male
		// creature, 3 female creature, -1 unknown); expanded into candidate actions via
		// anchors.json "sexlabTags"
		std::vector<std::string> tags;
		std::vector<int32_t> genders;
		// SexLab P+: tags of each position in the current stage (lower case), which carry roles
		// (aVaginal / pVaginal ...); expanded via anchors.json "sexlabPositionTags" first, the
		// stage / scene tags above are the fallback
		std::vector<std::vector<std::string>> positionTags;
		// SexLab: every tag of the scene and its stage (lower case), matched against [SexLab] sSkipHeightTags
		std::vector<std::string> sceneTags;
		// Flower Girls: animation group (lower case, e.g. "missionary_1"); anchors.json
		// "flowerGirlsGroups" can replace the tags guessed from it
		std::string flowerGirlsGroup;

		// OStim furniture: type id, then its super types (lower case); empty = no furniture
		std::vector<std::string> furnitureTypes;
		RE::ObjectRefHandle furniture;

		// OStim listeners run on OStim's worker threads, where GetHandle() may allocate a handle
		// table slot (furniture refs usually have none yet) and race the main thread. They record
		// form ids only; DrainEvents turns them into actors / furniture on the main thread.
		std::vector<RE::FormID> actorIDs;
		RE::FormID furnitureID = 0;

		// OStim: height each actor was animated for (scene .json "scale"); empty = all 1.0
		std::vector<float> sceneScales;
		// OStim: where each actor stands relative to the scene center before the user's alignment
		// (scene .json "offset": x, y, z, r degrees); empty = unknown (SexLab, file not found)
		std::vector<std::array<float, 4>> sceneLayout;
	};

	class Aligner
	{
	public:
		static Aligner& Get()
		{
			static Aligner instance;
			return instance;
		}

		// any thread
		void OnNodeChanged(SceneSnapshot a_snapshot);
		void OnThreadStop(int32_t a_threadID);

		// any thread, returns at once: for framework listeners that run inside the framework's
		// own event loop (OStim calls node-changed listeners while it iterates its listener list,
		// on a Papyrus VM thread for WarpTo). The work runs at the start of the next Update.
		// a_resolveSceneFiles: fill sceneScales / sceneLayout from the OStim scene file there.
		void QueueNodeChanged(SceneSnapshot a_snapshot, bool a_resolveSceneFiles);
		void QueueThreadStop(int32_t a_threadID);

		// main thread, once per frame
		void Update(float a_delta);

		// main thread: drop every offset (used when the plugin gets disabled entirely)
		void RestoreAll();
		void RequestRestoreAll() { _restoreRequested.store(true); }
		void RequestVRReadback() { _vrReadRequested.store(true); }

		// after an actor's animation update: bend the legs of actors we lowered
		void OnActorAnimated(RE::Actor* a_actor);
		void OnPostAnimation(RE::Actor* a_actor);
		// diagnostic (main thread): is our direct offset in this actor's skeleton right now?
		// -1 = we have none written, 1 = in place, 0 = wiped (the animation rewrote NPC Root since our write)
		int OwnOffsetState(RE::FormID a_actor) const;
		bool HasIKRequests() const { return _ikCount.load(std::memory_order_relaxed) != 0; }

		// hotkey pause: while paused every correction fades out and the skeleton is left untouched
		bool TogglePause() { return _paused = !_paused; }
		bool IsPaused() const { return _paused.load(std::memory_order_relaxed); }

		// apply changed settings to the scenes that are running right now (menu)
		void ApplySettings(const Settings& a_settings);

		// menu "Running scenes": what runs now, and the manual override of who moves
		struct SceneView
		{
			struct Actor
			{
				std::string name;
				float height = 1.0f;
				bool creature = false;
				bool fixedCreature = false;
				bool player = false;
				std::string pose;  // standing / kneeling / lying / lifted
				RE::NiPoint3 offset{};
				int8_t role = 0;
				bool noArms = false;  // arm IK off for this actor (manual override)
				int8_t poseOverride = 0;  // Overrides::Pose set by hand (0 = read from the bones)
				bool noLegs = false;  // leg IK off for this actor (manual override)
				bool noNeck = false;  // neck IK off for this actor (manual override)
			};
			int32_t threadID = -1;
			std::string nodeID;
			std::string key;        // animation the override can be remembered for
			std::string heights;    // height combination of the cast ("100,92"); empty until measured
			bool off = false;
			int8_t remembered = 0;  // 0 = not remembered, 1 = for the animation, 2 = for these heights only
			std::string rules;      // rules in use (log summary)
			std::vector<Actor> actors;
		};
		std::vector<SceneView> RunningScenes();
		// any thread: set the override of a running scene; a_remember (SceneView::remembered)
		// stores it for its animation or for its animation at the current heights
		void SetOverride(int32_t a_threadID, bool a_off, const std::vector<int8_t>& a_roles, const std::vector<int8_t>& a_noArms, const std::vector<int8_t>& a_poses, const std::vector<int8_t>& a_noLegs, const std::vector<int8_t>& a_noNeck, int8_t a_remember);

	private:
		struct ArmState
		{
			RE::NiPointer<RE::NiAVObject> upper, lower, end, finger;
			bool resolved = false;
			bool written = false;
			RE::NiMatrix3 origU{}, origL{}, origE{};   // animation pose before our edit
			RE::NiMatrix3 wroteU{}, wroteL{}, wroteE{}; // what we wrote
			RE::NiPoint3 delta{};                       // smoothed hand correction (world)
			float weight = 0.0f;
			std::string target;                         // for the log
			RE::NiPointer<RE::NiAVObject> targetBone;   // bone the hand aims at (log)
			float lastError = 0.0f;
			RE::NiPoint3 gap{};  // hand - target at reference height (log)
			float swivel = 0.0f;
			float wristBend = 0.0f;
			float wristTwist = 0.0f;  // log: twist the animated hand orientation would need
			bool engaged = false;     // touching (hysteresis: engage within reach, let go beyond release)
			bool unsafeSkin = false;  // a worn mesh skins this arm through transforms we can't move (see SkinBlocksArm)
			float skinCheckTimer = 0.0f;
			// hand resting on the actor's own leg: the bone it rests on and the palm in that bone's space,
			// taken from the animated pose just before the leg IK moves the legs (empty = not resting)
			RE::NiPointer<RE::NiAVObject> ownBone;
			RE::NiPoint3 ownLocal{};
		};

		struct SpineState
		{
			std::array<RE::NiPointer<RE::NiAVObject>, 2> bones;  // Spine1, Spine2
			bool resolved = false;
			bool written = false;
			std::array<RE::NiMatrix3, 2> orig{}, wrote{};
			float angle = 0.0f;  // log
		};

		// [LegIK] fKneelSink: a kneeler sat back toward the heels leans forward at the lower spine so the
		// head goes back over the partner
		struct LeanState
		{
			RE::NiPointer<RE::NiAVObject> bone;  // Spine (Spn0)
			bool resolved = false;
			bool written = false;
			RE::NiMatrix3 orig{}, wrote{};
			RE::NiPoint3 mouthMove{};  // how far the lean moved the mouth this frame (world)
			float angle = 0.0f;        // log
		};

		// neck IK: Neck and Head turn so the mouth reaches what the body offset couldn't line up
		struct NeckState
		{
			std::array<RE::NiPointer<RE::NiAVObject>, 2> bones;  // Neck, Head
			RE::NiPointer<RE::NiAVObject> mouth;                 // contact point ("mouth" anchor, Head or below)
			bool resolved = false;
			bool written = false;
			std::array<RE::NiMatrix3, 2> orig{}, wrote{};
			RE::NiPoint3 delta{};     // smoothed mouth correction (world)
			float weight = 0.0f;
			float angle = 0.0f;       // log
			float lastError = 0.0f;   // log
			RE::NiPoint3 gap{};       // mouth - target at reference height (log)
			std::string target;       // log
			float torsoRise = 0.0f;   // lying actors: head z - pelvis z, x scale (log; NaN = not lying)
			float faceZ = 0.0f;       // lying actors: vertical part of the face direction (log; NaN = unknown)
			float headHeight = 0.0f;  // lying actors: head above floor/surface, x scale (log)
			RE::NiPoint3 manualLogged{};  // manual move the mouth goal last logged as followed (log)
		};

		struct ActorState
		{
			RE::ActorHandle handle;
			RE::FormID formID = 0;
			std::string name;  // display name (menu)
			RE::NiPointer<RE::NiAVObject> npcNode;
			std::unordered_map<std::string, RE::NiPointer<RE::NiAVObject>> boneCache;
			VRPlayerPlacement vrPlacement;
			uint32_t vrStatusLogged = 0;
			bool placeVR = false;
			bool vrPinned = false;
			bool written = false;
			RE::NiPoint3 appliedLocal{};  // our share of npcNode->local.translate
			RE::NiPoint3 lastWritten{};   // full local.translate of writeNode we wrote last time
			// node our direct (non-NST) offset goes into: "NPC Root" (the animation rewrites it every
			// frame, so mods that edit the "NPC" node never take our offset into their base), the "NPC"
			// node in VR (its post-animation leg IK runs after the animation would have wiped NPC Root)
			RE::NiPointer<RE::NiAVObject> writeNode;
			RE::NiPoint3 writtenNodeLocal{};  // appliedLocal as written, in writeNode's local space
			RE::NiPoint3 currentWorld{};  // smoothed world-space offset in effect
			RE::NiPoint3 sampleSum{};
			RE::NiPoint3 offsetWorld{};   // currentWorld as a world displacement (currentWorld is in stage space on an NST stage)
			// NSFW Scene Tilt: our offset is held by its stage as our share (appliedLocal = the share, written = false)
			bool staged = false;
			bool nstLost = false;  // NST let go of this actor's node on a stage that goes on: written directly until NST takes it back
			uint64_t stageEpoch = 0;
			uint64_t stageRevision = 0;
			bool stageRejectLogged = false;

			// per-frame scratch
			RE::NiAVObject* root = nullptr;
			RE::NiAVObject* parent = nullptr;
			RE::NiPoint3 prevWorld{};  // our offset in effect, in solve space (= world, or NST stage space)
			RE::NiPoint3 heelWorld{};  // world-space heel lift in effect (NiOverride's + the part we restore)
			RE::NiPoint3 restoreWorld{};  // world-space heel lift we add back (OStim removed it, actor stands)
			float shoeHeel = 0.0f;        // heel height of the worn shoes (HH_OFFSET / SDTA), NPC-local units
			float restoreLocal = 0.0f;    // smoothed heel restore, parent-local z
			int shoeTimer = 0;            // frames until the shoes are checked again
			float height = 1.0f;
			float measuredHeight = 1.0f;  // skeleton scale before the creature override
			float sceneScale = 1.0f;      // height the animation was made for (OStim scene "scale")
			// skeleton scale relative to the height the animation expects: the part to correct
			float RefRatio() const { return height / sceneScale; }
			bool isPlayer = false;
			bool vrPlayer = false;        // the player in Skyrim VR: measured from the visible skeleton
			RE::NiPoint3 base{};          // world base of the actor: its 3D root, or "NPC Root" for the VR player
			bool creature = false;        // non-human skeleton/race: never moved, the reference of the scene, unless it has a biped rig
			std::shared_ptr<const BipedRig> rig;  // [Creatures] bBipedIK: resolved biped bone names (null = human, or a fixed creature)
			float unscaledLegLength = 0.0f;
			std::array<float, 2> ankleZ{}, toeZ{};
			bool bipedArmLogged = false, bipedNeckLogged = false;
			const BipedRig& Bones() const { return rig ? *rig : BipedRig::Human(); }
			bool FixedCreature() const { return creature && !rig; }
			std::string race;             // race editor ID (log)
			float supportHeight = 0.0f;  // lowest foot/calf bone above the actor's base
			bool grounded = true;
			bool groundedLatch = false;  // grounded at some point in this stage
			bool ikFailLogged = false;
			bool nanLogged = false;      // a non-finite offset/hand target was dropped (logged once)
			// NPC node write (default): node value before our first write, and how many frames in a row
			// another mod changed the node under our offset (a mod that re-bases on every foreign change
			// would bake our offset into its own base each frame: the actor sinks further and further)
			RE::NiPoint3 npcBefore{};
			int foreignFrames = 0;
			bool kneeling = false;       // knees on the floor with the hips up (kneeling / sitting on heels)
			bool kneelingLatch = false;
			bool lying = false;          // pelvis or chest on the floor
			bool lyingLatch = false;
			bool poseForced = false;     // pose class set by hand (manual override)
			float latchWrongFor = 0.0f;  // seconds the pose has clearly contradicted the latched class
			float kneelRiseMax = 0.0f;   // how far the hips can rise before the thighs are upright
			// [LegIK] fKneelSink: how far the hips can sit back toward the heels, and the animated thigh
			// (hip relative to the knee: up, along kneelDir, across) and torso it is measured from
			float kneelSinkMax = 0.0f;
			float kneelV0 = 0.0f, kneelHz = 0.0f, kneelPerp = 0.0f, kneelThigh = 0.0f, kneelTorso = 0.0f;
			// the animated torso (Spine0 -> head) seen along the forward direction (-kneelDir) and up:
			// a torso already leaning toward the partner drops more for the same forward lean
			float kneelTorsoFwd = 0.0f, kneelTorsoUp = 0.0f;
			bool kneesDown = false;       // knees on the floor but not kneeling upright (on all fours)
			RE::NiPoint3 kneelDir{};      // horizontal, knee -> foot (solve space): where the hips go back to
			float kneelSinkLogged = 0.0f;
			// sitting back on furniture: the knees our IK holds read off the animation by the IK's error, and
			// a lift measured from them grew the sink, which grew the lift (bed: up to fMaxLift, bobbing with
			// every thrust). While sinking, the own lift stays what it was when the sink began
			bool kneelSinkOn = false;
			float kneelLiftHeld = 0.0f;
			RE::NiPoint3 leanBackWorld{}; // hips moved back this far this frame (world): the lean takes the head forward by it
			// horizontal hip shift that keeps the planted knee at thigh length when the hips go down by a_drop
			float KneelBack(float a_drop) const
			{
				const float v = kneelV0 - a_drop;
				const float hn2 = kneelThigh * kneelThigh - v * v - kneelPerp * kneelPerp;
				return hn2 > 0.0f ? std::max(0.0f, std::sqrt(hn2) - std::fabs(kneelHz)) : 0.0f;
			}
			// how far the head goes down when the upper body leans forward (at Spine0) far enough to take
			// the head a_back forward: the torso swings on its own radius from its animated lean, up to
			// a_maxLean further
			float KneelLeanDrop(float a_back, float a_maxLean) const
			{
				const float rho = std::sqrt(kneelTorsoFwd * kneelTorsoFwd + kneelTorsoUp * kneelTorsoUp);
				if (rho < 1.0f) {
					const float L = std::max(kneelTorso, 1.0f);
					const float b = std::min(a_back, 0.95f * L);
					return L - std::sqrt(L * L - b * b);
				}
				const float t0 = std::atan2(kneelTorsoFwd, kneelTorsoUp);
				const float t1 = std::min({ std::asin(std::clamp((kneelTorsoFwd + a_back) / rho, -1.0f, 1.0f)), t0 + a_maxLean, 1.5f });
				return std::max(0.0f, kneelTorsoUp - rho * std::cos(std::max(t1, t0)));
			}
			// surface probe (collision under the bones): world z of the surface under each of
			// kProbeBones (NaN = nothing found), refreshed during the stage's sampling window
			std::array<float, 6> surface{};
			std::array<std::string, 6> surfaceRef{};  // what was hit (log)
			// where surface[k] is the scene furniture and that is an invisible marker: the real surface
			// under it (NaN otherwise); sunk bodies are lifted out of this one, not out of the marker box
			std::array<float, 6> surfaceBelow{};
			std::array<std::string, 6> surfaceBelowRef{};  // (log)
			bool probed = false;
			bool seated = false;         // resting on a raised surface (chair, bed, table); counted as lying
			// pelvis at the animation's reference height (own scale and heels taken out): tells who sits
			// on the seat and who sits on that partner's lap, whatever the actors' heights
			RE::NiPoint3 pelvisRef{};
			bool pelvisRests = false;    // pelvisRef is within fRestHeight of a raised surface
			bool onLap = false;          // above a partner whose pelvis rests on the seat
			float lift = 0.0f;           // how far the body must go up to leave the surface it sank into
			float liftShared = 0.0f;     // part of lift taken from a lifted partner ([Furniture] bLiftPartners)
			float seatDropLogged = 0.0f; // last logged lowering onto the seat ([Furniture] bSeatDrop)
			bool onFurniture = false;    // a foot or knee rests on the scene's furniture (probe)
			std::string heights;         // classification inputs relative to the scene base (log)
			float ikLift = 0.0f;         // world z the leg IK moved the planted knees/feet up last frame (lift)
			bool skelWarned = false;     // diagnostic: skeleton far above/below the actor was logged
			float skelWarnedDz = 0.0f;   // ... at this NPC Root height relative to the 3D root
			// [LegIK] bKeepFeetOnFloor: floor (collision) under each foot, probed when the actor moved
			std::array<float, 2> footFloor{ std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::quiet_NaN() };
			RE::NiPoint3 footProbePos{ 1e9f, 1e9f, 1e9f };  // actor root position at the last foot probe
			int footProbeTimer = 0;
			int8_t sampleCls = 0;        // pose class at the last stage sample (0 = none yet)
			float sampleLift = 0.0f;     // lift at the last stage sample
			float standLift = 0.0f;      // smoothed lift of a standing actor onto the furniture top (feet go along)
			float footRaise = 0.0f;      // smoothed world z the planted feet are raised to stand on the floor
			float footRaiseApplied = 0.0f;  // ... as used by the leg IK last frame
			float footRaiseLogged = 0.0f;
			float footRaiseTarget = 0.0f;
			float legSpread = 0.0f;        // [LegIK] fSpreadShare: outward foot shift in effect (world units)
			float legSpreadLogged = 0.0f;
			float lowered = 0.0f;        // how far below the highest grounded partner the framework placed the actor
			// ... and the mirror case: placed ABOVE the lowest grounded partner (feet in the air);
			// the planted feet reach down to the floor below on tiptoe ([LegIK] bKeepFeetOnFloor)
			float raised = 0.0f;
			std::array<float, 2> footBelow{ std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::quiet_NaN() };
			RE::NiPoint3 dropProbePos{ 1e9f, 1e9f, 1e9f };
			int dropProbeTimer = 0;
			float footDropTarget = 0.0f;  // world z between the planted feet and the floor below them
			float footDrop = 0.0f;        // ... smoothed
			float footDropLogged = 0.0f;
			// [ArmIK] bFollowManualMove: how far the user moved the actor away from where the scene
			// puts it (OStim's alignment menu, SexLab's position adjust), world
			std::array<float, 4> layout{};  // scene .json offset (x, y, z, r degrees)
			RE::NiPoint3 layoutBase{};      // no known layout: base at the start of the stage
			RE::NiPoint3 manual{};
			RE::NiPoint3 manualLogged{};
			// tiptoe (kiss): world z the body went up, and the foot rotations we wrote
			float tiptoe = 0.0f;
			float tiptoeLogged = 0.0f;
			float tiptoeCapLogged = -1.0f;
			// may go up by straightening the knees (partner can't move vertically), feet kept flat
			bool kneeRise = false;
			bool oralTip = false;         // ... and, for oral, on tiptoe for what the knees can't reach
			float legRiseCap = 0.0f;      // how far straightening the knees raises it (this frame)
			float riseCapLogged = -1.0f;
			bool tipWritten = false;
			std::array<RE::NiPointer<RE::NiAVObject>, 2> tipFoot;
			std::array<RE::NiMatrix3, 2> tipLocal{};
			std::array<ArmState, 2> arms;
			SpineState spine;
			NeckState neck;
			LeanState lean;
			std::unordered_map<std::string, std::vector<RE::NiPointer<RE::NiAVObject>>> targetCache;
		};

		struct HandRule
		{
			int32_t a = -1;  // whose hands
			int32_t b = -1;  // whose body part
			std::string target;
			std::string action;
		};

		struct Constraint
		{
			int32_t a = -1;
			int32_t b = -1;
			std::string anchorA;
			std::string anchorB;
			float weight = 1.0f;
			std::string action;
			int32_t group = -1;
		};

		struct ThreadState
		{
			int32_t threadID = -1;
			std::string nodeID;
			Settings settings;
			std::vector<ActorState> actors;
			std::vector<Constraint> constraints;
			std::vector<HandRule> handRules;
			float timer = 0.0f;
			uint32_t samples = 0;
			bool sampleLogged = false;
			bool vrPlacementLogged = false;
			float verboseTimer = 0.0f;
			float ppaProbeTimer = 0.0f;  // diagnostic: shaft-to-canal distance once per second
			int lastOk = -1;  // -1 unknown, 0 skipped, 1 updating
			std::string failReason;
			std::string picked;  // candidate rules in use (SexLab tags), for the log
			std::string pickNotes;  // why candidates were dropped / PPA contacts that were ignored, for the log
			int32_t carryLogged = -1;
			int32_t holdLogged = -1;  // hold fallback last logged: holder * 8 + held, -1 = off
			struct GroupLink
			{
				int32_t u = -1, p = -1;  // actor no rule reaches -> nearest other actor
				const char* boneU = nullptr;
				const char* boneP = nullptr;
				float dist = 0.0f;  // at reference height
			};
			std::vector<GroupLink> groupLinks;  // group fallback: chosen during settle + sampling, then kept for the stage
			std::string groupLogged;            // group fallback last logged
			std::string carryPairs;
			int32_t carryCarrier = -1, carryCarried = -1;  // carry fallback active this frame: the carrier's hands hold the carried body (arm IK)  // carry fallback: carrier arm bone -> nearest carried bone (log)  // carry fallback last logged: carried * 8 + carrier, -1 = off
			std::string heightSkipTag;  // non-empty: the scene was animated for these actors' heights (matched tag), no height alignment
			std::vector<std::string_view> candidateReason;
			std::vector<float> beyondReach;
			std::vector<bool> pickedLast;  // per constraint: candidate in use last frame (hysteresis)
			std::vector<std::string> furnitureTypes;  // OStim furniture type chain, empty = none
			std::string furnitureMatched;              // anchors.json entry used (log)
			Anchors::FurniturePolicy furniturePolicy;
			RE::ObjectRefHandle furniture;
			uint32_t probeFrame = 0;
			int remeasured = 0;
			bool apart = false;  // the stage's contacts are all far apart (idle pose, animation not playing yet): no correction, not measured
			// stage mode: the settled offsets of stages already seen in this scene (same cast): a stage
			// entered again starts from them at once instead of waiting for settle + sampling (OStim goes
			// back and forth between the same stages; on a bed the lift changed late on every switch)
			struct StageMemo
			{
				std::vector<RE::FormID> ids;
				std::vector<RE::NiPoint3> offsets;
			};
			std::unordered_map<std::string, StageMemo> stageMemo;
			const StageMemo* memo = nullptr;  // this stage's memo while it is being measured again
			int resampled = 0;   // stage samples restarted because a class / lift changed while sampling  // stage measurements restarted because a latched class was a transition pose
			// NSFW Scene Tilt: stage of this frame (stage.ready = solve in stage space, NST owns the NPC node)
			NST::Frame stage;
			NST::Frame lastStage;  // the last READY stage (kept while NST has let go of some actors)
			std::chrono::steady_clock::time_point stageWaitSince{};
			bool stageWasReady = false;
			uint64_t stageEpoch = 0;
			uint64_t stageRevision = 0;
			std::string stageWait;  // last logged reason for waiting
			bool layoutKnown = false;  // OStim scene layout read: manual moves measured against it

			// manual override (menu "Running scenes", overrides.json): no correction at all, or a
			// role per position (Overrides::Role). Kept for the whole thread unless it came from
			// overrides.json for another animation or another height combination.
			std::string overrideKey;
			std::string heightKey;  // cast heights (Overrides::HeightsOf), set on the first update
			bool off = false;
			int8_t remembered = 0;  // SceneView::remembered
			std::vector<int8_t> roles;
			std::vector<int8_t> noArms;  // per position: 1 = arm IK off for that actor
			int8_t Role(size_t a_i) const { return a_i < roles.size() ? roles[a_i] : int8_t{ 0 }; }
			bool NoArms(size_t a_i) const { return a_i < noArms.size() && noArms[a_i] != 0; }
			std::vector<int8_t> poses;  // per position: Overrides::Pose set by hand
			int8_t Pose(size_t a_i) const { return a_i < poses.size() ? poses[a_i] : int8_t{ 0 }; }
			std::vector<int8_t> noLegs;  // per position: 1 = leg IK off (solved as with leg IK off for that actor)
			std::vector<int8_t> noNeck;  // per position: 1 = neck IK off for that actor
			bool NoLegs(size_t a_i) const { return a_i < noLegs.size() && noLegs[a_i] != 0; }
			bool NoNeck(size_t a_i) const { return a_i < noNeck.size() && noNeck[a_i] != 0; }
			void RestartSampling()
			{
				timer = 0.0f;
				samples = 0;
				sampleLogged = false;
				for (auto& a : actors) {
					a.sampleSum = {};
				}
			}
		};

		Aligner() = default;

		bool UpdateThread(ThreadState& a_state, float a_delta);
		bool UpdateStage(ThreadState& a_state);  // NSFW Scene Tilt's stage for this frame; false = wait
		static RE::NiAVObject* FindBone(ActorState& a_actor, const std::string& a_anchor, const Anchors& a_anchors);
		static bool PPAAllows(const ThreadState& a_state, const Constraint& a_c, std::string& a_note);
		static inline std::atomic<bool> s_penisBase{ true };  // [PPA] bPenisBase (read by FindBone)
		void LogActor(const ThreadState& a_state, size_t a_index, RE::Actor* a_actor, RE::NiAVObject* a_root, const ActorState& a_s);
		static bool IsCreature(RE::Actor* a_actor, const Anchors& a_anchors, std::string& a_race);
		void Restore(ActorState& a_actor);
		void ProbeSurfaces(ActorState& a_actor, RE::Actor* a_ref, float a_maxRise, const RE::TESObjectREFR* a_seeThrough = nullptr, bool a_seatAtRef = false);
		void UpdateArms(ThreadState& a_state, float a_delta);
		void UpdateManualMoves(ThreadState& a_state);
		static void ReleaseArm(ArmState& a_arm);
		static void CaptureOwnLegTouch(ThreadState& a_state, size_t a_index);
		static void ReleaseSpine(SpineState& a_spine);
		static void RemoveDirectOffset(ActorState& a_actor);
		void UpdateNecks(ThreadState& a_state, float a_delta);
		static void ReleaseNeck(NeckState& a_neck);
		static void ReleaseLean(LeanState& a_lean);
		bool _neckLogged = false;
		const std::vector<RE::NiPointer<RE::NiAVObject>>& HandTargets(ActorState& a_actor, const std::string& a_name);
		bool _armLogged = false;
		void SetIK(RE::FormID a_id, const RE::NiPoint3& a_offsetLocal, bool a_kneel, const std::shared_ptr<const BipedRig>& a_rig, const LegIK::Spread* a_spread = nullptr);
		void ClearIK(RE::FormID a_id);

		struct IKEntry
		{
			std::shared_ptr<const BipedRig> rig;
			RE::NiPoint3 offsetLocal{};
			bool kneel = false;    // IK mode used last time
			bool applied = false;  // the anim hook bent the legs at least once for this request
			RE::NiPointer<RE::NiAVObject> calf;
			RE::NiMatrix3 calfLocal{};
			float footError = 0.0f;
			float spread = 0.0f;   // outward foot shift of the last solve (re-bent with the same value)
			LegIK::Spread request;
			bool logged = false;
			bool failLogged = false;
			bool poseStored = false;
			RE::NiPointer<RE::NiAVObject> poseRoot;
			std::array<RE::NiPointer<RE::NiAVObject>, 6> bones;
			std::array<RE::NiMatrix3, 6> original{}, wrote{};
			uint32_t persisted = 0;
			uint32_t overwritten = 0;
		};
		static bool ReleaseLegs(IKEntry& a_entry);
		std::mutex _ikLock;
		std::unordered_map<RE::FormID, IKEntry> _ik;
		std::atomic<size_t> _ikCount{ 0 };
		std::atomic<uint32_t> _animCalls{ 0 };
		std::atomic<bool> _updateActive{ false };
		std::atomic<uint32_t> _postCalls{ 0 }, _postApplied{ 0 }, _postFailed{ 0 }, _postOverlap{ 0 };
		std::atomic<bool> _gamePaused{ false };     // also read by the animation callback
		uint32_t _pausedFrames = 0;
		std::atomic<bool> _vrMovePlayer{ false };
		std::atomic<int> _vrReapply{ 0 };  // [VR] iLegIKReapply in effect (read by the post-animation callback)
		std::atomic<bool> _paused{ false };
		bool _ikLogged = false;

		std::atomic<bool> _restoreRequested{ false }, _vrReadRequested{ false };
		std::mutex _lock;

		struct QueuedEvent
		{
			bool stop = false;
			bool resolveSceneFiles = false;
			int32_t threadID = -1;
			SceneSnapshot snapshot;
		};
		std::mutex _eventLock;  // only guards _events, never held while working
		std::vector<QueuedEvent> _events;
		void DrainEvents();
		static void ResolveRefs(SceneSnapshot& a_snapshot);
		std::unordered_map<int32_t, ThreadState> _threads;
		std::vector<ActorState> _pendingRestore;
		std::unordered_set<RE::FormID> _rootFallback;  // actors switched to NPC Root writes this session (main thread)
		// diagnostic: skeleton position of each actor shortly after its scene ended
		struct PostStopCheck
		{
			RE::ActorHandle handle;
			RE::FormID formID = 0;
			int32_t threadID = 0;
			float wait = 0.0f;
			int step = 0;
		};
		std::vector<PostStopCheck> _postStop;
		Anchors _anchors;
		bool _anchorsLoaded = false;
	};
}
