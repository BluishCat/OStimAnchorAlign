#include "TestScene.h"

#include "FlowerGirlsBridge.h"
#include "OStimBridge.h"
#include "SceneScales.h"
#include "SexLabBridge.h"

namespace OAA::TestScene
{
	namespace
	{
		std::mutex g_lock;
		std::string g_status;
		std::vector<RE::ActorHandle> g_spawned;
		RE::ActorHandle g_third;   // third actor for 3-actor scenes (set from the console selection)
		std::string g_thirdName;
		RE::ActorHandle g_pick;  // development command file

		void SetStatus(std::string a_text)
		{
			logger::info("test scene: {}", a_text);
			std::scoped_lock l(g_lock);
			g_status = std::move(a_text);
		}

		std::string Lower(std::string s)
		{
			std::ranges::transform(s, s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return s;
		}

		bool IsCreature(RE::Actor* a_actor)
		{
			const auto race = a_actor ? a_actor->GetRace() : nullptr;
			if (!race) {
				return false;
			}
			const auto edid = Lower(race->GetFormEditorID() ? race->GetFormEditorID() : "");
			return !race->HasKeywordString("ActorTypeNPC") || edid.find("werewolf") != std::string::npos || edid.find("vampirebeast") != std::string::npos;
		}

		RE::TESNPC* FindBase(const char* a_race)
		{
			const auto dh = RE::TESDataHandler::GetSingleton();
			if (!dh) {
				return nullptr;
			}
			const auto want = Lower(a_race);
			RE::TESNPC* fallback = nullptr;
			for (const auto npc : dh->GetFormArray<RE::TESNPC>()) {
				if (!npc || !npc->race || npc->IsDeleted() || !npc->race->GetFormEditorID() || Lower(npc->race->GetFormEditorID()) != want) {
					continue;
				}
				if (npc->IsUnique()) {
					fallback = fallback ? fallback : npc;
					continue;
				}
				return npc;  // a generic one (EncWolf, ...)
			}
			return fallback;
		}

		void Pacify(RE::Actor* a_actor)
		{
			if (auto av = a_actor->AsActorValueOwner()) {
				av->SetActorValue(RE::ActorValue::kAggression, 0.0f);
				av->SetActorValue(RE::ActorValue::kConfidence, 0.0f);
			}
			a_actor->StopCombat();
		}

		RE::Actor* PickPartner(RE::Actor* a_player, std::string& a_how)
		{
			if (auto picked = g_pick.get(); picked && picked.get() != a_player && !picked->IsDead()) {
				a_how = "picked by a test command";
				return picked.get();
			}
			if (auto sel = RE::Console::GetSelectedRef()) {
				if (auto actor = sel->As<RE::Actor>(); actor && actor != a_player && !actor->IsDead()) {
					a_how = "console-selected";
					return actor;
				}
			}
			// the actor under the crosshair (look at them, then open the menu): console clicks
			// can miss NPCs, e.g. when a cursor mod moves the menu cursor
			if (const auto pick = RE::CrosshairPickData::GetSingleton()) {
				if (auto ref = pick->GetActiveTarget().get()) {
					if (auto actor = ref->As<RE::Actor>(); actor && actor != a_player && !actor->IsDead()) {
						a_how = "crosshair";
						return actor;
					}
				}
			}
			for (auto it = g_spawned.rbegin(); it != g_spawned.rend(); ++it) {
				if (auto actor = it->get(); actor && !actor->IsDead() && actor->Is3DLoaded()) {
					a_how = "spawned";
					return actor.get();
				}
			}
			RE::Actor* best = nullptr;
			RE::Actor* bestNpc = nullptr;
			float bestD = 1500.0f;
			float bestNpcD = 1500.0f;
			if (const auto pl = RE::ProcessLists::GetSingleton()) {
				for (auto& h : pl->highActorHandles) {
					auto actor = h.get();
					if (!actor || actor.get() == a_player || actor->IsDead() || !actor->Is3DLoaded()) {
						continue;
					}
					const float d = actor->GetPosition().GetDistance(a_player->GetPosition());
					if (!IsCreature(actor.get())) {
						if (d < bestNpcD) {
							bestNpcD = d;
							bestNpc = actor.get();
						}
						continue;
					}
					if (d < bestD) {
						bestD = d;
						best = actor.get();
					}
				}
			}
			if (!best && bestNpc) {
				a_how = "nearest NPC";
				return bestNpc;
			}
			a_how = "nearest creature";
			return best;
		}

		std::string Describe(RE::Actor* a_actor)
		{
			const auto race = a_actor->GetRace();
			return std::format("{} ({:08X}, {})", a_actor->GetDisplayFullName(), a_actor->GetFormID(),
				race && race->GetFormEditorID() ? race->GetFormEditorID() : "?");
		}
	}

