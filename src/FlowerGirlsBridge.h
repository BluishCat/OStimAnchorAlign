#pragma once

namespace OAA::FlowerGirls
{
	// Flower Girls SE (Papyrus only, no API events): each stage is played with
	// Debug.SendAnimationEvent(actor, "Dx_<Group>_A<position>_S<stage>") for every participant,
	// one after the other, and the scene ends with "IdleForceDefaultState" per actor. A
	// NotifyAnimationGraph hook sees these on Papyrus threads; actors that get the same group and
	// stage within a moment form one scene, which is handed to the aligner like a SexLab scene
	// (tags guessed from the group name: GroupTags, overridable in anchors.json "flowerGirlsGroups").

	// Thread ids handed to the aligner (OStim < 1000 <= SexLab < 3000 <= Flower Girls)
	constexpr int32_t kThreadBase = 3000;
	inline bool IsThread(int32_t a_threadID) { return a_threadID >= kThreadBase && a_threadID < kThreadBase + 1000; }

	// kPostPostLoad (main thread): remember the main thread for the log
	void SetMainThread(std::thread::id a_id);
	// kDataLoaded: installs the hook when FlowerGirls SE.esm is active
	void OnDataLoaded();
	bool Loaded();

	// main thread, once per frame (before Aligner::Update): hands settled scenes to the aligner
	void Update();
	// kPreLoadGame: forget every scene (the aligner drops them too)
	void Reset();
	size_t RunningScenes();

	// group name (lower case, without "dx_" and the position/stage suffix) -> SexLab-style tags
	std::vector<std::string> GroupTags(const std::string& a_group);

	// test scene through Flower Girls' own API (dxFlowerGirlsScript), player + a_partner
	struct SceneKind
	{
		const char* en;
		const char* ja;
		const char* function;  // dxFlowerGirlsScript function (Actor, Actor)
	};
	const std::vector<SceneKind>& SceneKinds();
	// main thread; returns an error text, empty = dispatched
	std::string StartScene(int a_kind, RE::Actor* a_first, RE::Actor* a_second);
}
