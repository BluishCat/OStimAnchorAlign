#pragma once

namespace OAA::LegIK
{
	struct LegNames
	{
		RE::BSFixedString thigh, calf, foot, toe;
	};
	using LegPair = std::array<LegNames, 2>;
	const LegPair& DefaultLegs();

	// NaN/inf guards: nothing non-finite is ever written into a bone (a NaN transform makes the
	// skinned meshes that use the bone vanish)
	bool Finite(const RE::NiPoint3& a_v);
	bool Finite(const RE::NiMatrix3& a_m);
	// number of bone rotations refused because they were not finite, since the last call
	uint32_t TakeRejected();

	struct Result
	{
		bool applied = false;
		RE::NiMatrix3 calfLocal{};  // what we wrote into the left calf (to check it survives the frame)
		RE::NiAVObject* calf = nullptr;
		float footError = 0.0f;     // distance between the planted target and the solved foot (left leg)
		float spread = 0.0f;        // how far each planted foot was moved outward (world units, both feet alike)
		float spreadWanted = 0.0f;  // ... before the angle / obstacle limits
		int spreadLimit = 0;        // what limited it: 0 none, 1 stance angle, 2 partner's leg, 3 feet at different heights
	};

	// Wider stance for a lowered standing actor: besides bending the knees, the planted feet move
	// outward (along the hip line), so the hips come down with less knee bend, the way people
	// stand to get down to a shorter partner. Both feet move by the same amount, so the hips stay
	// centred.
	struct Spread
	{
		float share = 0.0f;      // share of the leg shortening done by spreading (0 = off)
		float maxAngle = 0.0f;   // radians: a leg never stands wider than this from vertical (front view)
		float minDrop = 0.0f;    // world units: this much shortening is left to the knees alone
		float footLevel = 0.0f;  // world units: feet further apart in height than this = no spread (one leg lifted)
		float clearance = 0.0f;  // world units: a moved foot keeps this far (horizontally) from every obstacle
		float obstacleHeight = 0.0f;  // world units: only obstacles at most this far above the foot count (a carried partner's dangling legs don't)
		std::vector<RE::NiPoint3> obstacles;  // partners' feet and calves, world
		float prev = 0.0f;       // spread used last frame
		float follow = 1.0f;     // 0..1: how far it moves toward the new value this frame (0 = keep prev)
	};

	enum class Mode
	{
		kStand,  // feet planted, body lowered: bend the knees (two-bone IK)
		kKneel   // knees and feet planted, body raised: swing the thighs up around the knees
	};

	// Bends both legs so the planted parts stay where the animation put them, while the whole body
	// is shifted by a_offsetLocal (the translation we added to the skeleton's "NPC" node).
	// Call after the actor's animation pose has been written for this frame.
	// a_spread (kStand only): also widen the stance, see Spread.
	Result Apply(RE::NiAVObject* a_root, const RE::NiPoint3& a_offsetLocal, Mode a_mode, std::string* a_failInfo = nullptr,
		const Spread* a_spread = nullptr, const LegPair* a_legs = nullptr);

	// Two-bone IK for a chain upper -> lower -> end (helper nodes in between are fine): moves the end
	// effector to a_target, keeping the joint bending the way the animation bends it (a_fallbackPole
	// when the chain is straight) and the end's world orientation. Returns the remaining distance.
	// a_endFollow: 0 = the end keeps its animated world orientation, 1 = it turns with the lower bone.
	// a_maxEndAngle (radians): the end never deviates more than this from its animated orientation
	// relative to the lower bone (keeps wrists from bending unnaturally). The deviation is split into
	// bend (swing) and twist around the forearm: a_twistKeep (0..1) is the share of the twist kept.
	// a_wristAngle / a_twistAngle receive the bend and twist the animated orientation would need.
	float Reach(RE::NiAVObject* a_upper, RE::NiAVObject* a_lower, RE::NiAVObject* a_end, const RE::NiPoint3& a_target,
		const RE::NiPoint3& a_fallbackPole, float a_endFollow = 0.0f, float a_maxEndAngle = 4.0f, float a_swivel = 0.0f,
		float* a_wristAngle = nullptr, float a_twistKeep = 1.0f, float* a_twistAngle = nullptr);

	// Tiptoe: the body was raised by a_drop (world z). Pitches each foot down around the ankle so
	// the ball of the foot (toe bone) goes back down by a_drop, at most a_maxAngle radians, while
	// the toes keep their world orientation (flat on the floor). Call after the pose and our body
	// offset are in the world transforms.
	// Only feet whose ball the animation puts on the floor (within a_plantMax of a_floorZ before the
	// raise) are pitched, and never steeper than a_minPitch (ankle -> ball below horizontal, a
	// negative angle), so a foot the animation already put on tiptoe isn't turned into pointe.
	struct TiptoeResult
	{
		float angle = 0.0f;  // larger foot pitch applied (radians), 0 = nothing written
		std::array<RE::NiAVObject*, 2> foot{};
		std::array<RE::NiMatrix3, 2> footLocal{};
		// log: animated ankle -> ball pitch (degrees), ball height above the floor before the raise
		std::array<float, 2> pitch0{}, ball{}, applied{};
	};
	TiptoeResult Tiptoe(RE::NiAVObject* a_root, float a_drop, float a_maxAngle, float a_floorZ, float a_plantMax, float a_minPitch);

	// How far the body can go up on tiptoe with the balls of the feet staying where they are: the
	// smallest rise over the planted feet before ankle -> ball reaches a_minPitch. a_raised = how far
	// the pose is already raised (subtracted from the ball height). -1 = no foot on the floor.
	float TiptoeCapacity(RE::NiAVObject* a_root, float a_raised, float a_floorZ, float a_plantMax, float a_minPitch, float a_liftMax);

	// How far the hips can go up with the ankles staying where they are, by straightening the knees
	// up to a_reach of the full leg length (smallest over both legs; 0 = already straight).
	float LegExtendCapacity(RE::NiAVObject* a_root, float a_reach, std::string* a_info = nullptr, const LegPair* a_legs = nullptr);

	bool IsAncestorOf(RE::NiAVObject* a_ancestor, RE::NiAVObject* a_node);

	// Rotates a_node (in world space, around its own position) so that the world point a_from moves
	// toward a_to by a_fraction of the angle between them, at most a_maxAngle radians. Returns the
	// angle applied.
	float SwingToward(RE::NiAVObject* a_node, const RE::NiPoint3& a_from, const RE::NiPoint3& a_to, float a_fraction, float a_maxAngle);
}
