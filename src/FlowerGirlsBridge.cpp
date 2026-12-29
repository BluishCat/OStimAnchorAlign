#include "FlowerGirlsBridge.h"

#include "Aligner.h"
#include "Settings.h"

namespace OAA::FlowerGirls
{
	namespace
	{
		using Clock = std::chrono::steady_clock;
		// FG sends the events of one stage to its participants one after the other (~40 ms apart);
		// a scene is handed to the aligner once no new event came in for this long
		constexpr auto kSettle = std::chrono::milliseconds(250);
		// an actor without a scene joins a scene of the same group and stage this recent
		constexpr auto kJoinWindow = std::chrono::milliseconds(1500);

		std::thread::id g_main{};
		bool g_loaded = false;

		struct Scene
		{
			int32_t id = 0;
			std::string group;  // lower case, without "dx_" and the suffix
			int32_t stage = 0;
			std::map<int32_t, RE::FormID> pending;  // position -> actor, for the current group/stage
			std::vector<RE::FormID> members;        // what the aligner got last
			Clock::time_point last{};
			bool dirty = false;
			bool running = false;  // the aligner has this scene

			bool Has(RE::FormID a_id) const
			{
				return std::ranges::find(members, a_id) != members.end() ||
				       std::ranges::any_of(pending, [&](const auto& kv) { return kv.second == a_id; });
			}
			void Add(RE::FormID a_id, int32_t a_pos)
			{
				if (std::ranges::any_of(pending, [&](const auto& kv) { return kv.second == a_id; })) {
					return;
				}
				// unknown position (or taken): keep the arrival order behind the known ones
				int32_t pos = a_pos > 0 ? a_pos : 100 + static_cast<int32_t>(pending.size());
				if (pending.contains(pos)) {
					pos = 200 + static_cast<int32_t>(pending.size());
				}
				pending[pos] = a_id;
			}
		};

		std::mutex g_lock;
		std::vector<Scene> g_scenes;
		int32_t g_nextID = 0;

		struct Parsed
		{
			std::string group;
			int32_t pos = 0;
			int32_t stage = 0;
		};

