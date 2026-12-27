#pragma once

// NSFW Scene Tilt (TMS_NSFWSceneTilt.dll, by cashboxs) tilts the player's scene onto a sloped
// "virtual stage" by rotating each actor's "NPC" node, the same node we offset. Its Stage API
// (NSTStageAPI.h) lets us align inside that stage: while a stage is READY we solve in stage space
// and hand our NPC offset to NST (absolute, parent-local) instead of writing the node ourselves.
// Optional: without NST, its exports, or [NST] bEnabled, everything stays as before.
namespace OAA::NST
{
	// kPostPostLoad / kDataLoaded: resolve the exports (once)
	void Connect();

	// the DLL is loaded and every export we need resolved
	bool Available();

	// Synchronised access for one frame (NST_BeginStageScope / NST_EndStageScope). No-op without NST.
	// Main thread only; never hold it across frames.
	class Scope
	{
	public:
		Scope();
		~Scope();
		Scope(const Scope&) = delete;
		Scope& operator=(const Scope&) = delete;

	private:
		bool _active = false;
	};

	struct Frame
	{
		bool ready = false;     // every actor READY with the same thread/epoch/revision
		uint32_t thread = 0;
		uint64_t epoch = 0;
		uint64_t revision = 0;
		RE::NiMatrix3 rot{};    // Q: stage -> world rotation (row-major from NST)
		RE::NiMatrix3 rotT{};   // Q^T: world -> stage
		RE::NiPoint3 pivot{};   // C, world
		std::vector<RE::NiPoint3> baseline;  // per actor: baselineLocal

		RE::NiPoint3 ToStage(const RE::NiPoint3& a_world) const { return ready ? pivot + rotT * (a_world - pivot) : a_world; }
		RE::NiPoint3 VecToStage(const RE::NiPoint3& a_world) const { return ready ? rotT * a_world : a_world; }
		RE::NiPoint3 VecToWorld(const RE::NiPoint3& a_stage) const { return ready ? rot * a_stage : a_stage; }
	};

	enum class State
	{
		kOriginal,  // NST absent / every actor UNMANAGED: our own logic
		kWait,      // PENDING, mixed or mismatched tokens: don't write this frame
		kReady      // a_frame is filled
	};

	// Query every actor of a scene (call inside a Scope). a_why gets the reason for kWait.
	State Query(const std::vector<RE::FormID>& a_actors, Frame& a_frame, std::string* a_why = nullptr);

	// After a stage was READY, NST can let go of an actor's node while the stage goes on: another mod
	// rewrote it (OStim's heel removal through NiOverride in a lying scene), and NST only takes it back
	// at the next OStim node change, answering PENDING for that actor until then. true when every
	// actor is either READY on a_kept's thread/epoch/revision or PENDING, with at least one of each;
	// a_lost marks the PENDING ones.
	bool KeptWithLost(const std::vector<RE::FormID>& a_actors, const Frame& a_kept, std::vector<bool>& a_lost);

	// absolute parent-local share of the NPC node; zero releases our ownership. true = accepted
	bool Submit(RE::FormID a_actor, const Frame& a_frame, const RE::NiPoint3& a_share, uint32_t* a_code = nullptr);
	bool Release(RE::FormID a_actor, uint64_t a_epoch, uint64_t a_revision, uint32_t* a_code = nullptr);

	// take back the offset we wrote straight into the NPC node before NST took over. true = withdrawn
	bool Withdraw(RE::FormID a_actor, const Frame& a_frame, const RE::NiPoint3& a_lastWritten, const RE::NiPoint3& a_offset, uint32_t* a_code = nullptr);
}
