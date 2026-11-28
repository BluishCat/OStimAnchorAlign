#include "SexLabBridge.h"

#include "Aligner.h"

#undef GetObject  // <Windows.h> macro; clashes with BSScript::Variable::GetObject

namespace OAA::SexLab
{
	namespace
	{
		using Object = RE::BSScript::Object;
		using ObjectPtr = RE::BSTSmartPointer<Object>;

		std::atomic<bool> g_connected{ false };
		std::mutex g_lock;
		std::set<int32_t> g_running;  // SexLab thread ids (without kThreadBase)
		std::atomic<bool> g_layoutWarned{ false };

		std::string Lower(std::string s)
		{
			std::ranges::transform(s, s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return s;
		}

		// the sslThreadController script on the thread quest that sent the event
		ObjectPtr ThreadObject(RE::TESForm* a_sender)
		{
			const auto quest = a_sender ? a_sender->As<RE::TESQuest>() : nullptr;
			if (!quest) {
				return {};
			}
			const auto vm = RE::BSScript::Internal::VirtualMachine::GetSingleton();
			const auto policy = vm ? vm->GetObjectHandlePolicy() : nullptr;
			if (!policy) {
				return {};
			}
			const auto handle = policy->GetHandleForObject(static_cast<RE::VMTypeID>(RE::TESQuest::FORMTYPE), quest);
			if (handle == policy->EmptyHandle()) {
				return {};
			}
			for (const auto cls : { "sslThreadController", "sslThreadModel" }) {
				ObjectPtr obj;
				if (vm->FindBoundObject(handle, cls, obj) && obj) {
					return obj;
				}
			}
			return {};
		}

		// Auto properties are stored in hidden "::<Name>_var" variables.
		const RE::BSScript::Variable* Var(const Object* a_obj, const char* a_name)
		{
			return a_obj ? a_obj->GetVariable(a_name) : nullptr;
		}

		RE::VMHandle QuestHandle(RE::TESQuest* a_quest)
		{
			const auto vm = RE::BSScript::Internal::VirtualMachine::GetSingleton();
			const auto policy = vm ? vm->GetObjectHandlePolicy() : nullptr;
			if (!policy || !a_quest) {
				return 0;
			}
			const auto handle = policy->GetHandleForObject(static_cast<RE::VMTypeID>(RE::TESQuest::FORMTYPE), a_quest);
			return handle == policy->EmptyHandle() ? 0 : handle;
		}

		// Calls a_fn(animation script object, creature slots?) for every slotted animation of both
		// sslAnimationSlots quests (human + creature). Main thread.
		template <class F>
		void ForEachAnimation(F&& a_fn)
		{
			const auto vm = RE::BSScript::Internal::VirtualMachine::GetSingleton();
			const auto dh = RE::TESDataHandler::GetSingleton();
			const auto file = dh ? dh->LookupModByName("SexLab.esm") : nullptr;
			if (!vm || !file) {
				return;
			}
			for (const auto quest : dh->GetFormArray<RE::TESQuest>()) {
				if (!quest || !quest->GetFile(0) || quest->GetFile(0) != file) {
					continue;
				}
				const auto handle = QuestHandle(quest);
				ObjectPtr slots;
				if (!handle || !vm->FindBoundObject(handle, "sslAnimationSlots", slots) || !slots) {
					continue;
				}
				const auto type = slots->GetTypeInfo();
				const bool creature = type && type->GetName() && _stricmp(type->GetName(), "sslCreatureAnimationSlots") == 0;
				const auto objects = Var(slots.get(), "Objects");
				if (!objects || !objects->IsArray()) {
					continue;
				}
				const auto arr = objects->GetArray();
				if (!arr) {
					continue;
				}
				uint32_t count = arr->size();
				if (const auto s = Var(slots.get(), "::Slotted_var"); s && s->IsInt() && s->GetSInt() >= 0) {
					count = std::min(count, static_cast<uint32_t>(s->GetSInt()));
				}
				for (uint32_t i = 0; i < count; ++i) {
					const auto& v = (*arr)[i];
					if (!v.IsObject()) {
						continue;
					}
					const auto alias = v.GetObject();
					ObjectPtr anim;
					if (!alias || !vm->FindBoundObject(alias->GetHandle(), "sslBaseAnimation", anim) || !anim) {
						continue;
					}
					a_fn(anim, creature);
				}
			}
		}

		std::mutex g_animLock;
		std::vector<AnimInfo> g_anims;

		// IFunctionArguments with prebuilt variables (object arrays can't go through MakeFunctionArguments)
		class RawArgs : public RE::BSScript::IFunctionArguments
		{
		public:
			std::vector<RE::BSScript::Variable> vars;
			bool operator()(RE::BSScrapArray<RE::BSScript::Variable>& a_dst) const override
			{
				a_dst.resize(static_cast<uint32_t>(vars.size()));
				for (size_t i = 0; i < vars.size(); ++i) {
					a_dst[static_cast<uint32_t>(i)] = vars[i];
				}
				return true;
			}
		};

		// Reads the thread's actors, stage and animation. false + a_why when the script layout
		// isn't the one of SexLab 1.6x (e.g. SexLab P+, which reworked the threads).
		bool Snapshot(RE::TESForm* a_sender, int32_t a_tid, SceneSnapshot& a_out, std::string& a_why)
		{
			const auto thread = ThreadObject(a_sender);
			if (!thread) {
				a_why = "sender has no sslThreadModel script";
				return false;
			}
			const auto positions = Var(thread.get(), "::Positions_var");
			const auto stageVar = Var(thread.get(), "::Stage_var");
			const auto animVar = Var(thread.get(), "::Animation_var");
			if (!positions || !stageVar || !animVar) {
				a_why = "thread script lacks Positions/Stage/Animation (unsupported SexLab version?)";
				return false;
			}
			if (!positions->IsArray()) {
				a_why = "Positions is not set";
				return false;
			}
			const auto actors = positions->GetArray();
			if (!actors || actors->size() == 0) {
				a_why = "no actors";
				return false;
			}
			int32_t count = static_cast<int32_t>(actors->size());
			if (const auto ac = Var(thread.get(), "::ActorCount_var"); ac && ac->IsInt() && ac->GetSInt() > 0) {
				count = std::min(count, ac->GetSInt());
			}

			a_out.threadID = kThreadBase + a_tid;
			for (int32_t i = 0; i < count; ++i) {
				const auto actor = (*actors)[i].Unpack<RE::Actor*>();
				a_out.actors.push_back(actor ? actor->GetHandle() : RE::ActorHandle{});
			}

			const int32_t stage = stageVar->IsInt() ? stageVar->GetSInt() : 0;
			const auto anim = animVar->IsObject() ? animVar->GetObject() : ObjectPtr{};
			if (!anim) {
				a_why = "no animation";
				return false;
			}
			std::string name = "?";
			if (const auto n = Var(anim.get(), "::Name_var"); n && n->IsString()) {
				name = std::string(n->GetString());
			}
			a_out.nodeID = std::format("{} / stage {}", name, stage);

			if (const auto tags = Var(anim.get(), "Tags"); tags && tags->IsArray()) {
				if (const auto arr = tags->GetArray()) {
					for (auto& t : *arr) {
						if (t.IsString() && !t.GetString().empty()) {
							a_out.tags.push_back(Lower(std::string(t.GetString())));
						}
					}
				}
			}
			// sslBaseAnimation "Positions" = gender of each position
			if (const auto g = Var(anim.get(), "Positions"); g && g->IsArray()) {
				if (const auto arr = g->GetArray()) {
					for (int32_t i = 0; i < count; ++i) {
						const auto idx = static_cast<uint32_t>(i);
						a_out.genders.push_back(idx < arr->size() && (*arr)[idx].IsInt() ? (*arr)[idx].GetSInt() : -1);
					}
				}
			}
			return true;
		}

		int32_t ParseTid(const RE::BSFixedString& a_str, RE::TESForm* a_sender)
		{
			int32_t v = -1;
			if (const char* s = a_str.c_str(); s && *s) {
				const auto end = s + std::strlen(s);
				if (std::from_chars(s, end, v).ec == std::errc{} && v >= 0 && v < kThreadBase) {
					return v;
				}
			}
			// unknown format: fall back to the thread quest's form id (still unique per thread)
			return a_sender ? static_cast<int32_t>(a_sender->GetFormID() & 0x3FF) : 999;
		}

		class EventSink : public RE::BSTEventSink<SKSE::ModCallbackEvent>
		{
		public:
			static EventSink* Get()
			{
				static EventSink sink;
				return &sink;
			}

			RE::BSEventNotifyControl ProcessEvent(const SKSE::ModCallbackEvent* a_event, RE::BSTEventSource<SKSE::ModCallbackEvent>*) override
			{
				if (!a_event || !a_event->eventName.c_str()) {
					return RE::BSEventNotifyControl::kContinue;
				}
				const std::string_view name = a_event->eventName.c_str();
				const bool stage = name == "StageStart"sv || name == "AnimationChange"sv || name == "PositionChange"sv || name == "ActorChangeEnd"sv ||
				                   name == "ActorsRelocated"sv;
				const bool end = name == "AnimationEnd"sv;
				if (!stage && !end) {
					return RE::BSEventNotifyControl::kContinue;
				}
				try {
					Handle(name, a_event->strArg, a_event->sender, end);
				} catch (const std::exception& e) {
					logger::error("SexLab event '{}': {}", name, e.what());
				}
				return RE::BSEventNotifyControl::kContinue;
			}

		private:
			static void Handle(std::string_view a_name, const RE::BSFixedString& a_arg, RE::TESForm* a_sender, bool a_end)
			{
				const int32_t tid = ParseTid(a_arg, a_sender);
				if (a_end) {
					bool known = false;
					{
						std::scoped_lock l(g_lock);
						known = g_running.erase(tid) > 0;
					}
					if (known) {
						Aligner::Get().OnThreadStop(kThreadBase + tid);
					}
					return;
				}
				if (!Settings::Load().sexlab) {
					bool known = false;
					{
						std::scoped_lock l(g_lock);
						known = g_running.erase(tid) > 0;
					}
					if (known) {
						Aligner::Get().OnThreadStop(kThreadBase + tid);
					}
					return;
				}
				SceneSnapshot snap;
				std::string why;
				if (!Snapshot(a_sender, tid, snap, why)) {
					// other mods may send events with the same names; only complain about real threads
					if (ThreadObject(a_sender) && !g_layoutWarned.exchange(true)) {
						logger::warn("SexLab thread {} ('{}'): can't read the thread: {}", tid, a_name, why);
					}
					return;
				}
				{
					std::scoped_lock l(g_lock);
					g_running.insert(tid);
				}
				logger::info("SexLab thread {} event '{}': {} actors, '{}'", tid, a_name, snap.actors.size(), snap.nodeID);
				Aligner::Get().OnNodeChanged(std::move(snap));
			}
		};
	}

