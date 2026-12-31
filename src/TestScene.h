#pragma once

namespace OAA::TestScene
{
	// Debug helpers for trying creature scenes without having to find a partner.
	// All calls are safe from any thread (the work is queued to the main thread).

	struct Choice
	{
		const char* en;
		const char* ja;
		const char* race;  // race editor ID
	};
	const std::vector<Choice>& Choices();

	// spawn a peaceful creature of Choices()[a_index] next to the player
	void Spawn(int a_index);
	enum class Framework
	{
		kOStim,
		kSexLab
	};

	// start a scene: player + (console-selected actor, else the creature spawned last, else
	// the nearest creature within ~20 m)
	// a_animation: SexLab only; 1.6x = exact registered animation name, P+ = scene id;
	// empty = SexLab picks
	// a_animation for OStim: scene id to start at (empty = OStim picks)
	void Start(Framework a_framework = Framework::kOStim, std::string a_animation = {});
	// OStim scene with the partner on the furniture under the crosshair (else the nearest one)
	void StartOnFurniture(std::string a_typeFilter = {});  // filter: dev command, nearest furniture whose OStim type contains it (e.g. "bed")
	// player scene (thread 0): change to a_scene through Papyrus OThread.WarpTo, the path other
	// mods use (OStim runs ChangeNode on a Papyrus VM thread); a_thenStop: OThread.Stop right
	// after, so the scene ends while the warp is running (race test)
	void Warp(std::string a_scene, bool a_thenStop);
	// reads the SexLab animations for the picker (P+: the scenes that fit the player and the
	// partner Start would use); SexLab::Animations() has them a few frames later
	void LoadSexLabAnimations();
	// Flower Girls (diagnostic): FlowerGirls::SceneKinds()[a_kind] with the player and the partner Start would use
	void StartFlowerGirls(int a_kind);
	// 3-actor OStim scene ids: the console-selected actor becomes the third actor (slot 2)
	void SetThird();
	void ClearThird();
	std::string ThirdName();  // empty = none
	// development command file: an actor picked by the commands wins over the console selection
	// (partner for Start, the actor SetThird takes); main thread only
	void SetPick(RE::Actor* a_actor);
	RE::Actor* Pick();
	// development command file: a copy of NPC a_base next to the player, scaled, made the pick; main thread only
	RE::Actor* SpawnNpc(RE::FormID a_base, float a_scale);
	// development command file: OThread.Stop(0)
	void StopPlayerScene();
	// delete every creature spawned by Spawn()
	void Cleanup();

	std::string Status();
}
