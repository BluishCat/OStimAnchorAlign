#pragma once

namespace OAA::Bridge
{
	// Call at kPostPostLoad: gets OStim's plugin interface and registers the listeners.
	bool Connect();

	// Starts an OStim scene with these actors (OStim picks a fitting start node). Main thread.
	// Returns the thread id, or -1.
	int32_t StartScene(std::vector<RE::Actor*> a_actors);
	// same, starting at this scene id (a_node); returns -2 when OStim doesn't know the id
	int32_t StartSceneAt(std::vector<RE::Actor*> a_actors, const std::string& a_node);
	// same, on this furniture (OStim picks a scene for its type)
	int32_t StartSceneOn(std::vector<RE::Actor*> a_actors, RE::TESObjectREFR* a_furniture);
	// OStim's furniture type id of a reference ("bed", "chair" ...), empty = none / unknown
	std::string FurnitureTypeOf(RE::TESObjectREFR* a_ref);
	bool CanTypeFurniture();
	bool IsConnected();
	// true while OStim runs the thread with this id
	bool IsThreadRunning(int32_t a_threadID);
	// current scene id of a running thread (lower case), empty = not running
	std::string CurrentNode(int32_t a_threadID);
}