	const std::vector<Choice>& Choices()
	{
		static const std::vector<Choice> list{
			{ "Wolf", "オオカミ", "WolfRace" },
			{ "Dog", "犬", "DogRace" },
			{ "Horse", "馬", "HorseRace" },
			{ "Skeever", "スキーヴァー", "SkeeverRace" },
			{ "Sabre cat", "サーベルキャット", "SabreCatRace" },
			{ "Bear", "クマ", "BearBlackRace" },
			{ "Troll", "トロール", "TrollRace" },
			{ "Draugr", "ドラウグル", "DraugrRace" },
			{ "Falmer", "ファルメル", "FalmerRace" },
			{ "Riekling", "リークリング", "DLC2RieklingRace" },
			{ "Werewolf", "ウェアウルフ", "WerewolfBeastRace" },
		};
		return list;
	}

	void Spawn(int a_index)
	{
		const auto& list = Choices();
		if (a_index < 0 || a_index >= static_cast<int>(list.size())) {
			return;
		}
		const auto race = list[a_index].race;
		SKSE::GetTaskInterface()->AddTask([race]() {
			const auto player = RE::PlayerCharacter::GetSingleton();
			const auto base = FindBase(race);
			if (!player || !base) {
				SetStatus(std::format("no actor base with race {} found", race));
				return;
			}
			auto ref = player->PlaceObjectAtMe(base, false);
			auto actor = ref ? ref->As<RE::Actor>() : nullptr;
			if (!actor) {
				SetStatus(std::format("could not spawn {}", race));
				return;
			}
			// in front of the player, so it doesn't spawn inside them
			const float yaw = player->GetAngleZ();
			auto pos = player->GetPosition();
			pos.x += std::sin(yaw) * 120.0f;
			pos.y += std::cos(yaw) * 120.0f;
			actor->SetPosition(pos, true);
			Pacify(actor);
			g_spawned.push_back(actor->GetHandle());
			SetStatus(std::format("spawned {} from base {:08X}", Describe(actor), base->GetFormID()));
		});
	}

	namespace
	{
		// OStim (auto mode, other mods) can navigate away from a scene started by id within the first
		// second; keep it there for a while: stop auto mode and warp back when it left
		void HoldScene(int32_t a_id, std::string a_scene)
		{
			std::string lower = a_scene;
			std::ranges::transform(lower, lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			std::thread([a_id, a_scene, lower]() {
				auto fixes = std::make_shared<int>(0);
				for (int step = 0; step < 30; ++step) {
					std::this_thread::sleep_for(std::chrono::milliseconds(500));
					SKSE::GetTaskInterface()->AddTask([a_id, a_scene, lower, fixes, step]() {
						const auto now = Bridge::CurrentNode(a_id);
						if (now.empty() || now == lower || *fixes >= 5) {
							return;
						}
						++*fixes;
						logger::info("test scene: thread {} left '{}' for '{}' after {:.1f} s; stopping auto mode and warping back ({}/5)", a_id, a_scene, now,
							(step + 1) * 0.5f, *fixes);
						SexLab::CallPapyrusStatic("OThread", "StopAutoMode", RE::MakeFunctionArguments(int32_t(a_id)));
						SexLab::CallPapyrusStatic("OThread", "WarpTo", RE::MakeFunctionArguments(int32_t(a_id), RE::BSFixedString(a_scene), false));
					});
				}
			}).detach();
		}
	}