		std::string Lower(std::string s)
		{
			std::ranges::transform(s, s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return s;
		}

		// "Dx_Missionary_1_A2_S3" -> missionary_1, position 2, stage 3. Other forms FG uses:
		// "Dx_3ji_laying_b4" (a/b = position 1/2, then the stage), "Dx_FemaleSolo_S2" (solo, stage).
		Parsed Parse(std::string_view a_name)
		{
			Parsed p;
			std::string s(a_name.substr(3));
			auto digitsBefore = [&](size_t a_end) {
				size_t d = a_end;
				while (d > 0 && std::isdigit(static_cast<unsigned char>(s[d - 1]))) {
					--d;
				}
				return d;
			};
			auto number = [&](size_t a_from, size_t a_to) {
				int32_t v = 0;
				std::from_chars(s.data() + a_from, s.data() + a_to, v);
				return v;
			};
			const size_t end = s.size();
			const size_t d = digitsBefore(end);
			p.group = s;
			if (d < end && d >= 2 && s[d - 2] == '_') {
				const char c = static_cast<char>(std::tolower(static_cast<unsigned char>(s[d - 1])));
				if (c == 's') {
					p.stage = number(d, end);
					const size_t e2 = d - 2;
					const size_t d2 = digitsBefore(e2);
					if (d2 < e2 && d2 >= 2 && s[d2 - 2] == '_' && std::tolower(static_cast<unsigned char>(s[d2 - 1])) == 'a') {
						p.pos = number(d2, e2);
						p.group = s.substr(0, d2 - 2);
					} else {
						p.group = s.substr(0, e2);
					}
				} else if (c == 'a' || c == 'b') {
					p.pos = c == 'a' ? 1 : 2;
					p.stage = number(d, end);
					p.group = s.substr(0, d - 2);
				}
			}
			p.group = Lower(std::move(p.group));
			return p;
		}

		void OnStageEvent(RE::FormID a_actor, const Parsed& a_p)
		{
			const auto now = Clock::now();
			std::scoped_lock l(g_lock);
			auto it = std::ranges::find_if(g_scenes, [&](const Scene& s) { return s.Has(a_actor); });
			if (it != g_scenes.end()) {
				if (it->group != a_p.group || it->stage != a_p.stage) {
					// next stage (or animation) of this scene: the others follow within a moment
					it->group = a_p.group;
					it->stage = a_p.stage;
					it->pending.clear();
				}
				it->Add(a_actor, a_p.pos);
				it->last = now;
				it->dirty = true;
				return;
			}
			it = std::ranges::find_if(g_scenes, [&](const Scene& s) {
				return s.group == a_p.group && s.stage == a_p.stage && now - s.last < kJoinWindow && (a_p.pos <= 0 || !s.pending.contains(a_p.pos));
			});
			if (it == g_scenes.end()) {
				Scene s;
				s.id = g_nextID;
				g_nextID = (g_nextID + 1) % 1000;
				s.group = a_p.group;
				s.stage = a_p.stage;
				g_scenes.push_back(std::move(s));
				it = std::prev(g_scenes.end());
			}
			it->Add(a_actor, a_p.pos);
			it->last = now;
			it->dirty = true;
		}

		// returns false for an IdleForceDefaultState that doesn't end a Flower Girls scene
		bool OnEndEvent(RE::FormID a_actor)
		{
			std::scoped_lock l(g_lock);
			const auto it = std::ranges::find_if(g_scenes, [&](const Scene& s) { return s.Has(a_actor); });
			if (it == g_scenes.end()) {
				return false;
			}
			std::erase(it->members, a_actor);
			std::erase_if(it->pending, [&](const auto& kv) { return kv.second == a_actor; });
			if (it->running) {
				// FG releases every participant at the end; the first release ends the alignment
				it->running = false;
				logger::info("Flower Girls scene {} ('{}' stage {}) ended", it->id, it->group, it->stage);
				Aligner::Get().QueueThreadStop(kThreadBase + it->id);
			}
			if (it->members.empty() && it->pending.empty()) {
				g_scenes.erase(it);
			}
			return true;
		}

		void OnEvent(RE::IAnimationGraphManagerHolder* a_holder, const RE::BSFixedString& a_event)
		{
			const char* name = a_event.c_str();
			if (!name || !a_holder || !g_loaded) {
				return;
			}
			const bool dx = (name[0] == 'D' || name[0] == 'd') && (name[1] == 'x' || name[1] == 'X') && name[2] == '_';
			if (!dx && _stricmp(name, "IdleForceDefaultState") != 0) {
				return;
			}
			const auto ref = static_cast<RE::TESObjectREFR*>(a_holder);
			const auto id = ref->GetFormID();
			if (dx) {
				OnStageEvent(id, Parse(name));
			} else {
				OnEndEvent(id);
			}
		}

		template <int N>
		struct NotifyHook
		{
			static bool thunk(RE::IAnimationGraphManagerHolder* a_this, const RE::BSFixedString& a_event)
			{
				const bool result = func(a_this, a_event);
				if (result) {  // an event the graph rejected plays nothing (behavior files not generated)
					OnEvent(a_this, a_event);
				}
				return result;
			}
			static inline REL::Relocation<decltype(thunk)> func;

			static void Install(REL::VariantID a_vtbl, const char* a_name)
			{
				REL::Relocation<std::uintptr_t> vtbl{ a_vtbl };
				func = vtbl.write_vfunc(0x1, thunk);
				logger::info("Flower Girls: installed {} NotifyAnimationGraph hook", a_name);
			}
		};

		int32_t Gender(RE::FormID a_id)
		{
			const auto actor = RE::TESForm::LookupByID<RE::Actor>(a_id);
			const auto base = actor ? actor->GetActorBase() : nullptr;
			if (!base) {
				return -1;
			}
			return base->GetSex() == RE::SEX::kFemale ? 1 : 0;  // FG has no creature scenes
		}
	}

