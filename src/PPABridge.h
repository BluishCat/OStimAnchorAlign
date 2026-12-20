#pragma once

// PPA (Procedural Penis Animations / Penetration Physics, AccuratePenetration.dll) bends the penis
// into the hole it picks. SexLab gives no roles, so our own guess between holes and PPA's choice
// can push each other back and forth. When PPA is loaded, the guessed penis rules follow PPA's
// target instead: its tagged / live target (GetActorInteraction) first, else the site it reports
// as confirmed in its animation update events. Optional: nothing changes without PPA or its API.
namespace OAA::PPA
{
	// main thread (kPostPostLoad): resolve PPA's exports and register the update listener
	void Connect();

	// AccuratePenetration.dll is loaded (any version)
	bool Loaded();

	// PPA's API was found
	bool Available();

	// Which hole PPA has a_performer's penis in (or aimed at) with a_receiver right now:
	// "vagina", "anus", "mouth" or "both" (vagina or anus). Empty = PPA says nothing usable
	// (not tracking, automatic and no contact yet, hands, disabled). Main thread only.
	std::string_view HoleOf(RE::ActorHandle a_performer, RE::ActorHandle a_receiver, bool* a_tagged = nullptr);

	// diagnostic: the site and depth PPA last reported for a_performer's penis (false = no fresh contact)
	bool ContactOf(RE::ActorHandle a_performer, std::string* a_site, float* a_depth);
}
