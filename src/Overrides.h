#pragma once

namespace OAA::Overrides
{
	// Manual override of who moves, set per running scene in the in-game menu ("Running scenes").
	// Roles are per position (actor index of the scene), so a remembered entry fits every cast.
	enum Role : int8_t
	{
		kAuto = 0,  // the solver decides (iMoveMode, poses)
		kStay = 1,  // never moved: stays where the framework put it (hands and neck still reach)
		kTake = 2,  // takes the whole body correction: the others stay, the floor rules don't hold it
	};

	// pose class set by hand instead of read from the bone heights (fGroundedHeight, fLyingHeight,
	// fKneelHeight x scale), which can tip either way with the actor's height in the same scene
	enum Pose : int8_t
	{
		kPoseAuto = 0,
		kPoseStanding = 1,  // feet on the floor: only goes down (knees bend)
		kPoseKneeling = 2,  // knees on the floor, hips up
		kPoseLying = 3,     // pelvis or chest on the floor / a seat: not moved up or down
		kPoseLifted = 4,    // off the floor (held, carried): takes the height difference
		kPoseCount
	};

	struct Entry
	{
		bool off = false;           // no correction at all in this scene (body, legs, arms, neck)
		std::vector<int8_t> roles;  // per position; missing = kAuto
		std::vector<int8_t> noArms;  // per position: 1 = arm IK off for this actor; missing = 0
		std::vector<int8_t> poses;   // per position: Pose; missing = kPoseAuto
		std::vector<int8_t> noLegs;  // per position: 1 = leg IK off for this actor (moved as without leg IK); missing = 0
		std::vector<int8_t> noNeck;  // per position: 1 = neck IK off for this actor; missing = 0

		bool Empty() const
		{
			auto none = [](const std::vector<int8_t>& v) { return std::ranges::all_of(v, [](int8_t x) { return x == 0; }); };
			return !off && std::ranges::all_of(roles, [](int8_t r) { return r == kAuto; }) && none(noArms) &&
			       std::ranges::all_of(poses, [](int8_t x) { return x == kPoseAuto; }) && none(noLegs) && none(noNeck);
		}
	};

	// key of the animation a scene plays: SexLab = the animation / P+ scene (all its stages),
	// OStim = the scene id (OStim's "scene" is one stage)
	std::string KeyFor(int32_t a_threadID, const std::string& a_nodeID);

	// heights of the cast per position, in percent like OStim's alignment groups ("100,92")
	std::string HeightsOf(const std::vector<float>& a_heights);
	// key of an entry for one height combination: "<animation key>@<heights>"; looked up before
	// the animation-wide entry
	std::string WithHeights(const std::string& a_key, const std::string& a_heights);

	// remembered entry for this key (SKSE/Plugins/OStimAnchorAlign/overrides.json), if any
	std::optional<Entry> Find(const std::string& a_key);
	// remember (a_entry not empty) or forget (empty) the entry for this key; writes the file
	void Store(const std::string& a_key, const Entry& a_entry);

	std::string Describe(const Entry& a_entry);
}