	void SetMainThread(std::thread::id a_id) { g_main = a_id; }

	bool Loaded() { return g_loaded; }

	void OnDataLoaded()
	{
		const auto dh = RE::TESDataHandler::GetSingleton();
		g_loaded = dh && dh->LookupModByName("FlowerGirls SE.esm");
		if (!g_loaded) {
			return;
		}
		logger::info("Flower Girls: FlowerGirls SE.esm is active; watching its animation events");
		// IAnimationGraphManagerHolder is the 4th base of TESObjectREFR (vtable [3]); slot 1 = NotifyAnimationGraph
		NotifyHook<0>::Install(RE::VTABLE_Character[3], "Character");
		NotifyHook<1>::Install(RE::VTABLE_PlayerCharacter[3], "PlayerCharacter");
	}

	std::vector<std::string> GroupTags(const std::string& a_group)
	{
		const auto has = [&](std::string_view a_key) { return a_group.find(a_key) != std::string::npos; };
		std::vector<std::string> tags;
		const auto add = [&](const char* a_tag) {
			if (std::ranges::find(tags, a_tag) == tags.end()) {
				tags.emplace_back(a_tag);
			}
		};
		// solo animations (masturbation, toys, dance): nothing to align between actors
		for (const auto key : { "solo", "masturbation", "jo_", "laying_jo", "standingjo", "layingjo", "dildo", "dance", "peesquat", "girlknees", "bumhole" }) {
			if (has(key)) {
				return tags;
			}
		}
		if (has("kissing")) {
			add("kissing");
		}
		if (has("69")) {
			add("69");
		}
		if (has("blowjob") || has("_bj") || has("bj_") || a_group.ends_with("bj")) {
			add("blowjob");
		}
		if (has("spit")) {
			add("spitroast");
		}
		if (has("dp")) {
			add("doublepen");
		}
		if (has("anal") || has("bum")) {
			add("anal");
		}
		if (has("cunni")) {
			add("cunnilingus");
		}
		if (has("tribbing")) {
			add("tribbing");
		}
		if (has("fingering")) {
			add("fingering");
		}
		if (has("titty") || has("boob")) {
			add("boobjob");
		}
		if (a_group.starts_with("feet")) {
			add("footjob");
		}
		if (has("cuddling")) {
			add("cuddling");
		}
		if (has("lesbian") && tags.empty()) {
			add("lesbian");
		}
		if (has("mmf")) {
			add("spitroast");
		}
		if (has("ffm")) {
			add("vaginal");
			add("cunnilingus");
		}
		if (has("threesome") && tags.empty()) {
			add("vaginal");
			add("oral");
		}
		// every other two-actor group is intercourse (cowgirl, missionary, doggy, standing, laying,
		// lotus, mating press, furniture ...); anal groups already say so
		if (tags.empty()) {
			add("vaginal");
		}
		return tags;
	}

