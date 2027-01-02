#include "Environment.h"

#include <TlHelp32.h>

#include <cctype>
#include <cwctype>

#pragma comment(lib, "version.lib")

namespace OAA::Environment
{
	namespace
	{
		std::uint32_t g_skse = 0;
		std::mutex g_settingsLock;
		std::string g_lastSettings;

		std::string Lower(std::string a_s)
		{
			std::transform(a_s.begin(), a_s.end(), a_s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return a_s;
		}

		std::string Narrow(const std::wstring& a_w)
		{
			if (a_w.empty()) {
				return {};
			}
			const int n = ::WideCharToMultiByte(CP_UTF8, 0, a_w.c_str(), static_cast<int>(a_w.size()), nullptr, 0, nullptr, nullptr);
			std::string s(static_cast<size_t>(n), '\0');
			::WideCharToMultiByte(CP_UTF8, 0, a_w.c_str(), static_cast<int>(a_w.size()), s.data(), n, nullptr, nullptr);
			return s;
		}

		// "1.2.3.4" from the DLL's version resource, empty when it has none
		std::string FileVersion(const std::wstring& a_path)
		{
			DWORD handle = 0;
			const DWORD size = ::GetFileVersionInfoSizeW(a_path.c_str(), &handle);
			if (size == 0) {
				return {};
			}
			std::vector<std::byte> data(size);
			if (!::GetFileVersionInfoW(a_path.c_str(), 0, size, data.data())) {
				return {};
			}
			VS_FIXEDFILEINFO* info = nullptr;
			UINT len = 0;
			if (!::VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&info), &len) || !info || len < sizeof(VS_FIXEDFILEINFO)) {
				return {};
			}
			return std::format("{}.{}.{}.{}", HIWORD(info->dwFileVersionMS), LOWORD(info->dwFileVersionMS), HIWORD(info->dwFileVersionLS),
				LOWORD(info->dwFileVersionLS));
		}

		struct Module
		{
			std::string name;  // file name as loaded
			std::wstring path;
		};

