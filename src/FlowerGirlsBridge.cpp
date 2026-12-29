#include "FlowerGirlsBridge.h"

#include <unordered_set>

namespace OAA::FlowerGirls
{
	namespace
	{
		std::thread::id g_main{};
		bool g_loaded = false;
		std::mutex g_lock;
		std::unordered_set<RE::FormID> g_inScene;  // actors that got a Dx_ event and no end yet
		std::atomic<uint32_t> g_events{ 0 };

		bool StartsWith(const char* a_s, const char* a_prefix)
		{
			return a_s && std::strncmp(a_s, a_prefix, std::strlen(a_prefix)) == 0;
		}

		void OnEvent(RE::IAnimationGraphManagerHolder* a_holder, const RE::BSFixedString& a_event, bool a_result)
		{
			const char* name = a_event.c_str();
			if (!name || !a_holder) {
				return;
			}
			const bool dx = StartsWith(name, "Dx_");
			const bool end = !dx && _stricmp(name, "IdleForceDefaultState") == 0;
			if (!dx && !end) {
				return;
			}
			const auto ref = static_cast<RE::TESObjectREFR*>(a_holder);
			const auto id = ref->GetFormID();
			{
				std::scoped_lock l(g_lock);
				if (dx) {
					g_inScene.insert(id);
				} else if (g_inScene.erase(id) == 0) {
					return;  // an ordinary IdleForceDefaultState, not the end of a Flower Girls scene
				}
			}
			g_events.fetch_add(1, std::memory_order_relaxed);
			const bool main = std::this_thread::get_id() == g_main;
			logger::info("Flower Girls event: {:08X} '{}' -> {} (graph {}, {} thread)", id, [&] { const auto base = ref->GetBaseObject(); return base && base->GetName() ? base->GetName() : ""; }(), name,
				a_result ? "accepted" : "REJECTED", main ? "main" : "other");
		}

		template <int N>
		struct NotifyHook
		{
			static bool thunk(RE::IAnimationGraphManagerHolder* a_this, const RE::BSFixedString& a_event)
			{
				const bool result = func(a_this, a_event);
				OnEvent(a_this, a_event, result);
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
		logger::info("Flower Girls: FlowerGirls SE.esm is active; logging its animation events (diagnostic)");
		// IAnimationGraphManagerHolder is the 4th base of TESObjectREFR (vtable [3]); slot 1 = NotifyAnimationGraph
		NotifyHook<0>::Install(RE::VTABLE_Character[3], "Character");
		NotifyHook<1>::Install(RE::VTABLE_PlayerCharacter[3], "PlayerCharacter");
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