	void Start(Framework a_framework, std::string a_animation)
	{
		SKSE::GetTaskInterface()->AddTask([a_framework, a_animation]() {
			const auto player = RE::PlayerCharacter::GetSingleton();
			if (!player) {
				return;
			}
			std::string how;
			auto partner = PickPartner(player, how);
			if (!partner) {
				SetStatus("no partner: spawn a creature, or select an actor in the console first");
				return;
			}
			if (IsCreature(partner)) {
				Pacify(partner);
			}
			if (a_framework == Framework::kSexLab) {
				const auto who = a_animation.empty() ? Describe(partner) : std::format("{}, '{}'", Describe(partner), a_animation);
				if (!SexLab::StartScene({ player, partner }, a_animation)) {
					SetStatus(std::format("could not start a SexLab scene with {}", who));
					return;
				}
				SetStatus(std::format("SexLab start requested with {}", who));
				const size_t before = SexLab::RunningThreads();
				std::thread([who, before]() {
					std::this_thread::sleep_for(std::chrono::seconds(20));
					SKSE::GetTaskInterface()->AddTask([who, before]() {
						if (SexLab::RunningThreads() > before) {
							SetStatus(std::format("SexLab scene running with {}", who));
						} else {
							SetStatus(std::format("no SexLab scene with {} yet (see Papyrus log / SexLab debug)", who));
						}
					});
				}).detach();
				return;
			}
			// creature first: OCreatures scenes have the creature as actor 0; in human scenes the
			// male is actor 0 (MF scene ids)
			std::vector<RE::Actor*> order{ partner, player };
			if (!IsCreature(partner)) {
				auto female = [](RE::Actor* a) { const auto b = a->GetActorBase(); return b && b->GetSex() == RE::SEX::kFemale; };
				if (female(partner) && !female(player)) {
					order = { player, partner };
				}
			}
			// OStim's safe starting-node call dereferences an unknown id (CTD), so check the scene
			// files first: the index has every scene OStim loaded from Data/SKSE/Plugins/OStim/scenes
			if (!a_animation.empty() && SceneScales::GetLayout(a_animation).empty()) {
				SetStatus(std::format("OStim has no scene '{}' (check the id, e.g. OARE_StandingHoldingSexKiss)", a_animation));
				return;
			}
			// 3-actor scene id and a third actor set: [male, female, third] (OA3PP: actor 2 is the third woman)
			auto third = g_third.get();
			if (!a_animation.empty() && third && third.get() == partner && SceneScales::GetLayout(a_animation).size() == 3) {
				// the console selection still points at the 3rd actor, so PickPartner took it as the partner too
				SetStatus(std::format("the partner and the 3rd actor are the same ({}): select the partner in the console (e.g. prid <formID>), then start again",
					Describe(partner)));
				return;
			}
			const bool three = !a_animation.empty() && third && third.get() != partner && third.get() != player && !third->IsDead() &&
			                   SceneScales::GetLayout(a_animation).size() == 3;
			if (three) {
				order.push_back(third.get());
			}
			int32_t id = a_animation.empty() ? Bridge::StartScene(order) : Bridge::StartSceneAt(order, a_animation);
			if (id == -2 && three) {
				std::swap(order[0], order[1]);
				id = Bridge::StartSceneAt(order, a_animation);
			}
			if (id == -2 && order.size() == 2) {
				// OStim refuses a scene whose actor slots the actors don't fit (intended sex, penis /
				// vagina requirements): try the other way round before giving up
				std::swap(order[0], order[1]);
				id = Bridge::StartSceneAt(order, a_animation);
			}
			const auto who = std::format("{}{} ({}{}{}){}", Describe(partner), three ? std::format(" + 3rd {}", Describe(third.get())) : ""s, how, partner->IsInCombat() ? ", in combat" : "",
				partner->IsHostileToActor(player) ? ", hostile" : "", a_animation.empty() ? ""s : std::format(", scene '{}'", a_animation));
			if (id == -2) {
				SetStatus(std::format("OStim won't start '{}' with {} and the player in either order: the actors don't fit its slots (check the sexes the scene needs, e.g. male + female, and OStim's 'intended sex only' option)", a_animation, Describe(partner)));
				return;
			}
			if (id < 0) {
				SetStatus(std::format("OStim refused to start a scene with {}", who));
				return;
			}
			SetStatus(std::format("start requested: thread {} with {}", id, who));
			if (!a_animation.empty()) {
				HoldScene(id, a_animation);
			}
			// OStim can still drop the request later (no fitting scene, actor busy, ...): check back
			std::thread([id, who]() {
				std::this_thread::sleep_for(std::chrono::seconds(6));
				SKSE::GetTaskInterface()->AddTask([id, who]() {
					if (Bridge::IsThreadRunning(id)) {
						SetStatus(std::format("thread {} running with {}", id, who));
					} else {
						SetStatus(std::format("OStim did not start the scene with {} (see OStim.log)", who));
					}
				});
			}).detach();
		});
	}

