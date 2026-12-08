#include "SexLabBridge.h"

#include "Aligner.h"

#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <thread>

#undef GetObject  // <Windows.h> macro; clashes with BSScript::Variable::GetObject

namespace OAA::SexLab
{
	namespace
	{
		using Object = RE::BSScript::Object;
		using ObjectPtr = RE::BSTSmartPointer<Object>;
		using Variable = RE::BSScript::Variable;
		using RawType = RE::BSScript::TypeInfo::RawType;

		std::atomic<bool> g_connected{ false };
		std::atomic<bool> g_pplus{ false };
		std::mutex g_lock;
		std::set<int32_t> g_running;               // SexLab thread ids (without kThreadBase)
		std::map<int32_t, uint64_t> g_seq;         // P+: latest event per thread; older queries are dropped
		uint64_t g_nextSeq = 0;

		// P+ sends StageStart before it advances the stage, so what the event handler reads can
		// still be the previous stage. Running P+ threads are therefore also polled: when the
		// active scene / stage differs from the one applied, it is read again.
		struct Watch
		{
			RE::BSTSmartPointer<RE::BSScript::Object> thread;
			std::string scene;  // applied
			std::string stage;  //
			std::chrono::steady_clock::time_point busyUntil{};
		};
		std::map<int32_t, Watch> g_watch;
		constexpr auto kPollInterval = std::chrono::milliseconds(400);
		constexpr auto kBusyTimeout = std::chrono::seconds(3);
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
		const Variable* Var(const Object* a_obj, const char* a_name)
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
		// sslAnimationSlots quests (human + creature). SexLab 1.6x only. Main thread.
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
			std::vector<Variable> vars;
			bool operator()(RE::BSScrapArray<Variable>& a_dst) const override
			{
				a_dst.resize(static_cast<uint32_t>(vars.size()));
				for (size_t i = 0; i < vars.size(); ++i) {
					a_dst[static_cast<uint32_t>(i)] = vars[i];
				}
				return true;
			}
		};

		// ---------------------------------------------------------------------------------
		// Papyrus calls with a C++ callback (SexLab P+ keeps scene state natively; its natives
		// can only be reached through the VM, which answers a frame or so later)

		class Callback : public RE::BSScript::IStackCallbackFunctor
		{
		public:
			using Fn = std::function<void(const Variable&)>;
			explicit Callback(Fn a_fn) :
				_fn(std::move(a_fn))
			{}
			void operator()(Variable a_result) override
			{
				if (!_fn) {
					return;
				}
				try {
					_fn(a_result);
				} catch (const std::exception& e) {
					logger::error("SexLab P+ callback: {}", e.what());
				}
			}
			void SetObject(const RE::BSTSmartPointer<Object>&) override {}

		private:
			Fn _fn;
		};

		// Older SexLab P+ builds lack some natives (GetPositionTags came with 2.16), and the game
		// crashes when DispatchStaticCall is asked for a global function the script doesn't have,
		// so look the function up first (cached per class.function).
		bool HasStaticFunction(RE::BSScript::Internal::VirtualMachine* a_vm, const char* a_class, const char* a_fn)
		{
			static std::mutex lock;
			static std::unordered_map<std::string, bool> known;
			const std::string key = std::string(a_class) + "." + a_fn;
			{
				std::scoped_lock l(lock);
				if (const auto it = known.find(key); it != known.end()) {
					return it->second;
				}
			}
			bool found = false;
			RE::BSTSmartPointer<RE::BSScript::ObjectTypeInfo> type;
			if (a_vm->GetScriptObjectType(RE::BSFixedString(a_class), type) && type) {
				const auto funcs = type->GetGlobalFuncIter();
				for (std::uint32_t i = 0; funcs && i < type->GetNumGlobalFuncs(); ++i) {
					const auto& f = funcs[i].func;
					if (f && _stricmp(f->GetName().c_str(), a_fn) == 0) {
						found = true;
						break;
					}
				}
			}
			if (!found) {
				logger::warn("Papyrus function {} not found (older SexLab version?): skipped", key);
			}
			std::scoped_lock l(lock);
			known[key] = found;
			return found;
		}

