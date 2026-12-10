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

		static Interface* Get()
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
				return result && result->getBuildNumber() >= 80123 ? result : nullptr;
			}();
			return api;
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

		RE::NiPoint3 _base{}, _written{}, _offset{};
		bool _owned = false;

	public:
		static bool Available()
		{
			auto* api = Get();
			return api && api->getSettingDouble("lockPosition") == 2 && Finite(Read(api));
		}

		RE::NiPoint3 Offset() const { return _owned ? _offset : RE::NiPoint3{}; }

		bool Apply(const RE::NiPoint3& offset)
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
			Write(api, current, target);
			_base = base;
			_written = target;
			_offset = desired;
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
					Write(api, current, Baseline(current));
				}
			}
			_owned = false;
			_offset = {};
		}
	};
}
