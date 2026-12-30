#pragma once

namespace OAA::DevCommands
{
	// Development only ([Debug] bCommandFile = 1): once a second, runs the lines of
	// <SKSE log folder>/OStimAnchorAlign_cmd.txt on the main thread and deletes the file, so a
	// test can be driven without keyboard input. Main thread, once per frame.
	void Update();
}