		bool CallStatic(const char* a_class, const char* a_fn, RE::BSScript::IFunctionArguments* a_args, Callback::Fn a_cb)
		{
			const auto vm = RE::BSScript::Internal::VirtualMachine::GetSingleton();
			if (!vm) {
				delete a_args;
				return false;
			}
			if (!HasStaticFunction(vm, a_class, a_fn)) {
				delete a_args;
				return false;
			}
			RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> cb{ new Callback(std::move(a_cb)) };
			const bool ok = vm->DispatchStaticCall(a_class, a_fn, a_args, cb);
			if (!ok) {
				logger::warn("Papyrus call {}.{} could not be dispatched", a_class, a_fn);
			}
			return ok;
		}

		bool CallMethod(ObjectPtr a_obj, const char* a_fn, Callback::Fn a_cb)
		{
			const auto vm = RE::BSScript::Internal::VirtualMachine::GetSingleton();
			if (!vm || !a_obj) {
				return false;
			}
			RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> cb{ new Callback(std::move(a_cb)) };
			const bool ok = vm->DispatchMethodCall1(a_obj, a_fn, RE::MakeFunctionArguments(), cb);
			if (!ok) {
				logger::warn("Papyrus call <thread>.{} could not be dispatched", a_fn);
			}
			return ok;
		}

		std::string Str(const Variable& a_v)
		{
			return a_v.IsString() ? std::string(a_v.GetString()) : std::string{};
		}

		std::vector<std::string> Strings(const Variable& a_v, bool a_lower)
		{
			std::vector<std::string> out;
			if (const auto arr = a_v.IsArray() ? a_v.GetArray() : nullptr) {
				for (auto& s : *arr) {
					if (s.IsString() && !s.GetString().empty()) {
						out.push_back(a_lower ? Lower(std::string(s.GetString())) : std::string(s.GetString()));
					}
				}
			}
			return out;
		}

		std::vector<int32_t> Ints(const Variable& a_v)
		{
			std::vector<int32_t> out;
			if (const auto arr = a_v.IsArray() ? a_v.GetArray() : nullptr) {
				for (auto& s : *arr) {
					out.push_back(s.IsInt() ? s.GetSInt() : -1);
				}
			}
			return out;
		}

		// Runs a_done once every One() was called (Begin's extra count guards against callbacks
		// that arrive before all calls are dispatched).
		struct Join
		{
			std::atomic<int32_t> left{ 1 };
			std::function<void()> done;
			void Add() { ++left; }
			void One()
			{
				if (--left == 0 && done) {
					done();
				}
			}
		};

		// P+ position sex bit flags (Male 1, Female 2, Futa 4, CrtMale 8, CrtFemale 0x10) to the
		// aligner's genders (0 male, 1 female, 2 male creature, 3 female creature, -1 any)
		int32_t GenderFromSex(int32_t a_flags)
		{
			switch (a_flags & 0x1F) {
			case 0x1:
				return 0;
			case 0x2:
				return 1;
			case 0x8:
				return 2;
			case 0x10:
				return 3;
			default:
				return -1;  // futa or several sexes allowed: anything fits
			}
		}

		struct SceneInfo
		{
			std::string name;
			std::vector<std::string> tags;
			std::vector<int32_t> sexes;
		};
		struct StageInfo
		{
			std::vector<std::string> tags;
			std::vector<std::vector<std::string>> positionTags;
		};
		std::mutex g_cacheLock;
		std::map<std::string, SceneInfo> g_scenes;  // registry data doesn't change during a session
		std::map<std::string, StageInfo> g_stages;  // key: scene + '|' + stage

		struct Query
		{
			int32_t tid = -1;
			uint64_t seq = 0;
			std::string event;
			ObjectPtr thread;
			std::string scene;
			std::string stage;
			std::vector<RE::ActorHandle> actors;
			SceneInfo sceneInfo;
			StageInfo stageInfo;
		};

		bool Current(const Query& a_q)
		{
			std::scoped_lock l(g_lock);
			const auto it = g_seq.find(a_q.tid);
			return it != g_seq.end() && it->second == a_q.seq;
		}