	bool Connect()
	{
		if (!GetModuleHandleA("SexLabUtil.dll")) {
			logger::info("SexLabUtil.dll is not loaded: SexLab support off");
			return false;
		}
		const auto source = SKSE::GetModCallbackEventSource();
		if (!source) {
			logger::error("SKSE mod event source unavailable: SexLab support off");
			return false;
		}
		source->AddEventSink(EventSink::Get());
		g_connected = true;
		logger::info("listening to SexLab mod events");
		return true;
	}

	void OnDataLoaded()
	{
		if (!g_connected) {
			return;
		}
		const auto dh = RE::TESDataHandler::GetSingleton();
		const auto file = dh ? dh->LookupModByName("SexLab.esm") : nullptr;
		if (!file) {
			logger::warn("SexLabUtil.dll is loaded but SexLab.esm is not active: no SexLab scenes to align");
		} else {
			logger::info("SexLab.esm is active");
		}
	}

	bool IsConnected() { return g_connected; }

	bool StartScene(const std::vector<RE::Actor*>& a_actors, const std::string& a_animation)
	{
		const auto vm = RE::BSScript::Internal::VirtualMachine::GetSingleton();
		if (!vm || a_actors.empty()) {
			return false;
		}
		RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> callback;
		if (a_animation.empty()) {
			std::array<RE::Actor*, 5> a{};
			for (size_t i = 0; i < a_actors.size() && i < a.size(); ++i) {
				a[i] = a_actors[i];
			}
			RE::Actor* victim = nullptr;
			// SexLabUtil.QuickStart(a1, a2, a3, a4, a5, victim, hook, animationTags)
			auto args = RE::MakeFunctionArguments(std::move(a[0]), std::move(a[1]), std::move(a[2]), std::move(a[3]), std::move(a[4]), std::move(victim),
				RE::BSFixedString(""), RE::BSFixedString(""));
			return vm->DispatchStaticCall("SexLabUtil", "QuickStart", args, callback);
		}

		ObjectPtr anim;
		ForEachAnimation([&](const ObjectPtr& a_anim, bool) {
			if (anim) {
				return;
			}
			if (const auto n = Var(a_anim.get(), "::Name_var"); n && n->IsString() && n->GetString() == a_animation) {
				anim = a_anim;
			}
		});
		if (!anim) {
			logger::warn("SexLab animation '{}' not found", a_animation);
			return false;
		}

		using RawType = RE::BSScript::TypeInfo::RawType;
		RE::BSTSmartPointer<RE::BSScript::Array> actors, anims;
		if (!vm->CreateArray(RawType::kObject, "Actor", static_cast<uint32_t>(a_actors.size()), actors) || !actors ||
			!vm->CreateArray(RawType::kObject, "sslBaseAnimation", 1, anims) || !anims) {
			logger::error("could not create Papyrus arrays for SexLabUtil.StartSex");
			return false;
		}
		for (size_t i = 0; i < a_actors.size(); ++i) {
			(*actors)[static_cast<uint32_t>(i)].Pack(a_actors[i]);
		}
		(*anims)[0].SetObject(anim, anims->type_info().GetRawType());

		// SexLabUtil.StartSex(actor[] sexActors, sslBaseAnimation[] anims, actor victim, ObjectReference centerOn, bool allowBed, string hook)
		auto args = new RawArgs();
		args->vars.resize(6);
		args->vars[0].SetArray(actors);
		args->vars[1].SetArray(anims);
		args->vars[2].Pack(static_cast<RE::Actor*>(nullptr));
		args->vars[3].Pack(static_cast<RE::TESObjectREFR*>(nullptr));
		args->vars[4].SetBool(true);
		args->vars[5].SetString("");
		logger::info("SexLab test scene: StartSex with '{}'", a_animation);
		return vm->DispatchStaticCall("SexLabUtil", "StartSex", args, callback);
	}

