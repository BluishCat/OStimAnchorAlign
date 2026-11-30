#pragma once

#include "Settings.h"

namespace OAA::Environment
{
	// remembered from the SKSE load interface (SKSEPluginLoad)
	void SetSKSEVersion(std::uint32_t a_packed);

	// One-time block at kDataLoaded: game runtime, SKSE, framework DLL versions, every loaded SKSE
	// plugin and the scene-related plugin files, so a user's log shows their setup.
	void LogStartup();

	// The settings in effect, logged when they differ from the last logged ones (startup, then
	// on scene changes after INI / menu edits).
	void LogSettingsIfChanged(const Settings& a_settings);
}