		void Finish(const std::shared_ptr<Query>& a_q)
		{
			if (!Current(*a_q)) {
				return;  // a newer event (or the end) came in meanwhile
			}
			SceneSnapshot snap;
			snap.threadID = kThreadBase + a_q->tid;
			snap.actors = a_q->actors;
			snap.nodeID = std::format("{} / {}", a_q->sceneInfo.name.empty() ? a_q->scene : a_q->sceneInfo.name, a_q->stage);
			snap.tags = a_q->stageInfo.tags.empty() ? a_q->sceneInfo.tags : a_q->stageInfo.tags;
			snap.sceneTags = a_q->sceneInfo.tags;
			snap.sceneTags.insert(snap.sceneTags.end(), a_q->stageInfo.tags.begin(), a_q->stageInfo.tags.end());
			for (size_t i = 0; i < snap.actors.size(); ++i) {
				snap.genders.push_back(i < a_q->sceneInfo.sexes.size() ? GenderFromSex(a_q->sceneInfo.sexes[i]) : -1);
			}
			snap.positionTags = a_q->stageInfo.positionTags;
			snap.positionTags.resize(snap.actors.size());

			if (Settings::Load().verbose) {
				std::string pos;
				for (size_t i = 0; i < snap.positionTags.size(); ++i) {
					pos += std::format(" [{}:", i);
					for (const auto& t : snap.positionTags[i]) {
						pos += " " + t;
					}
					pos += "]";
				}
				logger::info("SexLab P+ thread {} scene '{}' stage '{}': position tags{}", a_q->tid, a_q->scene, a_q->stage, pos);
			}
			{
				std::scoped_lock l(g_lock);
				g_running.insert(a_q->tid);
				if (auto it = g_watch.find(a_q->tid); it != g_watch.end()) {
					it->second.scene = a_q->scene;
					it->second.stage = a_q->stage;
					it->second.busyUntil = {};
				}
			}
			logger::info("SexLab thread {} event '{}': {} actors, '{}'", a_q->tid, a_q->event, snap.actors.size(), snap.nodeID);
			Aligner::Get().OnNodeChanged(std::move(snap));
		}

		// registry data for the scene and stage (cached), then Finish
		void FetchRegistry(const std::shared_ptr<Query>& a_q)
		{
			const auto stageKey = a_q->scene + "|" + a_q->stage;
			bool haveScene = false, haveStage = false;
			{
				std::scoped_lock l(g_cacheLock);
				if (auto it = g_scenes.find(a_q->scene); it != g_scenes.end()) {
					a_q->sceneInfo = it->second;
					haveScene = true;
				}
				if (auto it = g_stages.find(stageKey); it != g_stages.end()) {
					a_q->stageInfo = it->second;
					haveStage = true;
				}
			}
			const auto n = static_cast<int32_t>(a_q->actors.size());
			if (haveStage && static_cast<int32_t>(a_q->stageInfo.positionTags.size()) < n) {
				haveStage = false;  // cached for fewer actors (shouldn't happen)
			}
			if (haveScene && haveStage) {
				Finish(a_q);
				return;
			}

			auto join = std::make_shared<Join>();
			join->done = [a_q, stageKey, haveScene, haveStage]() {
				{
					std::scoped_lock l(g_cacheLock);
					if (!haveScene) {
						g_scenes[a_q->scene] = a_q->sceneInfo;
					}
					if (!haveStage) {
						g_stages[stageKey] = a_q->stageInfo;
					}
				}
				Finish(a_q);
			};
			auto call = [&](const char* a_fn, RE::BSScript::IFunctionArguments* a_args, std::function<void(const Variable&)> a_set) {
				join->Add();
				if (!CallStatic("SexLabRegistry", a_fn, a_args, [join, set = std::move(a_set)](const Variable& v) {
						set(v);
						join->One();
					})) {
					join->One();
				}
			};
			const RE::BSFixedString scene(a_q->scene);
			const RE::BSFixedString stage(a_q->stage);
			if (!haveScene) {
				call("GetSceneName", RE::MakeFunctionArguments(RE::BSFixedString(scene)), [a_q](const Variable& v) { a_q->sceneInfo.name = Str(v); });
				call("GetSceneTags", RE::MakeFunctionArguments(RE::BSFixedString(scene)), [a_q](const Variable& v) { a_q->sceneInfo.tags = Strings(v, true); });
				call("GetPositionSexA", RE::MakeFunctionArguments(RE::BSFixedString(scene)), [a_q](const Variable& v) { a_q->sceneInfo.sexes = Ints(v); });
			}
			if (!haveStage) {
				a_q->stageInfo = {};
				a_q->stageInfo.positionTags.resize(n);
				call("GetStageTags", RE::MakeFunctionArguments(RE::BSFixedString(scene), RE::BSFixedString(stage)),
					[a_q](const Variable& v) { a_q->stageInfo.tags = Strings(v, true); });
				for (int32_t i = 0; i < n; ++i) {
					call("GetPositionTags", RE::MakeFunctionArguments(RE::BSFixedString(scene), RE::BSFixedString(stage), int32_t(i)),
						[a_q, i](const Variable& v) { a_q->stageInfo.positionTags[i] = Strings(v, true); });
				}
			}
			join->One();
		}