	void RefreshAnimations()
	{
		SKSE::GetTaskInterface()->AddTask([]() {
			std::vector<AnimInfo> list;
			ForEachAnimation([&](const ObjectPtr& a_anim, bool a_creature) {
				AnimInfo info;
				info.creature = a_creature;
				if (const auto n = Var(a_anim.get(), "::Name_var"); n && n->IsString()) {
					info.name = std::string(n->GetString());
				}
				if (info.name.empty()) {
					return;
				}
				if (const auto en = Var(a_anim.get(), "::Enabled_var"); en && en->IsBool()) {
					info.enabled = en->GetBool();
				}
				if (const auto ac = Var(a_anim.get(), "Actors"); ac && ac->IsInt()) {
					info.actors = ac->GetSInt();
				}
				if (const auto tags = Var(a_anim.get(), "Tags"); tags && tags->IsArray()) {
					if (const auto arr = tags->GetArray()) {
						for (auto& tg : *arr) {
							if (tg.IsString() && !tg.GetString().empty()) {
								if (!info.tags.empty()) {
									info.tags += ",";
								}
								info.tags += tg.GetString();
							}
						}
					}
				}
				list.push_back(std::move(info));
			});
			std::ranges::sort(list, {}, &AnimInfo::name);
			logger::info("SexLab animation list: {} animations", list.size());
			std::scoped_lock l(g_animLock);
			g_anims = std::move(list);
		});
	}

	std::vector<AnimInfo> Animations()
	{
		std::scoped_lock l(g_animLock);
		return g_anims;
	}

	size_t RunningThreads()
	{
		std::scoped_lock l(g_lock);
		return g_running.size();
	}

	void Reset()
	{
		std::scoped_lock l(g_lock);
		g_running.clear();
	}
}
