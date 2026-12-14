#include "OStimBridge.h"

#include "Aligner.h"
#include "SceneScales.h"

#include "OStim/PluginInterface/InterfaceExchangeMessage.h"
#include "OStim/PluginInterface/Furniture/FurnitureInterface.h"
#include "OStim/PluginInterface/Threading/ThreadInterface.h"

namespace OAA::Bridge
{
	namespace
	{
		uint32_t g_threadVersion = 0;
		OStim::FurnitureInterface* g_furniture = nullptr;

		std::string LowerStr(const char* a_s)
		{
			std::string s = a_s ? a_s : "";
			std::ranges::transform(s, s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return s;
		}

		SceneSnapshot Snapshot(OStim::Thread* a_thread)
		{
			SceneSnapshot snap;
			snap.threadID = a_thread->getThreadID();

			// furniture (thread ABI 3): the type and its super types, most specific first
			if (g_threadVersion >= 3) {
				int guard = 0;
				for (auto type = a_thread->getFurnitureType(); type && guard < 8; type = type->getSuperType(), ++guard) {
					auto id = LowerStr(type->getID());
					if (id.empty() || id == "none" || std::ranges::find(snap.furnitureTypes, id) != snap.furnitureTypes.end()) {
						break;
					}
					snap.furnitureTypes.push_back(std::move(id));
				}
				// form id only: no GetHandle() off the main thread (see SceneSnapshot::actorIDs)
				if (auto obj = static_cast<RE::TESObjectREFR*>(a_thread->getFurnitureObject())) {
					snap.furnitureID = obj->GetFormID();
				}
			}

			const uint32_t actorCount = a_thread->getActorCount();
			for (uint32_t i = 0; i < actorCount; ++i) {
				RE::FormID id = 0;
				if (auto ta = a_thread->getActor(i)) {
					if (auto actor = static_cast<RE::Actor*>(ta->getGameActor())) {
						id = actor->GetFormID();
					}
				}
				snap.actorIDs.push_back(id);
			}

			if (auto node = a_thread->getCurrentNode()) {
				if (auto id = node->getNodeID()) {
					snap.nodeID = id;
					// sceneScales / sceneLayout come from the scene file: read on the main thread
					// (QueueNodeChanged), never inside OStim's listener loop
				}
				const uint32_t actionCount = node->getActionCount();
				for (uint32_t i = 0; i < actionCount; ++i) {
					auto action = node->getAction(i);
					if (!action) {
						continue;
					}
					auto type = action->getType();
					if (!type || !type->getActionID()) {
						continue;
					}
					SceneSnapshot::RawAction raw;
					raw.id = type->getActionID();
					std::ranges::transform(raw.id, raw.id.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
					raw.actor = action->getActor(OStim::Role::ACTOR);
					raw.target = action->getActor(OStim::Role::TARGET);
					snap.actions.push_back(std::move(raw));
				}
			}
			return snap;
		}

		// OStim calls these while it iterates the thread's listener list, and for Papyrus WarpTo on a
		// VM thread while the main thread keeps running. If the scene ends meanwhile, OStim deletes
		// the thread under its own loop (std::bad_function_call in Thread::ChangeNode). So: copy what
		// we need from the thread and return at once; file reads, settings and our lock wait for the
		// main thread (Aligner::Update).
		class NodeChangedListener : public OStim::ThreadEventListener
		{
		public:
			void listen(OStim::Thread* a_thread) override
			{
				if (!a_thread) {
					return;
				}
				try {
					Aligner::Get().QueueNodeChanged(Snapshot(a_thread), true);
				} catch (const std::exception& e) {
					logger::error("node changed listener: {}", e.what());
				}
			}
		};

		class ThreadStopListener : public OStim::ThreadEventListener
		{
		public:
			void listen(OStim::Thread* a_thread) override
			{
				if (a_thread) {
					Aligner::Get().QueueThreadStop(a_thread->getThreadID());
				}
			}
		};

		OStim::ThreadInterface* g_threads = nullptr;

		NodeChangedListener g_nodeChanged;
		ThreadStopListener g_threadStop;

		OStim::InterfaceMap* GetInterfaceMap()
		{
			// OStim 7.5.1c+ exports requestInterfaceMap; older 7.5.x answer an SKSE message instead.
			if (auto map = OStim::getInferfaceMap()) {
				return map;
			}
			OStim::InterfaceExchangeMessage msg;
			if (auto messaging = SKSE::GetMessagingInterface()) {
				messaging->Dispatch(OStim::InterfaceExchangeMessage::MESSAGE_TYPE, &msg, sizeof(msg), "OStim");
			}
			return msg.interfaceMap;
		}
	}

	bool Connect()
	{
		if (!GetModuleHandleA("OStim.dll")) {
			logger::info("OStim.dll is not loaded: OStim support off");
			return false;
		}
		auto map = GetInterfaceMap();
		if (!map) {
			logger::error("could not get OStim's interface map (OStim Standalone 7.5 or newer is required)");
			return false;
		}
		auto threads = static_cast<OStim::ThreadInterface*>(map->queryInterface(OStim::ThreadInterface::NAME));
		if (!threads) {
			logger::error("OStim has no '{}' interface", OStim::ThreadInterface::NAME);
			return false;
		}
		logger::info("OStim thread interface version {:08X}", threads->getVersion());
		g_threadVersion = threads->getVersion();
		if (g_threadVersion < 3) {
			logger::info("this OStim version doesn't report furniture: furniture scenes are handled like floor scenes");
		}
		if (auto f = static_cast<OStim::FurnitureInterface*>(map->queryInterface(OStim::FurnitureInterface::NAME))) {
			logger::info("OStim furniture interface version {:08X}", f->getVersion());
			if (f->getVersion() >= 0x07050010) {
				g_furniture = f;
			}
		}

		g_threads = threads;
		threads->registerNodeChangedListener(&g_nodeChanged);
		threads->registerThreadStopListener(&g_threadStop);
		logger::info("listening to OStim node changes");
		return true;
	}

	int32_t StartScene(std::vector<RE::Actor*> a_actors)
	{
		if (!g_threads || g_threads->getVersion() < 2) {
			logger::error("OStim's thread interface can't start scenes (version too old)");
			return -1;
		}
		std::vector<void*> actors(a_actors.begin(), a_actors.end());
		auto builder = g_threads->createThreadBuilder(static_cast<uint32_t>(actors.size()), actors.data());
		if (!builder) {
			return -1;
		}
		return builder->start();
	}

	int32_t StartSceneAt(std::vector<RE::Actor*> a_actors, const std::string& a_node)
	{
		if (!g_threads || g_threads->getVersion() < 2) {
			logger::error("OStim's thread interface can't start scenes (version too old)");
			return -1;
		}
		std::vector<void*> actors(a_actors.begin(), a_actors.end());
		auto builder = g_threads->createThreadBuilder(static_cast<uint32_t>(actors.size()), actors.data());
		if (!builder) {
			return -1;
		}
		if (g_threads->getVersion() >= 0x07050010) {
			if (!builder->setStartingNodeSafe(a_node.c_str())) {
				builder->cancel();
				return -2;
			}
		} else {
			builder->setStartingNode(a_node.c_str());
		}
		builder->noFurniture();
		// stay on that scene: auto mode would navigate away from it right after the start
		builder->noAutoMode();
		return builder->start();
	}

	int32_t StartSceneOn(std::vector<RE::Actor*> a_actors, RE::TESObjectREFR* a_furniture)
	{
		if (!g_threads || g_threads->getVersion() < 2) {
			logger::error("OStim's thread interface can't start scenes (version too old)");
			return -1;
		}
		std::vector<void*> actors(a_actors.begin(), a_actors.end());
		auto builder = g_threads->createThreadBuilder(static_cast<uint32_t>(actors.size()), actors.data());
		if (!builder) {
			return -1;
		}
		if (a_furniture) {
			builder->setFurniture(a_furniture);
		}
		return builder->start();
	}

	std::string FurnitureTypeOf(RE::TESObjectREFR* a_ref)
	{
		if (!g_furniture || !a_ref) {
			return {};
		}
		auto type = g_furniture->getType(static_cast<void*>(a_ref));
		return type && type->getID() ? LowerStr(type->getID()) : std::string{};
	}

	bool CanTypeFurniture() { return g_furniture != nullptr; }

	bool IsConnected() { return g_threads != nullptr; }

	bool IsThreadRunning(int32_t a_threadID)
	{
		return g_threads && a_threadID >= 0 && g_threads->getThread(a_threadID) != nullptr;
	}

	std::string CurrentNode(int32_t a_threadID)
	{
		if (!g_threads || a_threadID < 0) {
			return {};
		}
		const auto thread = g_threads->getThread(a_threadID);
		const auto node = thread ? thread->getCurrentNode() : nullptr;
		const auto id = node ? node->getNodeID() : nullptr;
		return id ? std::string(id) : std::string{};
	}
}