		void WarnOnce(int32_t a_tid, std::string_view a_event, std::string_view a_why)
		{
			if (!g_layoutWarned.exchange(true)) {
				logger::warn("SexLab thread {} ('{}'): can't read the thread: {}", a_tid, a_event, a_why);
			}
		}

		// SexLab P+: active scene, stage and (scene-sorted) positions through the thread's natives
		void QueryPPlus(std::shared_ptr<Query> a_q)
		{
			const bool ok = CallMethod(a_q->thread, "GetActiveScene", [a_q](const Variable& v) {
				a_q->scene = Str(v);
				if (a_q->scene.empty()) {
					return;  // not playing yet (or already ended)
				}
				CallMethod(a_q->thread, "GetActiveStage", [a_q](const Variable& v) {
					a_q->stage = Str(v);
					if (a_q->stage.empty()) {
						return;
					}
					CallMethod(a_q->thread, "GetPositions", [a_q](const Variable& v) {
						if (const auto arr = v.IsArray() ? v.GetArray() : nullptr) {
							for (auto& e : *arr) {
								const auto actor = e.Unpack<RE::Actor*>();
								a_q->actors.push_back(actor ? actor->GetHandle() : RE::ActorHandle{});
							}
						}
						if (a_q->actors.empty()) {
							return;
						}
						FetchRegistry(a_q);
					});
				});
			});
			if (!ok) {
				WarnOnce(a_q->tid, a_q->event, "P+ thread natives (GetActiveScene) unavailable");
			}
		}

		void StartQuery(int32_t a_tid, std::string a_event, ObjectPtr a_thread)
		{
			auto q = std::make_shared<Query>();
			q->tid = a_tid;
			q->event = std::move(a_event);
			q->thread = a_thread;
			{
				std::scoped_lock l(g_lock);
				q->seq = g_seq[a_tid] = ++g_nextSeq;
				auto& w = g_watch[a_tid];
				w.thread = std::move(a_thread);
				w.busyUntil = std::chrono::steady_clock::now() + kBusyTimeout;
			}
			QueryPPlus(std::move(q));
		}

		// main thread: asks every watched P+ thread for its active scene and stage
		void PollPPlus()
		{
			std::vector<std::pair<int32_t, ObjectPtr>> due;
			{
				std::scoped_lock l(g_lock);
				const auto now = std::chrono::steady_clock::now();
				for (auto& [tid, w] : g_watch) {
					if (w.thread && now >= w.busyUntil) {
						w.busyUntil = now + kBusyTimeout;
						due.emplace_back(tid, w.thread);
					}
				}
			}
			for (auto& [tid, thread] : due) {
				const int32_t t = tid;
				CallMethod(thread, "GetActiveScene", [t, thread](const Variable& v) {
					auto scene = Str(v);
					CallMethod(thread, "GetActiveStage", [t, thread, scene](const Variable& v) {
						const auto stage = Str(v);
						bool changed = false;
						{
							std::scoped_lock l(g_lock);
							const auto it = g_watch.find(t);
							if (it == g_watch.end()) {
								return;  // ended meanwhile
							}
							changed = !scene.empty() && !stage.empty() && (scene != it->second.scene || stage != it->second.stage);
							if (!changed) {
								it->second.busyUntil = {};
							}
						}
						if (changed) {
							StartQuery(t, "poll", thread);
						}
					});
				});
			}
		}

		void StartPoller()
		{
			static std::once_flag once;
			std::call_once(once, []() {
				std::thread([]() {
					for (;;) {
						std::this_thread::sleep_for(kPollInterval);
						bool any = false;
						{
							std::scoped_lock l(g_lock);
							any = !g_watch.empty();
						}
						if (any) {
							if (const auto tasks = SKSE::GetTaskInterface()) {
								tasks->AddTask([]() { PollPPlus(); });
							}
						}
					}
				}).detach();
			});
		}