	void Warp(std::string a_scene, bool a_thenStop)
	{
		SKSE::GetTaskInterface()->AddTask([a_scene, a_thenStop]() {
			constexpr int32_t kPlayerThread = 0;
			if (a_scene.empty()) {
				SetStatus("enter an OStim scene id to warp to");
				return;
			}
			if (!Bridge::IsThreadRunning(kPlayerThread)) {
				SetStatus("no OStim player scene is running (thread 0)");
				return;
			}
			// an unknown id crashes OStim (see Start)
			if (SceneScales::GetLayout(a_scene).empty()) {
				SetStatus(std::format("OStim has no scene '{}' (check the id, e.g. OARE_StandingHoldingSexKiss)", a_scene));
				return;
			}
			// stay on the scene asked for: a scene started on furniture runs in auto mode, which
			// navigates away again after a few seconds
			SexLab::CallPapyrusStatic("OThread", "StopAutoMode", RE::MakeFunctionArguments(int32_t(kPlayerThread)));
			const bool warped = SexLab::CallPapyrusStatic("OThread", "WarpTo", RE::MakeFunctionArguments(int32_t(kPlayerThread), RE::BSFixedString(a_scene), false));
			const bool stopped = a_thenStop && warped && SexLab::CallPapyrusStatic("OThread", "Stop", RE::MakeFunctionArguments(int32_t(kPlayerThread)));
			logger::info("test scene: Papyrus OThread.WarpTo(0, '{}') {}{}", a_scene, warped ? "dispatched" : "failed",
				a_thenStop ? (stopped ? ", OThread.Stop(0) dispatched right after" : ", OThread.Stop(0) failed") : "");
			SetStatus(std::format("WarpTo '{}' {}{}", a_scene, warped ? "requested" : "failed (see log)", stopped ? " + scene end" : ""));
		});
	}

