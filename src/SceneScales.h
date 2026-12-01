#pragma once

namespace OAA::SceneScales
{
	// Starts indexing Data/SKSE/Plugins/OStim/scenes (file names only) on a background thread.
	void StartIndex();

	// Per-actor "scale" of an OStim scene: the height each actor was animated for
	// (e.g. OARE Size Difference: 1.0 / 0.833). Empty when the scene file isn't found or
	// every actor is 1.0. Parsed on first use and cached.
	std::vector<float> Get(const std::string& a_sceneID);
}
