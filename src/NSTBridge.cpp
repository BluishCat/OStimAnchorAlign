#include "NSTBridge.h"

#include "NSTStageAPI.h"

namespace OAA::NST
{
	namespace
	{
		constexpr auto kDLL = L"TMS_NSFWSceneTilt.dll";
		// unique nonzero owner id ('OAA1'), one owner per actor
		constexpr uint64_t kOwner = 0x4F414131ull;

		NSTQueryStageFn g_query = nullptr;
		NSTSetOffsetFn g_set = nullptr;
		NSTScopeFn g_begin = nullptr;
		NSTScopeFn g_end = nullptr;
		NSTWithdrawPreStageOffsetFn g_withdraw = nullptr;
		bool g_tried = false;

		// the pointer must lie inside the DLL's image
		bool InModule(HMODULE a_module, const void* a_ptr)
		{
			const auto base = reinterpret_cast<std::uintptr_t>(a_module);
			const auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
			const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
			const auto p = reinterpret_cast<std::uintptr_t>(a_ptr);
			return p >= base && p < base + nt->OptionalHeader.SizeOfImage;
		}

		template <class F>
		F Resolve(HMODULE a_module, const char* a_name, bool& a_ok)
		{
			const auto p = reinterpret_cast<F>(GetProcAddress(a_module, a_name));
			if (!p || !InModule(a_module, reinterpret_cast<const void*>(p))) {
				logger::warn("NSFW Scene Tilt: export {} missing", a_name);
				a_ok = false;
				return nullptr;
			}
			return p;
		}

		bool Finite(const float* a_v, size_t a_n)
		{
			for (size_t i = 0; i < a_n; ++i) {
				if (!std::isfinite(a_v[i])) {
					return false;
				}
			}
			return true;
		}
	}

	void Connect()
	{
		if (g_tried) {
			return;
		}
		g_tried = true;
		const auto module = GetModuleHandleW(kDLL);
		if (!module) {
			logger::info("NSFW Scene Tilt not loaded: own alignment everywhere");
			return;
		}
		bool ok = true;
		auto query = Resolve<NSTQueryStageFn>(module, "NST_QueryStage", ok);
		auto set = Resolve<NSTSetOffsetFn>(module, "NST_SetStageOffset", ok);
		auto begin = Resolve<NSTScopeFn>(module, "NST_BeginStageScope", ok);
		auto end = Resolve<NSTScopeFn>(module, "NST_EndStageScope", ok);
		auto withdraw = Resolve<NSTWithdrawPreStageOffsetFn>(module, "NST_WithdrawPreStageOffset", ok);
		if (!ok) {
			logger::warn("NSFW Scene Tilt is loaded but has no (complete) Stage API: tilted scenes are not aligned inside its stage (needs NST 4.0+)");
			return;
		}
		g_query = query;
		g_set = set;
		g_begin = begin;
		g_end = end;
		g_withdraw = withdraw;
		logger::info("NSFW Scene Tilt Stage API v{} connected: tilted scenes are aligned inside NST's stage", NST_STAGE_VERSION);
	}

	bool Available()
	{
		return g_query != nullptr;
	}

	namespace
	{
		thread_local int t_scopeDepth = 0;  // nested Scopes (Restore inside a frame) open NST's scope once
	}

	Scope::Scope()
	{
		if (g_begin && g_end) {
			if (t_scopeDepth++ == 0) {
				g_begin();
			}
			_active = true;
		}
	}

	Scope::~Scope()
	{
		if (_active && --t_scopeDepth == 0) {
			g_end();
		}
	}