		// Reads the thread's actors, stage and animation from SexLab 1.6x script variables.
		bool Snapshot(const ObjectPtr& a_thread, int32_t a_tid, SceneSnapshot& a_out, std::string& a_why)
		{
			const auto positions = Var(a_thread.get(), "::Positions_var");
			const auto stageVar = Var(a_thread.get(), "::Stage_var");
			const auto animVar = Var(a_thread.get(), "::Animation_var");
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
			if (const auto ac = Var(a_thread.get(), "::ActorCount_var"); ac && ac->IsInt() && ac->GetSInt() > 0) {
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
				a_out.tags = Strings(*tags, true);
			}
			a_out.sceneTags = a_out.tags;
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

		void Stop(int32_t a_tid)
		{
			bool known = false;
			{
				std::scoped_lock l(g_lock);
				known = g_running.erase(a_tid) > 0;
				g_seq[a_tid] = ++g_nextSeq;  // drops P+ queries still in flight
				g_watch.erase(a_tid);
			}
			if (known) {
				Aligner::Get().OnThreadStop(kThreadBase + a_tid);
			}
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
				if (a_end || !Settings::Load().sexlab) {
					Stop(tid);
					return;
				}
				// other mods may send events with the same names; only threads have this script
				const auto thread = ThreadObject(a_sender);
				if (!thread) {
					return;
				}
				if (!Var(thread.get(), "::Animation_var")) {
					// SexLab P+: no sslBaseAnimation; the scene state lives in SexLabUtil.dll
					if (!g_pplus.exchange(true)) {
						logger::info("SexLab P+ thread layout detected");
					}
					StartPoller();
					StartQuery(tid, std::string(a_name), thread);
					return;
				}
				SceneSnapshot snap;
				std::string why;
				if (!Snapshot(thread, tid, snap, why)) {
					WarnOnce(tid, a_name, why);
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

		RE::BSTSmartPointer<RE::BSScript::Array> ActorArray(const std::vector<RE::Actor*>& a_actors)
		{
			const auto vm = RE::BSScript::Internal::VirtualMachine::GetSingleton();
			RE::BSTSmartPointer<RE::BSScript::Array> arr;
			if (!vm || !vm->CreateArray(RawType::kObject, "Actor", static_cast<uint32_t>(a_actors.size()), arr) || !arr) {
				return {};
			}
			for (size_t i = 0; i < a_actors.size(); ++i) {
				(*arr)[static_cast<uint32_t>(i)].Pack(a_actors[i]);
			}
			return arr;
		}

		void StoreAnimations(std::vector<AnimInfo> a_list)
		{
			std::ranges::sort(a_list, {}, &AnimInfo::name);
			logger::info("SexLab animation list: {} animations", a_list.size());
			std::scoped_lock l(g_animLock);
			g_anims = std::move(a_list);
		}

		// P+: scenes LookupScenes finds for the actors, with their names and tags
		void RefreshScenesPPlus(const std::vector<RE::Actor*>& a_actors)
		{
			if (a_actors.empty()) {
				StoreAnimations({});
				return;
			}
			const auto positions = ActorArray(a_actors);
			if (!positions) {
				logger::error("could not create the Papyrus actor array for SexLabRegistry.LookupScenes");
				return;
			}
			bool creature = false;
			for (const auto a : a_actors) {
				if (const auto race = a ? a->GetRace() : nullptr; race && !race->HasKeywordString("ActorTypeNPC")) {
					creature = true;
				}
			}
			const auto count = static_cast<int32_t>(a_actors.size());
			// LookupScenes(Actor[] akPositions, String asTags, Actor akSubmissive, int aiFurniturePreference, ObjectReference akCenter)
			auto args = new RawArgs();
			args->vars.resize(5);
			args->vars[0].SetArray(positions);
			args->vars[1].SetString("");
			args->vars[2].Pack(static_cast<RE::Actor*>(nullptr));
			args->vars[3].SetSInt(0);  // no furniture: the test scene plays where you stand
			args->vars[4].Pack(static_cast<RE::TESObjectREFR*>(nullptr));
			CallStatic("SexLabRegistry", "LookupScenes", args, [creature, count](const Variable& v) {
				const auto ids = Strings(v, false);
				auto list = std::make_shared<std::vector<AnimInfo>>(ids.size());
				auto join = std::make_shared<Join>();
				join->done = [list]() { StoreAnimations(std::move(*list)); };
				for (size_t i = 0; i < ids.size(); ++i) {
					auto& info = (*list)[i];
					info.id = ids[i];
					info.name = ids[i];
					info.actors = count;
					info.creature = creature;
					join->Add();
					if (!CallStatic("SexLabRegistry", "GetSceneName", RE::MakeFunctionArguments(RE::BSFixedString(ids[i])), [list, i, join](const Variable& r) {
							if (auto s = Str(r); !s.empty()) {
								(*list)[i].name = std::move(s);
							}
							join->One();
						})) {
						join->One();
					}
					join->Add();
					if (!CallStatic("SexLabRegistry", "GetSceneTags", RE::MakeFunctionArguments(RE::BSFixedString(ids[i])), [list, i, join](const Variable& r) {
							std::string tags;
							for (const auto& t : Strings(r, false)) {
								tags += (tags.empty() ? "" : ",") + t;
							}
							(*list)[i].tags = std::move(tags);
							join->One();
						})) {
						join->One();
					}
				}
				join->One();
			});
		}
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
			return;
		}
		// P+ ships the SexLabRegistry script (scenes by id); SexLab 1.6x doesn't have it
		std::error_code ec;
		if (std::filesystem::exists("Data/Scripts/SexLabRegistry.pex", ec)) {
			g_pplus = true;
		}
		logger::info("SexLab.esm is active ({})", g_pplus ? "SexLab P+" : "SexLab 1.6x");
	}

	bool CallPapyrusStatic(const char* a_class, const char* a_fn, RE::BSScript::IFunctionArguments* a_args)
	{
		return CallStatic(a_class, a_fn, a_args, {});
	}

	bool IsConnected() { return g_connected; }

	bool IsPPlus() { return g_pplus; }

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
			// SexLabUtil.QuickStart(a1, a2, a3, a4, a5, victim, hook, animationTags) (P+ keeps it)
			auto args = RE::MakeFunctionArguments(std::move(a[0]), std::move(a[1]), std::move(a[2]), std::move(a[3]), std::move(a[4]), std::move(victim),
				RE::BSFixedString(""), RE::BSFixedString(""));
			return vm->DispatchStaticCall("SexLabUtil", "QuickStart", args, callback);
		}

