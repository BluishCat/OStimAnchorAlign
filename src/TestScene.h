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
	void StartOnFurniture();
	// reads the SexLab animations for the picker (P+: the scenes that fit the player and the
	// partner Start would use); SexLab::Animations() has them a few frames later
	void LoadSexLabAnimations();
	// delete every creature spawned by Spawn()
	void Cleanup();

	std::string Status();
}
