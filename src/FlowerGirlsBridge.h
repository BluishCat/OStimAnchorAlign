#pragma once

namespace OAA::FlowerGirls
{
	// Flower Girls SE (Papyrus only, no API events): each stage is played with
	// Debug.SendAnimationEvent(actor, "Dx_<Group>_A<n>_S<m>"), and the scene ends with
	// "IdleForceDefaultState". DIAGNOSTIC stage: a NotifyAnimationGraph hook only logs these
	// events, to check that they can be seen from a DLL at all.

	// kPostPostLoad (main thread): remember the main thread for the log
	void SetMainThread(std::thread::id a_id);
	// kDataLoaded: installs the hook when FlowerGirls SE.esm is active
	void OnDataLoaded();
	bool Loaded();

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
