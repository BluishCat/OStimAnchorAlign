#pragma once

namespace OAA
{
	enum class Mode : int
	{
		kRealtime = 0,  // follow the per-frame correction (smoothed)
		kStage = 1      // average the correction over the first seconds of a stage, then hold it
	};

	enum class MoveMode : int
	{
		kSplit = 0,    // every actor moves an equal share
		kShorter = 1,  // shorter actors move, the tallest stays put
		kTaller = 2,   // taller actors move, the shortest stays put
		kNPCsOnly = 3  // the player stays put
	};

	// set only after the VR post-animation hook has been installed
	inline std::atomic<bool> g_vrPostAnimationHooked{ false };
	inline bool VRPostAnimationHooked() { return g_vrPostAnimationHooked.load(std::memory_order_relaxed); }

	struct Settings
	{
		bool enabled = true;
		Mode mode = Mode::kStage;
		float settleSeconds = 0.4f;
		float sampleSeconds = 1.5f;
		float smoothSeconds = 0.25f;
		MoveMode moveMode = MoveMode::kSplit;
		float strength = 1.0f;
		float horizontalScale = 1.0f;
		float verticalScale = 1.0f;
		float maxOffset = 40.0f;
		float minHeightDiff = 0.01f;
		float apartDistance = 40.0f;  // parts that should touch are further apart than this (horizontally): the animation isn't playing yet, no correction; 0 = off
		float groundedHeight = 20.0f;
		float groundedZMobility = 0.0f;
		bool legIK = true;
		float maxLegDrop = 25.0f;
		bool keepFeetOnFloor = true;  // feet of a standing actor below the floor (e.g. lowered with OStim's alignment) are planted on it
		bool kneelLift = true;
		float tiptoeMax = 8.0f;     // kiss: the shorter standing actor may go up this far on tiptoe (x height, 0 = off)
		float tiptoeShare = 0.35f;  // ... taking this share of the height gap (the taller one bends the rest)
		bool tiptoeSex = true;      // ... also for standing sex (penis to vagina/anus), not only kisses
		float kneelSink = 12.0f;     // a kneeling actor whose only rules are mouth contacts (kiss) may sit back toward the heels this far (x scale), upper body leaning forward; 0 = kneelers only go up
		float lyingMeet = 4.0f;      // two lying partners (rule between them) may leave the floor this far (x scale) up or down to meet, 0 = lying actors keep their height
		float standRiseMax = 15.0f;  // a standing/squatting actor whose partner can't move up or down (lying, creature) may
		                             // straighten its knees to go up this far (x height, feet stay flat; 0 = off)
		float spreadShare = 0.4f;     // a lowered standing actor also spreads its feet: share of the leg shortening (0 = off)
		float spreadMaxAngle = 20.0f; // degrees: widest stance per leg from vertical (front view)
		float spreadMinDrop = 2.0f;   // x height: this much is done by the knees alone before the feet spread
		float kneelRiseShare = 0.75f;
		float kneelHeight = 12.0f;
		float kneelMinHipHeight = 18.0f;
		float maxKneelRise = 15.0f;
		float lyingHeight = 22.0f;
		bool armIK = true;
		float handReach = 15.0f;
		float maxHandShift = 40.0f;
		float handSmoothSeconds = 0.12f;
		float wristFollow = 0.0f;
		float maxWristAngle = 45.0f;
		float elbowSwivel = 60.0f;
		float wristTwist = 0.0f;   // share of the animated wrist twist the hand keeps
		float handRelease = 1.3f;  // a touching hand lets go when it's this many x fReach away
		bool followManualMove = true;  // touching hands stay on when actors are moved by hand (alignment menu)
		bool followOwnLegs = true;  // hands resting on the actor's own knees / legs follow them when the leg IK moves them
		bool skipUnboundSkin = true;
		float spineLean = 0.5f;
		float maxSpineLean = 25.0f;
		float kneelTorsoUp = 15.0f;
		float breastUp = 0.0f;       // extra hand offset on breast targets (target's up axis, units at height 1.0)
		float breastForward = 0.0f;  // ... and forward axis (away from the chest)
		bool neckIK = true;              // turn neck/head so mouths meet what the body offset couldn't line up
		bool neckAllMouth = false;       // ... for every mouth rule, not just kissing (mouth to mouth)
		float neckMaxAngle = 30.0f;      // degrees, Neck + Head together
		float neckReach = 15.0f;         // mouth counts as touching within this (x scale) at reference height
		float lipDrop = 1.7f;            // mouth on a penis: the shaft goes this far below the head's magic node (the lips), head units; <0 = off
		float neckSmoothSeconds = 0.15f;
		float neckUpright = 30.0f;       // lying-class actors: head this far (x scale) above the pelvis = upright (sitting), turned
		float neckFaceDown = -0.4f;      // horizontal actors: face direction z at or below this = face down (on top), turned
		float neckHeadRest = 18.0f;      // ... unless the head is within this (x scale) of the floor/surface (lying prone)
		bool heelAware = true;  // treat high-heel lift as part of the height difference
		bool restoreHeels = true;  // give the heel lift back to standing actors when OStim removed it
		bool holdFallback = true;   // a stage with no contact rules where two standing actors hold each other (only hand actions such as holdingbody): keep their chests at the reference-height relation, like an embrace
		bool groupFallback = true;  // 3+ actors: an actor no rule reaches (the scene declares nothing between it and the others) keeps its nearest body contact at the reference-height relation
		bool carryFallback = true;  // a stage with no contact rules where a standing actor holds the other off the floor: align the carried actor to the carrier's arms
		bool sceneScale = true;    // OStim scenes made for a height difference ("scale" in the scene file) keep it
		bool creatures = true;       // align scenes with creatures (fixed creatures stay put, humans adapt)
		bool bipedIK = false;        // supported biped creatures (non-player) share the correction and get leg/arm/neck IK
		int creatureHeight = 0;      // creature height: 0 = animation reference (1.0), 1 = measured skeleton scale
		bool sexlab = true;          // align SexLab scenes (rules guessed from the animation tags)
		bool sexlabHands = true;     // ... including arm IK for hand tags (handjob, fingering)
		bool flowerGirls = true;     // align Flower Girls scenes (rules guessed from the animation group, like SexLab)
		float contactDistance = 20.0f;  // candidate rules only apply when their parts are this close at reference height
		std::vector<std::string> skipHeightTags{ "petite" };  // SexLab scenes with one of these tags were animated for the actors' height difference: no height alignment
		bool ppaFollow = true;       // with PPA's API: guessed penis rules (SexLab) use only the hole PPA targets / confirmed
		bool ppaPenisBase = true;    // with PPA loaded: the "penis" anchor is GenitalsBase (PPA bends Genitals01 and up)
		bool furniture = true;          // align OStim scenes on furniture (beds, chairs, tables ...)
		int surfaceProbe = 1;           // measure the surface under the body: 0 = never, 1 = furniture scenes, 2 = every scene
		float restHeight = 14.0f;       // pelvis/chest this close (at the animation's reference height) above a raised surface = sitting/lying on it
		float bodyClearance = 6.0f;     // pelvis/chest bone at least this far (x scale) above the surface, or the body is lifted
		float kneeClearance = 3.0f;     // ... knee bone of a kneeling actor
		float maxLift = 15.0f;          // largest lift out of a surface (x scale), 0 = never lift
		bool liftPartners = true;       // partners touching a lifted body go up with it
		bool seatDrop = true;           // an actor taller than the animation comes down onto the seat it floats above
		bool verbose = false;
		bool commandFile = false;  // [Debug] bCommandFile: run test commands from SKSE/OStimAnchorAlign_cmd.txt (development)
		bool nst = true;  // NSFW Scene Tilt's Stage API: align inside its tilted stage
		bool vrMovePlayer = false;  // opt in to VRIK locked-body alignment
		// VR needs a usable post-animation callback; otherwise lowering actors would sink their feet.
		bool vrLegIK = false;  // remains opt-in
		int vrLegIKReapply = 1;  // legacy INI key: 1 = post-animation IK, 0 = off
		bool LegIKOn() const { return legIK && (!REL::Module::IsVR() || (vrLegIK && vrLegIKReapply == 1 && VRPostAnimationHooked())); }
		int writeNode = 0;   // [Debug] iWriteNode: 0 = auto (NPC node, NPC Root for an actor whose NPC node another mod keeps rewriting), 1 = always NPC node, 2 = always NPC Root
		int updateHook = 1;  // 1 = run in Main::Update (main thread), 0 = directly in the HUD advance (legacy)
		uint32_t pauseKey = 0xC5;       // DirectInput scan code, 0 = none
		uint32_t pauseModifier = 0x2A;  // must be held with pauseKey, 0 = none
		uint32_t markKey = 0;           // writes "MARK" + the running scenes' stages to the log, 0 = none (End clashes with SexLab's end key)
		int language = 0;               // menu language: 0 = auto (game language), 1 = English, 2 = Japanese, 3 = translation file
		std::string languageFile;       // 3: file name (without .json) in SKSE/Plugins/OStimAnchorAlign/lang

		// Data/SKSE/Plugins/OStimAnchorAlign.ini; called on every scene change. Cached: the file is
		// read again only when its write time changes (manual edits and Save() are picked up).
		static Settings Load();
		static Settings ReadIni();  // always reads the file

		// Writes every value back to the INI (comments and layout are kept).
		void Save() const;
	};
}