		// every DLL loaded from a ...\SKSE\Plugins\ folder (MO2's virtual Data folder included)
		std::vector<Module> SKSEPlugins()
		{
			std::vector<Module> out;
			const auto snap = ::CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, ::GetCurrentProcessId());
			if (snap == INVALID_HANDLE_VALUE) {
				return out;
			}
			MODULEENTRY32W me{};
			me.dwSize = sizeof(me);
			for (BOOL ok = ::Module32FirstW(snap, &me); ok; ok = ::Module32NextW(snap, &me)) {
				std::wstring path = me.szExePath;
				std::wstring lower = path;
				std::transform(lower.begin(), lower.end(), lower.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
				if (lower.find(L"\\skse\\plugins\\") != std::wstring::npos) {
					out.push_back({ Narrow(me.szModule), std::move(path) });
				}
			}
			::CloseHandle(snap);
			std::sort(out.begin(), out.end(), [](const Module& a, const Module& b) { return Lower(a.name) < Lower(b.name); });
			return out;
		}
	}

	void SetSKSEVersion(std::uint32_t a_packed) { g_skse = a_packed; }

	void LogStartup()
	{
		const auto& game = REL::Module::get();
		const auto runtime = REL::Module::IsVR() ? "VR" : REL::Module::IsAE() ? "AE" : "SE";
		logger::info("environment: Skyrim {} {} ({}), SKSE {}.{}.{}", runtime, game.version().string("."), Narrow(std::wstring(game.filename().data())),
			(g_skse >> 24) & 0xFF, (g_skse >> 16) & 0xFF, (g_skse >> 4) & 0xFFF);

		const auto plugins = SKSEPlugins();
		// versions of the DLLs that matter most for scenes (frameworks, skeleton / body editors)
		static constexpr std::array kKey{ "ostim.dll"sv, "sexlabutil.dll"sv, "papyrusutil.dll"sv, "skee64.dll"sv, "skeevr.dll"sv,
			"thenewgentleman.dll"sv, "obody.dll"sv, "accuratepenetration.dll"sv, "tms_nsfwscenetilt.dll"sv, "hdtsmp64.dll"sv, "cbp.dll"sv, "slhandguard.dll"sv };
		std::string key;
		for (const auto& m : plugins) {
			const auto lower = Lower(m.name);
			if (std::find(kKey.begin(), kKey.end(), lower) != kKey.end()) {
				const auto v = FileVersion(m.path);
				key += std::format(" {}{}", m.name, v.empty() ? ""s : " " + v);
			}
		}
		logger::info("environment: scene-related DLLs:{}", key.empty() ? " (none)"s : key);
		if (std::any_of(plugins.begin(), plugins.end(), [](const Module& m) { return Lower(m.name) == "slhandguard.dll"; })) {
			// user report: with these on, hands ended up far from the partner even with little alignment
			logger::warn("environment: SLHandGuard.dll is loaded - if hands end up far from the partner, set SizeFix=0 and IncludePlayer=0 in SLHandGuard's settings");
		}
		std::string all;
		for (const auto& m : plugins) {
			all += (all.empty() ? "" : ", ") + m.name;
		}
		logger::info("environment: {} SKSE plugins loaded: {}", plugins.size(), all.empty() ? "(none found)"s : all);

		// plugin files that change bodies, skeletons or scenes (name match, so add-ons show up too)
		if (const auto dh = RE::TESDataHandler::GetSingleton()) {
			static constexpr std::array kWords{ "ostim"sv, "sexlab"sv, "gentle"sv, "tng"sv, "schlong"sv, "sos"sv, "obody"sv, "heel"sv,
				"xpmse"sv, "skeleton"sv, "racemenu"sv, "creature"sv, "furniture"sv, "slal"sv };
			std::string files;
			size_t total = 0;
			for (const auto file : dh->files) {
				if (!file || file->compileIndex == 0xFF) {
					continue;
				}
				++total;
				const auto lower = Lower(file->fileName);
				for (const auto w : kWords) {
					if (lower.find(w) != std::string::npos) {
						files += (files.empty() ? "" : ", ") + std::string(file->fileName);
						break;
					}
				}
			}
			logger::info("environment: {} active plugin files; scene/body related: {}", total, files.empty() ? "(none)"s : files);
		}

		std::error_code ec;
		const bool skeleton = std::filesystem::exists("Data/meshes/actors/character/character assets/skeleton_female.nif", ec) ||
		                      std::filesystem::exists("Data/meshes/actors/character/character assets/skeleton.nif", ec);
		logger::info("environment: loose humanoid skeleton files: {}", skeleton ? "present (custom skeleton such as XPMSE)" : "none (vanilla or packed in a BSA)");
	}

	namespace
	{
		std::string JoinTags(const std::vector<std::string>& a_tags)
		{
			std::string out;
			for (const auto& t : a_tags) {
				out += (out.empty() ? "" : ",") + t;
			}
			return out.empty() ? "-" : out;
		}
	}

	void LogSettingsIfChanged(const Settings& s)
	{
		const auto line = std::format(
			"enabled={} mode={} move={} strength={:.2f} h/v={:.2f}/{:.2f} maxOffset={:.0f} settle/sample={:.1f}/{:.1f} legIK={} keepFeet={} kneelLift={} tiptoe={:.1f}/{:.2f}{} standRise={:.0f} kneelSink={:.0f} spread={:.2f}/{:.0f}/{:.1f} armIK={} followMove={} ownLegs={} "
			"spineLean={:.2f} neckIK={} neckAll={} neckMax={:.0f} heelAware={} restoreHeels={} sceneScale={} carry={} hold={} group={} creatures={} creatureHeight={} bipedIK={} bipedReach=auto sexlab={} sexlabHands={} contact={:.0f} skipHeightTags={} ppaFollow={} ppaPenisBase={} furniture={} "
			"probe={} maxLift={:.0f} seatDrop={} nst={} writeNode={} updateHook={} verbose={}{}",
			s.enabled, s.mode == Mode::kStage ? "stage" : "realtime", static_cast<int>(s.moveMode), s.strength, s.horizontalScale, s.verticalScale,
			s.maxOffset, s.settleSeconds, s.sampleSeconds, s.legIK, s.keepFeetOnFloor, s.kneelLift, s.tiptoeMax, s.tiptoeShare, s.tiptoeSex ? "+sex" : "", s.standRiseMax, s.kneelSink, s.spreadShare, s.spreadMaxAngle, s.spreadMinDrop, s.armIK, s.followManualMove, s.followOwnLegs, s.spineLean, s.neckIK, s.neckAllMouth, s.neckMaxAngle, s.heelAware, s.restoreHeels, s.sceneScale, s.carryFallback, s.holdFallback, s.groupFallback, s.creatures,
			s.creatureHeight, s.bipedIK, s.sexlab, s.sexlabHands, s.contactDistance, JoinTags(s.skipHeightTags), s.ppaFollow, s.ppaPenisBase, s.furniture, s.surfaceProbe, s.maxLift, s.seatDrop, s.nst, s.writeNode, s.updateHook, s.verbose,
			REL::Module::IsVR() ? std::format(" vrMovePlayer={} vrLegIK={} vrReapply={} vrPoseHook={} (leg IK in VR: {})", s.vrMovePlayer, s.vrLegIK, s.vrLegIKReapply, VRPostAnimationHooked(), s.LegIKOn() ? "on" : "off") : ""s);
		std::scoped_lock lock(g_settingsLock);
		if (line != g_lastSettings) {
			logger::info("settings: {}", line);
			g_lastSettings = line;
		}
	}
}
