#pragma once

namespace OAA
{
	class VRPlayerPlacement
	{
		class Interface
		{
		public:
			virtual unsigned int getBuildNumber() = 0;
			virtual double getSettingDouble(const char*) = 0;
			virtual void setSettingDouble(const char*, double) = 0;
		};

		static Interface* Raw()
		{
			if (!REL::Module::IsVR())
				return nullptr;
			static auto* api = []() -> Interface* {
				struct Message { void* (*getAPI)(unsigned int) = nullptr; } message;
				const auto* messaging = SKSE::GetMessagingInterface();
				if (!messaging)
					return nullptr;
				messaging->Dispatch(0xF2AFAEE6, &message, sizeof(Message*), "VRIK");
				auto* result = message.getAPI ? static_cast<Interface*>(message.getAPI(1)) : nullptr;
				return result;
			}();
			return api;
		}

		static Interface* Get()
		{
			auto* api = Raw();
			return api && api->getBuildNumber() >= 80123 ? api : nullptr;
		}

		static RE::NiPoint3 Read(Interface* api)
		{
			return { static_cast<float>(api->getSettingDouble("lockPositionX")),
				static_cast<float>(api->getSettingDouble("lockPositionY")), static_cast<float>(api->getSettingDouble("lockPositionZ")) };
		}

		static bool Finite(const RE::NiPoint3& p) { return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z); }
		static bool Same(float a, float b) { return std::fabs(a - b) < 1e-4f; }
		static void Write(Interface* api, const RE::NiPoint3& current, const RE::NiPoint3& target)
		{
			if (std::isfinite(target.x) && !Same(current.x, target.x)) api->setSettingDouble("lockPositionX", target.x);
			if (std::isfinite(target.y) && !Same(current.y, target.y)) api->setSettingDouble("lockPositionY", target.y);
			if (std::isfinite(target.z) && !Same(current.z, target.z)) api->setSettingDouble("lockPositionZ", target.z);
		}

		RE::NiPoint3 Baseline(const RE::NiPoint3& current) const
		{
			return { _owned && Same(current.x, _written.x) ? _base.x : current.x,
				_owned && Same(current.y, _written.y) ? _base.y : current.y,
				_owned && Same(current.z, _written.z) ? _base.z : current.z };
		}

		RE::NiPoint3 _base{}, _before{}, _written{}, _offset{};
		int32_t _thread = -1;
		bool _owned = false;

	public:
		enum class Status { kReady, kMissingAPI, kOldBuild, kUnlocked, kInvalidCoordinates, kNPCsOnly, kNSTStage, kMissingRoot };

		static unsigned Build() { auto* api = Raw(); return api ? api->getBuildNumber() : 0; }
		static Status Check()
		{
			auto* api = Raw();
			if (!api) return Status::kMissingAPI;
			if (api->getBuildNumber() < 80123) return Status::kOldBuild;
			if (api->getSettingDouble("lockPosition") != 2) return Status::kUnlocked;
			return Finite(Read(api)) ? Status::kReady : Status::kInvalidCoordinates;
		}
		static const char* Reason(Status status)
		{
			switch (status) {
			case Status::kReady: return "active";
			case Status::kMissingAPI: return "VRIK API not found";
			case Status::kOldBuild: return "VRIK build < 80123";
			case Status::kUnlocked: return "lockPosition != 2";
			case Status::kInvalidCoordinates: return "non-finite VRIK coordinates";
			case Status::kNPCsOnly: return "iMoveMode = 3 (NPCs only)";
			case Status::kNSTStage: return "NST stage";
			case Status::kMissingRoot: return "NPC Root missing";
			}
			return "unknown";
		}
		static bool Available() { return Check() == Status::kReady; }

		static void LogCurrent(const char* event)
		{
			auto* api = Get();
			if (!api) {
				logger::info("VRIK placement {}: {} (build {})", event, Reason(Check()), Build());
				return;
			}
			const auto p = Read(api);
			logger::info("VRIK placement {}: build={} lockPosition={} XYZ=({:.3f}, {:.3f}, {:.3f})", event,
				Build(), api->getSettingDouble("lockPosition"), p.x, p.y, p.z);
		}

		void Log(const char* event) const
		{
			auto* api = Get();
			if (!api) return;
			const auto after = Read(api);
			logger::info("VRIK placement {} thread {}: baseline=({:.3f}, {:.3f}, {:.3f}) before=({:.3f}, {:.3f}, {:.3f}) written=({:.3f}, {:.3f}, {:.3f}) after=({:.3f}, {:.3f}, {:.3f})",
				event, _thread, _base.x, _base.y, _base.z, _before.x, _before.y, _before.z,
				_written.x, _written.y, _written.z, after.x, after.y, after.z);
		}

		RE::NiPoint3 Offset() const { return _owned ? _offset : RE::NiPoint3{}; }

		bool Apply(const RE::NiPoint3& offset, int32_t thread = -1)
		{
			auto* api = Get();
			if (!api || api->getSettingDouble("lockPosition") != 2 || !Finite(offset)) {
				Release();
				return false;
			}
			const auto current = Read(api);
			if (!Finite(current)) {
				Release();
				return false;
			}
			// A framework rewrite is a new baseline, not another copy of our correction.
			const auto base = Baseline(current);
			const auto desired = offset.SqrLength() >= 1e-4f ? offset : RE::NiPoint3{};
			const auto target = base + desired;
			if (!Finite(target)) {
				Release();
				return false;
			}
			const bool released = _owned && desired.SqrLength() == 0.0f;
			Write(api, current, target);
			_thread = thread;
			_before = current;
			_base = base;
			_written = target;
			_offset = desired;
			if (released) Log("release-to-zero");
			_owned = desired.SqrLength() > 0.0f;
			return true;
		}

		void Release()
		{
			if (_owned) {
				auto* api = Get();
				// Preserve externally rewritten axes while withdrawing our remaining axes.
				if (api) {
					const auto current = Read(api);
					_before = current;
					Write(api, current, Baseline(current));
					Log("release");
				}
			}
			_owned = false;
			_offset = {};
		}
	};
}