	void StartOnFurniture(std::string a_typeFilter)
	{
		SKSE::GetTaskInterface()->AddTask([a_typeFilter]() {
			const auto player = RE::PlayerCharacter::GetSingleton();
			if (!player) {
				return;
			}
			auto isFurniture = [](RE::TESObjectREFR* a_ref) {
				const auto base = a_ref ? a_ref->GetBaseObject() : nullptr;
				return base && base->Is(RE::FormType::Furniture) && !a_ref->IsDisabled() && a_ref->Is3DLoaded();
			};
			RE::TESObjectREFR* furniture = nullptr;
			std::string how;
			if (const auto pick = a_typeFilter.empty() ? RE::CrosshairPickData::GetSingleton() : nullptr) {
				if (auto ref = pick->GetActiveTarget().get(); ref && isFurniture(ref.get())) {
					furniture = ref.get();
					how = "crosshair";
				}
			}
			if (!furniture) {
				// the nearest furniture OStim knows a type for (bed, chair, table ...)
				float best = 1e9f;
				if (const auto tes = RE::TES::GetSingleton()) {
					tes->ForEachReferenceInRange(player, a_typeFilter.empty() ? 800.0f : 4000.0f, [&](RE::TESObjectREFR* a_ref) {
						if (isFurniture(a_ref) && (!Bridge::CanTypeFurniture() || !Bridge::FurnitureTypeOf(a_ref).empty()) &&
							(a_typeFilter.empty() || Bridge::FurnitureTypeOf(a_ref).find(a_typeFilter) != std::string::npos)) {
							if (const float d = a_ref->GetPosition().GetDistance(player->GetPosition()); d < best) {
								best = d;
								furniture = a_ref;
							}
						}
						return RE::BSContainer::ForEachResult::kContinue;
					});
				}
				how = "nearest";
			}
			if (!furniture) {
				SetStatus("no furniture found: look at a bed / chair / table (or stand within ~10 m of one)");
				return;
			}
			std::string partnerHow;
			auto partner = PickPartner(player, partnerHow);
			if (!partner) {
				SetStatus("no partner: select an actor in the console first");
				return;
			}
			if (IsCreature(partner)) {
				Pacify(partner);
			}
			const auto type = Bridge::FurnitureTypeOf(furniture);
			const auto base = furniture->GetBaseObject();
			const auto what = std::format("{:08X} '{}' ({}, type '{}')", furniture->GetFormID(), base && base->GetName() ? base->GetName() : "", how,
				type.empty() ? "?"s : type);
			// a 3rd actor set ("Console-selected actor = 3rd actor") joins: a 3-actor furniture scene,
			// so 3-actor scene ids can be warped to on the bed
			auto third = g_third.get();
			if (third && third.get() == partner) {
				SetStatus(std::format("the partner and the 3rd actor are the same ({}): select the partner in the console (e.g. prid <formID>), then start again",
					Describe(partner)));
				return;
			}
			const bool three = third && third.get() != player && !third->IsDead();
			std::vector<RE::Actor*> order{ partner, player };
			if (three) {
				order.push_back(third.get());
			}
			const int32_t id = Bridge::StartSceneOn(order, furniture);
			const auto who = std::format("{}{} ({}) on {}", Describe(partner), three ? std::format(" + 3rd {}", Describe(third.get())) : ""s, partnerHow, what);
			if (id < 0) {
				SetStatus(std::format("OStim refused to start a scene with {}", who));
				return;
			}
			SetStatus(std::format("start requested: thread {} with {}", id, who));
			std::thread([id, who]() {
				std::this_thread::sleep_for(std::chrono::seconds(6));
				SKSE::GetTaskInterface()->AddTask([id, who]() {
					if (Bridge::IsThreadRunning(id)) {
						SetStatus(std::format("thread {} running with {}", id, who));
					} else {
						SetStatus(std::format("OStim did not start the scene with {} (see OStim.log)", who));
					}
				});
			}).detach();
		});
	}

	void LoadSexLabAnimations()
	{
		if (!SexLab::IsPPlus()) {
			SexLab::RefreshAnimations();
			return;
		}
		// P+ only lists the scenes that fit given actors: the player and the partner a start would use
		SKSE::GetTaskInterface()->AddTask([]() {
			const auto player = RE::PlayerCharacter::GetSingleton();
			if (!player) {
				return;
			}
			std::string how;
			const auto partner = PickPartner(player, how);
			if (!partner) {
				SetStatus("no partner to list SexLab P+ scenes for: spawn a creature, or select an actor in the console first");
				SexLab::RefreshAnimations();
				return;
			}
			SetStatus(std::format("listing SexLab P+ scenes for the player and {} ({})", Describe(partner), how));
			SexLab::RefreshAnimations({ player->GetHandle(), partner->GetHandle() });
		});
	}

