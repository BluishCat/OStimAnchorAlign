#pragma once

namespace OAA::SexLab
{
	// Thread ids handed to the aligner are offset so they never collide with OStim's.
	constexpr int32_t kThreadBase = 1000;

	// Call at kPostPostLoad: listens to SexLab's mod events (StageStart, AnimationEnd, ...) when
	// SexLabUtil.dll is loaded. No ESP or Papyrus script of our own is needed: the thread state is
	// read straight from the sslThreadModel script object that sent the event.
	bool Connect();

	// kDataLoaded: logs whether SexLab.esm is active
	void OnDataLoaded();

	bool IsConnected();

	// Starts a SexLab scene. Empty a_animation: SexLabUtil.QuickStart (SexLab picks); otherwise
	// SexLabUtil.StartSex with that registered animation (exact name). Main thread.
	bool StartScene(const std::vector<RE::Actor*>& a_actors, const std::string& a_animation = {});

	struct AnimInfo
	{
		std::string name;
		std::string tags;   // comma separated, for display / filtering
		int32_t actors = 0;
		bool creature = false;
		bool enabled = true;
	};

	// queues a main-thread task that reads SexLab's registered animations (both slot quests)
	void RefreshAnimations();
	// last list read by RefreshAnimations (copy; any thread)
	std::vector<AnimInfo> Animations();

	// number of SexLab threads we are aligning right now
	size_t RunningThreads();

	// kPreLoadGame: forget the running threads (the aligner drops everything too)
	void Reset();
}
