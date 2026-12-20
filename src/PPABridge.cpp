#include "PPABridge.h"

#include "AccuratePenetrationAPI.h"
#include "Aligner.h"
#include "Settings.h"

namespace OAA::PPA
{
	namespace
	{
		namespace API = AccuratePenetration::API;

		API::GetActorInteractionFn g_getInteraction = nullptr;
		std::thread::id g_mainThread{};  // PPA's API is main-thread only
		const API::InterfaceV1* g_api = nullptr;
		API::ListenerHandle g_listener = 0;

		// confirmed sites from PPA's update events, keyed by the penetrating partner (performer)
		struct Contact
		{
			uint32_t receiver = 0;  // native handle
			API::PenetrationSite site = API::PenetrationSite::None;
			float depth = 0.0f;
			std::chrono::steady_clock::time_point when{};
		};
		std::unordered_map<uint32_t, Contact> g_contacts;
		constexpr auto kFresh = 500ms;  // events come every frame while PPA runs the scene

		// the pointer must lie inside AccuratePenetration.dll's image
		bool InModule(HMODULE a_module, const void* a_ptr)
		{
			const auto base = reinterpret_cast<std::uintptr_t>(a_module);
			const auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
			const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
			const auto p = reinterpret_cast<std::uintptr_t>(a_ptr);
			return p >= base && p < base + nt->OptionalHeader.SizeOfImage;
		}

		// diagnostic: does PPA see our offset when it updates? (NPC Root is rewritten by the animation
		// every frame, so an update between the animation and our per-frame write sees it wiped)
		struct Probe
		{
			uint32_t inPlace = 0;
			uint32_t wiped = 0;
			std::chrono::steady_clock::time_point since{};
		} g_probe;

		void ProbeActor(const RE::ActorHandle& a_handle)
		{
			const auto actor = a_handle.get();
			if (!actor) {
				return;
			}
			const int st = Aligner::Get().OwnOffsetState(actor->GetFormID());
			if (st == 1) {
				++g_probe.inPlace;
			} else if (st == 0) {
				++g_probe.wiped;
			}
			const auto now = std::chrono::steady_clock::now();
			if (g_probe.since == std::chrono::steady_clock::time_point{}) {
				g_probe.since = now;
			} else if (now - g_probe.since >= 5s) {
				if (g_probe.inPlace + g_probe.wiped > 0 && Settings::Load().verbose) {
					logger::info("PPA update timing: our offset in place {} / wiped {} (actor checks in the last 5 s)", g_probe.inPlace, g_probe.wiped);
				}
				g_probe = {};
				g_probe.since = now;
			}
		}

		void __cdecl OnUpdate(const API::AnimationUpdateEvent* a_event, void*)
		{
			if (!a_event || a_event->apiVersion != API::kVersion || a_event->size < sizeof(API::AnimationUpdateEvent)) {
				return;
			}
			const uint32_t receiver = a_event->receiver.native_handle();
			if (!a_event->ending) {
				ProbeActor(a_event->receiver);
				for (uint32_t i = 0; a_event->actors && i < a_event->actorCount; ++i) {
					ProbeActor(a_event->actors[i].actor);
				}
			}
			if (a_event->ending) {
				std::erase_if(g_contacts, [&](const auto& kv) { return kv.second.receiver == receiver; });
				return;
			}
			const auto now = std::chrono::steady_clock::now();
			for (uint32_t i = 0; a_event->actors && i < a_event->actorCount; ++i) {
				const auto& p = a_event->actors[i];
				const uint32_t performer = p.actor.native_handle();
				if (performer == 0) {
					continue;
				}
				if (p.site != API::PenetrationSite::None) {
					g_contacts[performer] = { receiver, p.site, p.penetrationDepth, now };
				} else if (auto it = g_contacts.find(performer); it != g_contacts.end() && it->second.receiver == receiver) {
					g_contacts.erase(it);
				}
			}
		}

		std::string_view HoleName(API::PenetrationSite a_site)
		{
			using S = API::PenetrationSite;
			switch (a_site) {
			case S::Vagina:
				return "vagina"sv;
			case S::Anus:
				return "anus"sv;
			case S::Mouth:
				return "mouth"sv;
			case S::Both:
				return "both"sv;
			case S::HandL:
			case S::HandR:
			case S::Hands:
				return "none"sv;  // in a hand: no hole
			default:
				return {};
			}
		}
	}