		const auto actors = ActorArray(a_actors);
		if (!actors) {
			logger::error("could not create the Papyrus actor array for a SexLab start");
			return false;
		}

		if (g_pplus) {
			RE::BSTSmartPointer<RE::BSScript::Array> scenes;
			if (!vm->CreateArray(RE::BSScript::TypeInfo(RawType::kString), 1, scenes) || !scenes) {
				logger::error("could not create the Papyrus string array for SexLabUtil.StartSceneEx");
				return false;
			}
			(*scenes)[0].SetString(a_animation);
			// SexLabUtil.StartSceneEx(Actor[] akPositions, String[] asAnims, Actor akSubmissive, String asContext,
			//                         ObjectReference akCenter, int aiFurniture, String asHook)
			auto args = new RawArgs();
			args->vars.resize(7);
			args->vars[0].SetArray(actors);
			args->vars[1].SetArray(scenes);
			args->vars[2].Pack(static_cast<RE::Actor*>(nullptr));
			args->vars[3].SetString("");
			args->vars[4].Pack(static_cast<RE::TESObjectREFR*>(nullptr));
			args->vars[5].SetSInt(0);
			args->vars[6].SetString("");
			logger::info("SexLab P+ test scene: StartSceneEx with '{}'", a_animation);
			return vm->DispatchStaticCall("SexLabUtil", "StartSceneEx", args, callback);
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

		RE::BSTSmartPointer<RE::BSScript::Array> anims;
		if (!vm->CreateArray(RawType::kObject, "sslBaseAnimation", 1, anims) || !anims) {
			logger::error("could not create Papyrus arrays for SexLabUtil.StartSex");
			return false;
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

	void RefreshAnimations(std::vector<RE::ActorHandle> a_actors)
	{
		SKSE::GetTaskInterface()->AddTask([a_actors = std::move(a_actors)]() {
			if (g_pplus) {
				std::vector<RE::Actor*> actors;
				for (const auto& h : a_actors) {
					if (auto a = h.get()) {
						actors.push_back(a.get());
					}
				}
				RefreshScenesPPlus(actors);
				return;
			}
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
					for (const auto& t : Strings(*tags, false)) {
						info.tags += (info.tags.empty() ? "" : ",") + t;
					}
				}
				list.push_back(std::move(info));
			});
			StoreAnimations(std::move(list));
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
		g_watch.clear();
		for (auto& [tid, seq] : g_seq) {
			seq = ++g_nextSeq;  // queries of the old game are dropped
		}
	}
}