	void StartFlowerGirls(int a_kind)
	{
		SKSE::GetTaskInterface()->AddTask([a_kind]() {
			const auto player = RE::PlayerCharacter::GetSingleton();
			if (!player) {
				return;
			}
			std::string how;
			const auto partner = PickPartner(player, how);
			if (!partner) {
				SetStatus("Flower Girls: no partner: select an actor in the console first");
				return;
			}
			const auto& kinds = FlowerGirls::SceneKinds();
			const auto what = a_kind >= 0 && a_kind < static_cast<int>(kinds.size()) ? kinds[a_kind].function : "?";
			if (const auto err = FlowerGirls::StartScene(a_kind, player, partner); !err.empty()) {
				SetStatus(std::format("Flower Girls {} with {} ({}): {}", what, Describe(partner), how, err));
				return;
			}
			SetStatus(std::format("Flower Girls {} requested with {} ({})", what, Describe(partner), how));
		});
	}

	void SetThird()
	{
		SKSE::GetTaskInterface()->AddTask([]() {
			const auto player = RE::PlayerCharacter::GetSingleton();
			auto sel = RE::Console::GetSelectedRef();
			auto actor = sel ? sel->As<RE::Actor>() : nullptr;
			if (auto picked = g_pick.get()) {
				actor = picked.get();
				g_pick = {};  // the pick was for the 3rd actor: the partner comes from the next pick / console
			}
			if (!actor || actor == player || actor->IsDead()) {
				SetStatus("3rd actor: select a living NPC in the console first");
				return;
			}
			g_third = actor->GetHandle();
			{
				std::scoped_lock l(g_lock);
				g_thirdName = Describe(actor);
			}
			SetStatus(std::format("3rd actor set: {} (used by 3-actor scene ids)", Describe(actor)));
		});
	}

	void ClearThird()
	{
		SKSE::GetTaskInterface()->AddTask([]() {
			g_third = {};
			{
				std::scoped_lock l(g_lock);
				g_thirdName.clear();
			}
			SetStatus("3rd actor cleared");
		});
	}

	std::string ThirdName()
	{
		std::scoped_lock l(g_lock);
		return g_thirdName;
	}

	void Cleanup()
	{
		SKSE::GetTaskInterface()->AddTask([]() {
			size_t n = 0;
			for (auto& h : g_spawned) {
				if (auto actor = h.get()) {
					actor->Disable();
					actor->SetDelete(true);
					++n;
				}
			}
			g_spawned.clear();
			SetStatus(std::format("removed {} spawned actor(s)", n));
		});
	}

	void SetPick(RE::Actor* a_actor)
	{
		g_pick = a_actor ? a_actor->GetHandle() : RE::ActorHandle{};
		SetStatus(a_actor ? std::format("picked {}", Describe(a_actor)) : "pick cleared"s);
	}

	RE::Actor* Pick()
	{
		return g_pick.get().get();
	}

	RE::Actor* SpawnNpc(RE::FormID a_base, float a_scale)
	{
		const auto player = RE::PlayerCharacter::GetSingleton();
		const auto base = RE::TESForm::LookupByID<RE::TESNPC>(a_base);
		if (!player || !base) {
			SetStatus(std::format("spawn: no NPC base {:08X}", a_base));
			return nullptr;
		}
		auto ref = player->PlaceObjectAtMe(base, false);
		auto actor = ref ? ref->As<RE::Actor>() : nullptr;
		if (!actor) {
			SetStatus(std::format("spawn: placing {:08X} failed", a_base));
			return nullptr;
		}
		if (a_scale > 0.0f) {
			actor->SetScale(a_scale);
		}
		Pacify(actor);
		g_spawned.push_back(actor->GetHandle());
		g_pick = actor->GetHandle();
		SetStatus(std::format("spawned {} scale {:.2f} (picked)", Describe(actor), a_scale));
		return actor;
	}

	void StopPlayerScene()
	{
		const bool ok = SexLab::CallPapyrusStatic("OThread", "Stop", RE::MakeFunctionArguments(int32_t(0)));
		SetStatus(ok ? "OThread.Stop(0) dispatched"s : "OThread.Stop(0) failed"s);
	}

	std::string Status()
	{
		std::scoped_lock l(g_lock);
		return g_status;
	}
}