	void Update()
	{
		if (!g_loaded) {
			return;
		}
		struct Out
		{
			int32_t id;
			std::string group;
			int32_t stage;
			std::vector<RE::FormID> members;
			bool stop;
		};
		std::vector<Out> out;
		const auto now = Clock::now();
		{
			std::scoped_lock l(g_lock);
			if (std::ranges::none_of(g_scenes, [&](const Scene& s) { return s.dirty && now - s.last >= kSettle; })) {
				return;
			}
		}
		const bool enabled = Settings::Load().flowerGirls;
		{
			std::scoped_lock l(g_lock);
			for (auto& s : g_scenes) {
				if (!s.dirty || now - s.last < kSettle) {
					continue;
				}
				s.dirty = false;
				s.members.clear();
				for (const auto& [pos, id] : s.pending) {
					s.members.push_back(id);
				}
				if (s.members.size() >= 2 && enabled) {
					s.running = true;
					out.push_back({ s.id, s.group, s.stage, s.members, false });
				} else if (s.running) {
					s.running = false;
					out.push_back({ s.id, s.group, s.stage, {}, true });
				}
			}
		}
		for (auto& o : out) {
			if (o.stop) {
				logger::info("Flower Girls scene {} ('{}' stage {}): fewer than 2 actors or turned off, alignment stopped", o.id, o.group, o.stage);
				Aligner::Get().QueueThreadStop(kThreadBase + o.id);
				continue;
			}
			SceneSnapshot snap;
			snap.threadID = kThreadBase + o.id;
			snap.nodeID = std::format("{} / stage {}", o.group, o.stage);
			snap.flowerGirlsGroup = o.group;
			snap.tags = GroupTags(o.group);
			snap.sceneTags = snap.tags;
			std::string who;
			for (const auto id : o.members) {
				snap.genders.push_back(Gender(id));
				who += std::format(" {:08X}{}", id, snap.genders.back() == 1 ? "F" : snap.genders.back() == 0 ? "M" : "?");
			}
			snap.actorIDs = std::move(o.members);
			std::string tags;
			for (const auto& t : snap.tags) {
				tags += " " + t;
			}
			logger::info("Flower Girls scene {} '{}':{} tags{}", o.id, snap.nodeID, who, tags.empty() ? " (none)" : tags);
			Aligner::Get().QueueNodeChanged(std::move(snap), false);
		}
	}

	void Reset()
	{
		std::scoped_lock l(g_lock);
		g_scenes.clear();
	}

	size_t RunningScenes()
	{
		std::scoped_lock l(g_lock);
		return static_cast<size_t>(std::ranges::count_if(g_scenes, [](const Scene& s) { return s.running; }));
	}

	const std::vector<SceneKind>& SceneKinds()
	{
		static const std::vector<SceneKind> list{
			{ "Cowgirl", "カウガール", "CowgirlScene" },
			{ "Standing", "立ち", "StandingScene" },
			{ "Oral", "オーラル", "OralScene" },
			{ "Doggy", "後背位", "DoggyScene" },
			{ "Missionary", "正常位", "MissionaryScene" },
		};
		return list;
	}

	std::string StartScene(int a_kind, RE::Actor* a_first, RE::Actor* a_second)
	{
		const auto& kinds = SceneKinds();
		if (!g_loaded) {
			return "FlowerGirls SE.esm is not active";
		}
		if (a_kind < 0 || a_kind >= static_cast<int>(kinds.size()) || !a_first || !a_second) {
			return "no partner";
		}
		const auto vm = RE::BSScript::Internal::VirtualMachine::GetSingleton();
		const auto policy = vm ? vm->GetObjectHandlePolicy() : nullptr;
		const auto dh = RE::TESDataHandler::GetSingleton();
		if (!policy || !dh) {
			return "Papyrus VM not ready";
		}
		const auto file = dh->LookupModByName("FlowerGirls SE.esm");
		RE::BSTSmartPointer<RE::BSScript::Object> api;
		for (const auto quest : dh->GetFormArray<RE::TESQuest>()) {
			if (!quest || quest->GetFile(0) != file) {
				continue;
			}
			const auto handle = policy->GetHandleForObject(static_cast<RE::VMTypeID>(RE::TESQuest::FORMTYPE), quest);
			if (handle != policy->EmptyHandle() && vm->FindBoundObject(handle, "dxFlowerGirlsScript", api) && api) {
				logger::info("Flower Girls: API script on quest {:08X} '{}'", quest->GetFormID(), quest->GetFormEditorID());
				break;
			}
			api.reset();
		}
		if (!api) {
			return "dxFlowerGirlsScript not found (is Flower Girls running? wait a few seconds after loading)";
		}
		RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> cb;
		const auto fn = kinds[a_kind].function;
		if (!vm->DispatchMethodCall1(api, fn, RE::MakeFunctionArguments(std::move(a_first), std::move(a_second)), cb)) {
			return std::format("dxFlowerGirlsScript.{} could not be dispatched", fn);
		}
		logger::info("Flower Girls: dxFlowerGirlsScript.{}({:08X}, {:08X}) dispatched", fn, a_first->GetFormID(), a_second->GetFormID());
		return {};
	}
}
