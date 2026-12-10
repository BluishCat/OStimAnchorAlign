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
		static bool Near(const RE::NiPoint3& a, const RE::NiPoint3& b) { return (a - b).SqrLength() < 1e-6f; }
		static void Write(Interface* api, const RE::NiPoint3& p)
		{
			api->setSettingDouble("lockPositionX", p.x);
			api->setSettingDouble("lockPositionY", p.y);
			api->setSettingDouble("lockPositionZ", p.z);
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
			const auto base = _owned && Near(current, _written) ? _base : current;
			const auto desired = offset.SqrLength() >= 1e-4f ? offset : RE::NiPoint3{};
			const auto target = base + desired;
			if (!Finite(target)) {
				Release();
				return false;
			}
			if (!Near(current, target))
				Write(api, target);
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
				// Never overwrite a placement or settings restore made by the framework.
				if (api && Near(Read(api), _written))
					Write(api, _base);
			}
			_owned = false;
			_offset = {};
		}
	};
}