	State Query(const std::vector<RE::FormID>& a_actors, Frame& a_frame, std::string* a_why)
	{
		a_frame.ready = false;
		a_frame.baseline.assign(a_actors.size(), RE::NiPoint3{});
		if (!g_query || a_actors.empty()) {
			return State::kOriginal;
		}
		size_t unmanaged = 0, ready = 0;
		bool first = true;
		for (size_t i = 0; i < a_actors.size(); ++i) {
			NSTStage s{};
			const auto st = g_query(a_actors[i], &s);
			if (st == NST_STAGE_UNMANAGED) {
				++unmanaged;
				continue;
			}
			if (st != NST_STAGE_READY) {
				if (a_why) {
					*a_why = std::format("actor {:08X} {}", a_actors[i], st == NST_STAGE_PENDING ? "pending"sv : "in an unknown state"sv);
				}
				return State::kWait;
			}
			if (s.size < sizeof(NSTStage) || s.version != NST_STAGE_VERSION || !Finite(s.rotation, 9) || !Finite(s.pivot, 3) ||
				!Finite(s.baselineLocal, 3)) {
				if (a_why) {
					*a_why = std::format("actor {:08X}: unusable stage data (size {}, version {})", a_actors[i], s.size, s.version);
				}
				return State::kWait;
			}
			if (first) {
				first = false;
				a_frame.thread = s.thread;
				a_frame.epoch = s.epoch;
				a_frame.revision = s.revision;
				for (int r = 0; r < 3; ++r) {
					for (int c = 0; c < 3; ++c) {
						a_frame.rot.entry[r][c] = s.rotation[r * 3 + c];
					}
				}
				a_frame.rotT = a_frame.rot.Transpose();
				a_frame.pivot = { s.pivot[0], s.pivot[1], s.pivot[2] };
			} else if (s.thread != a_frame.thread || s.epoch != a_frame.epoch || s.revision != a_frame.revision) {
				if (a_why) {
					*a_why = "actors on different stages / revisions"s;
				}
				return State::kWait;
			}
			a_frame.baseline[i] = { s.baselineLocal[0], s.baselineLocal[1], s.baselineLocal[2] };
			++ready;
		}
		if (unmanaged == a_actors.size()) {
			return State::kOriginal;
		}
		if (unmanaged > 0) {
			if (a_why) {
				*a_why = std::format("{} of {} actors on NST's stage", ready, a_actors.size());
			}
			return State::kWait;
		}
		a_frame.ready = true;
		return State::kReady;
	}

	bool KeptWithLost(const std::vector<RE::FormID>& a_actors, const Frame& a_kept, std::vector<bool>& a_lost)
	{
		a_lost.assign(a_actors.size(), false);
		if (!g_query || a_actors.empty() || !a_kept.ready) {
			return false;
		}
		size_t ready = 0, pending = 0;
		for (size_t i = 0; i < a_actors.size(); ++i) {
			NSTStage s{};
			const auto st = g_query(a_actors[i], &s);
			if (st == NST_STAGE_PENDING) {
				a_lost[i] = true;
				++pending;
			} else if (st == NST_STAGE_READY && s.size >= sizeof(NSTStage) && s.version == NST_STAGE_VERSION && s.thread == a_kept.thread &&
					   s.epoch == a_kept.epoch && s.revision == a_kept.revision) {
				++ready;
			} else {
				return false;
			}
		}
		return ready > 0 && pending > 0;
	}

	bool Submit(RE::FormID a_actor, const Frame& a_frame, const RE::NiPoint3& a_share, uint32_t* a_code)
	{
		if (!g_set) {
			return false;
		}
		const float v[3]{ a_share.x, a_share.y, a_share.z };
		const auto r = g_set(a_actor, a_frame.epoch, a_frame.revision, kOwner, v);
		if (a_code) {
			*a_code = r;
		}
		return r != 0;
	}

	bool Release(RE::FormID a_actor, uint64_t a_epoch, uint64_t a_revision, uint32_t* a_code)
	{
		if (!g_set) {
			return false;
		}
		const float zero[3]{};
		const auto r = g_set(a_actor, a_epoch, a_revision, kOwner, zero);
		if (a_code) {
			*a_code = r;
		}
		return r != 0;
	}

	bool Withdraw(RE::FormID a_actor, const Frame& a_frame, const RE::NiPoint3& a_lastWritten, const RE::NiPoint3& a_offset, uint32_t* a_code)
	{
		if (!g_withdraw) {
			return false;
		}
		const float last[3]{ a_lastWritten.x, a_lastWritten.y, a_lastWritten.z };
		const float off[3]{ a_offset.x, a_offset.y, a_offset.z };
		const auto r = g_withdraw(a_actor, a_frame.epoch, a_frame.revision, last, off);
		if (a_code) {
			*a_code = r;
		}
		return r != 0;
	}
}
