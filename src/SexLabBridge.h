#pragma once

namespace OAA::SexLab
{
	// Thread ids handed to the aligner are offset so they never collide with OStim's.
	constexpr int32_t kThreadBase = 1000;

	// Call at kPostPostLoad: listens to SexLab's mod events (StageStart, AnimationEnd, ...) when
	// SexLabUtil.dll is loaded. No ESP or Papyrus script of our own is needed: the thread state is
	// read from the thread script that sent the event. SexLab 1.6x keeps it in script variables;
	// SexLab P+ keeps it natively, so it is queried through Papyrus calls (a frame or two later).
	bool Connect();

	// kDataLoaded: logs whether SexLab.esm is active and which SexLab it is
	void OnDataLoaded();

	bool IsConnected();
	// Papyrus global call (any script), skipped when the function doesn't exist. Main thread.
	bool CallPapyrusStatic(const char* a_class, const char* a_fn, RE::BSScript::IFunctionArguments* a_args);
	// SexLab P+ (scenes and stages by string id, SexLabRegistry) instead of SexLab 1.6x
	bool IsPPlus();

	// Starts a SexLab scene. Empty a_animation: SexLabUtil.QuickStart (SexLab picks); otherwise
	// that animation: 1.6x = registered animation name (SexLabUtil.StartSex), P+ = scene id
	// (SexLabUtil.StartSceneEx). Main thread.
	bool StartScene(const std::vector<RE::Actor*>& a_actors, const std::string& a_animation = {});

	struct AnimInfo
	{
		std::string id;    // P+ scene id (empty on 1.6x); StartScene takes the id, else the name
		std::string name;
		std::string tags;  // comma separated, for display / filtering
		int32_t actors = 0;
		bool creature = false;
		bool enabled = true;
	};

	// Reads the animations to pick from for the test scene (main-thread task). 1.6x: every
	// registered animation of both slot quests. P+: the scenes SexLabRegistry.LookupScenes finds
	// for a_actors (P+ has no "all scenes" list); the result arrives a few frames later.
	void RefreshAnimations(std::vector<RE::ActorHandle> a_actors = {});
	// last list read by RefreshAnimations (copy; any thread)
	std::vector<AnimInfo> Animations();

	// number of SexLab threads we are aligning right now
	size_t RunningThreads();

	// kPreLoadGame: forget the running threads (the aligner drops everything too)
	void Reset();
}