	void Connect()
	{
		g_mainThread = std::this_thread::get_id();
		const auto module = GetModuleHandleW(API::kPluginDLL);
		if (!module) {
			return;
		}
		auto get = reinterpret_cast<API::GetActorInteractionFn>(GetProcAddress(module, API::kGetActorInteractionFunctionName));
		if (get && InModule(module, reinterpret_cast<const void*>(get))) {
			g_getInteraction = get;
		}
		using GetAPIFn = const API::InterfaceV1*(__cdecl*)();
		auto getAPI = reinterpret_cast<GetAPIFn>(GetProcAddress(module, API::kGetAPIFunctionNameV1));
		const API::InterfaceV1* api = getAPI && InModule(module, reinterpret_cast<const void*>(getAPI)) ? getAPI() : nullptr;
		if (api && InModule(module, api) && api->version == API::kVersion && api->size >= sizeof(API::InterfaceV1) && api->RegisterAnimationUpdateListener &&
			InModule(module, reinterpret_cast<const void*>(api->RegisterAnimationUpdateListener))) {
			g_listener = api->RegisterAnimationUpdateListener(OnUpdate, nullptr);
			if (g_listener) {
				g_api = api;
			}
		}
		logger::info("PPA API: target query {}, update listener {} (SexLab/P+ penis rules follow PPA's hole, [PPA] bFollowTargets)",
			g_getInteraction ? "found" : "missing", g_api ? "registered" : "missing");
	}

	bool Loaded()
	{
		static const bool loaded = GetModuleHandleW(API::kPluginDLL) != nullptr;
		return loaded;
	}

	bool Available()
	{
		return g_getInteraction || g_api;
	}

	std::string_view HoleOf(RE::ActorHandle a_performer, RE::ActorHandle a_receiver, bool* a_tagged)
	{
		if (a_tagged) {
			*a_tagged = false;
		}
		const uint32_t performer = a_performer.native_handle();
		const uint32_t receiver = a_receiver.native_handle();
		if (performer == 0 || receiver == 0 || std::this_thread::get_id() != g_mainThread) {
			return {};  // legacy HUD-advance updates run off the main thread: no PPA calls there
		}
		// 1. a target set for this stage (tags, PPA's target menu, another plugin)
		if (g_getInteraction) {
			auto action = API::InteractionAction::Auto;
			RE::ActorHandle tagged{};
			if (g_getInteraction(a_performer, &action, &tagged)) {
				using A = API::InteractionAction;
				std::string_view hole;
				switch (action) {
				case A::Vagina:
					hole = "vagina"sv;
					break;
				case A::Anus:
					hole = "anus"sv;
					break;
				case A::Mouth:
					hole = "mouth"sv;
					break;
				case A::Hands:
				case A::HandL:
				case A::HandR:
					hole = "none"sv;
					break;
				default:  // Auto: PPA picks itself; None: PPA leaves the penis alone
					break;
				}
				if (!hole.empty()) {
					if (a_tagged) {
						*a_tagged = true;
					}
					const uint32_t t = tagged.native_handle();
					return (t == 0 || t == receiver) ? hole : "none"sv;  // aimed at someone else
				}
			}
		}
		// 2. automatic: the hole PPA confirmed contact with
		if (auto it = g_contacts.find(performer); it != g_contacts.end() && std::chrono::steady_clock::now() - it->second.when < kFresh) {
			return it->second.receiver == receiver ? HoleName(it->second.site) : "none"sv;
		}
		return {};
	}

	bool ContactOf(RE::ActorHandle a_performer, std::string* a_site, float* a_depth)
	{
		const uint32_t performer = a_performer.native_handle();
		if (auto it = g_contacts.find(performer); it != g_contacts.end() && std::chrono::steady_clock::now() - it->second.when < kFresh) {
			const auto n = HoleName(it->second.site);
			*a_site = n.empty() ? std::to_string(static_cast<int>(it->second.site)) : std::string(n);
			*a_depth = it->second.depth;
			return true;
		}
		return false;
	}
}
