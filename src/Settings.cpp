#include "Settings.h"

namespace OAA
{
	namespace
	{
		constexpr auto kIniPath = L"Data\\SKSE\\Plugins\\OStimAnchorAlign.ini";

		std::wstring ReadRaw(const wchar_t* a_section, const wchar_t* a_key)
		{
			wchar_t buf[128]{};
			::GetPrivateProfileStringW(a_section, a_key, L"", buf, static_cast<DWORD>(std::size(buf)), kIniPath);
			std::wstring s = buf;
			// strip trailing inline comments and whitespace
			if (auto p = s.find_first_of(L";#"); p != std::wstring::npos) {
				s.resize(p);
			}
			while (!s.empty() && iswspace(s.back())) {
				s.pop_back();
			}
			return s;
		}

		float ReadFloat(const wchar_t* a_section, const wchar_t* a_key, float a_default)
		{
			const auto s = ReadRaw(a_section, a_key);
			if (s.empty()) {
				return a_default;
			}
			wchar_t* end = nullptr;
			const float v = std::wcstof(s.c_str(), &end);
			return end == s.c_str() ? a_default : v;
		}

		int ReadInt(const wchar_t* a_section, const wchar_t* a_key, int a_default)
		{
			const auto s = ReadRaw(a_section, a_key);
			if (s.empty()) {
				return a_default;
			}
			wchar_t* end = nullptr;
			const long v = std::wcstol(s.c_str(), &end, 0);
			return end == s.c_str() ? a_default : static_cast<int>(v);
		}
	}

	namespace
	{
		std::mutex g_cacheLock;
		bool g_cached = false;
		std::filesystem::file_time_type g_cachedTime{};
		Settings g_cache;
		std::chrono::steady_clock::time_point g_cachedAt{};
	}

	Settings Settings::Load()
	{
		// ~100 GetPrivateProfileString calls, each opening the file (slower under MO2's VFS):
		// only read again when the file changed
		std::error_code ec;
		const auto time = std::filesystem::last_write_time(std::filesystem::path(kIniPath), ec);
		std::scoped_lock lock(g_cacheLock);
		// MO2's VFS can keep showing the old time after an edit made outside the game, so the cache
		// also expires after 2 s
		const auto now = std::chrono::steady_clock::now();
		if (!ec && g_cached && time == g_cachedTime && now - g_cachedAt < std::chrono::seconds(2)) {
			return g_cache;
		}
		g_cache = ReadIni();
		g_cached = !ec;
		g_cachedTime = time;
		g_cachedAt = now;
		return g_cache;
	}

	Settings Settings::ReadIni()
	{
		Settings s;
		s.enabled = ReadInt(L"General", L"bEnabled", 1) != 0;
		s.mode = static_cast<Mode>(std::clamp(ReadInt(L"General", L"iMode", 1), 0, 1));
		s.settleSeconds = std::clamp(ReadFloat(L"General", L"fSettleSeconds", s.settleSeconds), 0.0f, 10.0f);
		s.sampleSeconds = std::clamp(ReadFloat(L"General", L"fSampleSeconds", s.sampleSeconds), 0.1f, 30.0f);
		s.smoothSeconds = std::clamp(ReadFloat(L"General", L"fSmoothSeconds", s.smoothSeconds), 0.0f, 10.0f);
		s.moveMode = static_cast<MoveMode>(std::clamp(ReadInt(L"General", L"iMoveMode", 0), 0, 3));
		s.strength = std::clamp(ReadFloat(L"General", L"fStrength", s.strength), 0.0f, 2.0f);
		s.horizontalScale = std::clamp(ReadFloat(L"General", L"fHorizontalScale", s.horizontalScale), 0.0f, 2.0f);
		s.verticalScale = std::clamp(ReadFloat(L"General", L"fVerticalScale", s.verticalScale), 0.0f, 2.0f);
		s.maxOffset = std::clamp(ReadFloat(L"General", L"fMaxOffset", s.maxOffset), 0.0f, 500.0f);
		s.minHeightDiff = std::clamp(ReadFloat(L"General", L"fMinHeightDiff", s.minHeightDiff), 0.0f, 1.0f);
		s.apartDistance = std::clamp(ReadFloat(L"General", L"fApartDistance", s.apartDistance), 0.0f, 1000.0f);
		s.groundedHeight = std::clamp(ReadFloat(L"General", L"fGroundedHeight", s.groundedHeight), 0.0f, 200.0f);
		s.groundedZMobility = std::clamp(ReadFloat(L"General", L"fGroundedZMobility", s.groundedZMobility), 0.0f, 1.0f);
		s.legIK = ReadInt(L"LegIK", L"bEnabled", 1) != 0;
		s.maxLegDrop = std::clamp(ReadFloat(L"LegIK", L"fMaxDrop", s.maxLegDrop), 0.0f, 100.0f);
		s.keepFeetOnFloor = ReadInt(L"LegIK", L"bKeepFeetOnFloor", 1) != 0;
		s.kneelLift = ReadInt(L"LegIK", L"bKneelLift", 1) != 0;
		s.kneelRiseShare = std::clamp(ReadFloat(L"LegIK", L"fKneelRiseShare", s.kneelRiseShare), 0.05f, 0.95f);
		s.kneelHeight = std::clamp(ReadFloat(L"LegIK", L"fKneelHeight", s.kneelHeight), 0.0f, 100.0f);
		s.kneelMinHipHeight = std::clamp(ReadFloat(L"LegIK", L"fKneelMinHipHeight", s.kneelMinHipHeight), 0.0f, 200.0f);
		s.maxKneelRise = std::clamp(ReadFloat(L"LegIK", L"fMaxKneelRise", s.maxKneelRise), 0.0f, 100.0f);
		s.tiptoeMax = std::clamp(ReadFloat(L"LegIK", L"fTiptoeMax", s.tiptoeMax), 0.0f, 10.0f);
		s.tiptoeShare = std::clamp(ReadFloat(L"LegIK", L"fTiptoeShare", s.tiptoeShare), 0.05f, 0.95f);
		s.tiptoeSex = ReadInt(L"LegIK", L"bTiptoeSex", 1) != 0;
		s.standRiseMax = std::clamp(ReadFloat(L"LegIK", L"fStandRiseMax", s.standRiseMax), 0.0f, 30.0f);
		s.kneelSink = std::clamp(ReadFloat(L"LegIK", L"fKneelSink", s.kneelSink), 0.0f, 30.0f);
		s.lyingMeet = std::clamp(ReadFloat(L"LegIK", L"fLyingMeet", s.lyingMeet), 0.0f, 15.0f);
		s.spreadShare = std::clamp(ReadFloat(L"LegIK", L"fSpreadShare", s.spreadShare), 0.0f, 0.9f);
		s.spreadMaxAngle = std::clamp(ReadFloat(L"LegIK", L"fSpreadMaxAngle", s.spreadMaxAngle), 0.0f, 35.0f);
		s.spreadMinDrop = std::clamp(ReadFloat(L"LegIK", L"fSpreadMinDrop", s.spreadMinDrop), 0.0f, 20.0f);
		s.lyingHeight = std::clamp(ReadFloat(L"General", L"fLyingHeight", s.lyingHeight), 0.0f, 200.0f);
		s.kneelTorsoUp = std::clamp(ReadFloat(L"LegIK", L"fKneelTorsoUp", s.kneelTorsoUp), 0.0f, 100.0f);
		s.armIK = ReadInt(L"ArmIK", L"bEnabled", 1) != 0;
		s.handReach = std::clamp(ReadFloat(L"ArmIK", L"fReach", s.handReach), 1.0f, 100.0f);
		s.maxHandShift = std::clamp(ReadFloat(L"ArmIK", L"fMaxShift", s.maxHandShift), 0.0f, 100.0f);
		s.handSmoothSeconds = std::clamp(ReadFloat(L"ArmIK", L"fSmoothSeconds", s.handSmoothSeconds), 0.0f, 5.0f);
		s.wristFollow = std::clamp(ReadFloat(L"ArmIK", L"fWristFollow", s.wristFollow), 0.0f, 1.0f);
		s.maxWristAngle = std::clamp(ReadFloat(L"ArmIK", L"fMaxWristAngle", s.maxWristAngle), 0.0f, 180.0f);
		s.elbowSwivel = std::clamp(ReadFloat(L"ArmIK", L"fElbowSwivel", s.elbowSwivel), 0.0f, 120.0f);
		s.wristTwist = std::clamp(ReadFloat(L"ArmIK", L"fWristTwist", s.wristTwist), 0.0f, 1.0f);
		s.handRelease = std::clamp(ReadFloat(L"ArmIK", L"fReleaseDistance", s.handRelease), 1.0f, 3.0f);
		s.skipUnboundSkin = ReadInt(L"ArmIK", L"bSkipUnfollowableMeshes", 1) != 0;
		s.followManualMove = ReadInt(L"ArmIK", L"bFollowManualMove", 1) != 0;
		s.followOwnLegs = ReadInt(L"ArmIK", L"bFollowOwnLegs", 1) != 0;
		s.spineLean = std::clamp(ReadFloat(L"ArmIK", L"fSpineLean", s.spineLean), 0.0f, 1.0f);
		s.maxSpineLean = std::clamp(ReadFloat(L"ArmIK", L"fMaxSpineLean", s.maxSpineLean), 0.0f, 60.0f);
		s.pauseKey = static_cast<uint32_t>(std::clamp(ReadInt(L"General", L"iPauseKey", 0xC5), 0, 0xFF));
		s.pauseModifier = static_cast<uint32_t>(std::clamp(ReadInt(L"General", L"iPauseModifier", 0x2A), 0, 0xFF));
		s.markKey = static_cast<uint32_t>(std::clamp(ReadInt(L"General", L"iMarkKey", 0), 0, 0xFF));
		s.language = std::clamp(ReadInt(L"General", L"iLanguage", 0), 0, 3);
		for (const wchar_t c : ReadRaw(L"General", L"sLanguageFile")) {
			if (c < 0x80) {
				s.languageFile.push_back(static_cast<char>(c));  // file names are ASCII
			}
		}
		s.breastUp = ReadFloat(L"ArmIK", L"fBreastUp", 0.0f);
		s.breastForward = ReadFloat(L"ArmIK", L"fBreastForward", 0.0f);
		s.neckIK = ReadInt(L"NeckIK", L"bEnabled", 1) != 0;
		s.neckAllMouth = ReadInt(L"NeckIK", L"bAllMouthRules", 0) != 0;
		s.neckMaxAngle = std::clamp(ReadFloat(L"NeckIK", L"fMaxAngle", s.neckMaxAngle), 0.0f, 60.0f);
		s.neckReach = std::clamp(ReadFloat(L"NeckIK", L"fReach", s.neckReach), 1.0f, 100.0f);
		s.lipDrop = std::clamp(ReadFloat(L"NeckIK", L"fLipDrop", s.lipDrop), -1.0f, 8.0f);
		s.neckSmoothSeconds = std::clamp(ReadFloat(L"NeckIK", L"fSmoothSeconds", s.neckSmoothSeconds), 0.0f, 5.0f);
		s.neckUpright = std::clamp(ReadFloat(L"NeckIK", L"fUprightHeight", s.neckUpright), 0.0f, 100.0f);
		s.neckFaceDown = std::clamp(ReadFloat(L"NeckIK", L"fFaceDown", s.neckFaceDown), -1.0f, 1.0f);
		s.neckHeadRest = std::clamp(ReadFloat(L"NeckIK", L"fHeadRestHeight", s.neckHeadRest), 0.0f, 100.0f);
		s.heelAware = ReadInt(L"General", L"bHeelAware", 1) != 0;
		s.restoreHeels = ReadInt(L"General", L"bRestoreHeels", 1) != 0;
		s.sceneScale = ReadInt(L"General", L"bSceneScale", 1) != 0;
		s.carryFallback = ReadInt(L"General", L"bCarryFallback", 1) != 0;
		s.holdFallback = ReadInt(L"General", L"bHoldFallback", 1) != 0;
		s.groupFallback = ReadInt(L"General", L"bGroupFallback", 1) != 0;
		s.creatures = ReadInt(L"Creatures", L"bEnabled", 1) != 0;
		s.bipedIK = ReadInt(L"Creatures", L"bBipedIK", 0) != 0;
		s.creatureHeight = std::clamp(ReadInt(L"Creatures", L"iHeightMode", 0), 0, 1);
		s.sexlab = ReadInt(L"SexLab", L"bEnabled", 1) != 0;
		s.sexlabHands = ReadInt(L"SexLab", L"bHandRules", 1) != 0;
		s.flowerGirls = ReadInt(L"FlowerGirls", L"bEnabled", 1) != 0;
		s.contactDistance = std::clamp(ReadFloat(L"SexLab", L"fContactDistance", s.contactDistance), 1.0f, 200.0f);
		{
			// missing key = default list; an empty value = no tags
			wchar_t buf[512]{};
			::GetPrivateProfileStringW(L"SexLab", L"sSkipHeightTags", L"petite", buf, static_cast<DWORD>(std::size(buf)), kIniPath);
			std::wstring raw = buf;
			if (auto p = raw.find_first_of(L";#"); p != std::wstring::npos) {
				raw.resize(p);
			}
			s.skipHeightTags.clear();
			std::string tag;
			const auto flush = [&]() {
				if (!tag.empty()) {
					s.skipHeightTags.push_back(tag);
					tag.clear();
				}
			};
			for (const wchar_t c : raw) {
				if (c == L',' || iswspace(c)) {
					flush();
				} else if (c < 0x80) {
					tag.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));  // SexLab tags are ASCII
				}
			}
			flush();
		}
		s.ppaFollow = ReadInt(L"PPA", L"bFollowTargets", 1) != 0;
		s.ppaPenisBase = ReadInt(L"PPA", L"bPenisBase", 1) != 0;
		s.furniture = ReadInt(L"Furniture", L"bEnabled", 1) != 0;
		s.surfaceProbe = std::clamp(ReadInt(L"Furniture", L"iSurfaceProbe", 1), 0, 2);
		s.restHeight = std::clamp(ReadFloat(L"Furniture", L"fRestHeight", s.restHeight), 0.0f, 60.0f);
		s.bodyClearance = std::clamp(ReadFloat(L"Furniture", L"fBodyClearance", s.bodyClearance), 0.0f, 30.0f);
		s.kneeClearance = std::clamp(ReadFloat(L"Furniture", L"fKneeClearance", s.kneeClearance), 0.0f, 30.0f);
		s.maxLift = std::clamp(ReadFloat(L"Furniture", L"fMaxLift", s.maxLift), 0.0f, 60.0f);
		s.liftPartners = ReadInt(L"Furniture", L"bLiftPartners", 1) != 0;
		s.seatDrop = ReadInt(L"Furniture", L"bSeatDrop", 1) != 0;
		s.nst = ReadInt(L"NST", L"bEnabled", 1) != 0;
		s.verbose = ReadInt(L"Debug", L"bVerboseLog", 0) != 0;
		s.commandFile = ReadInt(L"Debug", L"bCommandFile", 0) != 0;
		s.updateHook = std::clamp(ReadInt(L"Debug", L"iUpdateHook", 1), 0, 1);
		s.writeNode = std::clamp(ReadInt(L"Debug", L"iWriteNode", 0), 0, 2);
		s.vrMovePlayer = ReadInt(L"VR", L"bMovePlayer", 0) != 0;
		s.vrLegIK = ReadInt(L"VR", L"bLegIK", 0) != 0;
		s.vrLegIKReapply = std::clamp(ReadInt(L"VR", L"iLegIKReapply", 1), 0, 1);
		return s;
	}

	namespace
	{
		void WriteRaw(const wchar_t* a_section, const wchar_t* a_key, const std::wstring& a_value)
		{
			// leading space keeps the "key = value" layout (it is trimmed when read)
			const std::wstring v = L" " + a_value;
			::WritePrivateProfileStringW(a_section, a_key, v.c_str(), kIniPath);
		}
		void WriteFloat(const wchar_t* a_section, const wchar_t* a_key, float a_value)
		{
			WriteRaw(a_section, a_key, std::format(L"{:.3g}", a_value));
		}
		void WriteInt(const wchar_t* a_section, const wchar_t* a_key, int a_value)
		{
			WriteRaw(a_section, a_key, std::to_wstring(a_value));
		}
		void WriteHex(const wchar_t* a_section, const wchar_t* a_key, uint32_t a_value)
		{
			WriteRaw(a_section, a_key, std::format(L"0x{:02X}", a_value));
		}
	}

	void Settings::Save() const
	{
		{
			std::scoped_lock lock(g_cacheLock);
			g_cached = false;
		}
		WriteInt(L"General", L"bEnabled", enabled ? 1 : 0);
		WriteHex(L"General", L"iPauseKey", pauseKey);
		WriteHex(L"General", L"iPauseModifier", pauseModifier);
		WriteInt(L"General", L"iLanguage", language);
		WriteRaw(L"General", L"sLanguageFile", std::wstring(languageFile.begin(), languageFile.end()));
		WriteInt(L"General", L"iMode", static_cast<int>(mode));
		WriteFloat(L"General", L"fSettleSeconds", settleSeconds);
		WriteFloat(L"General", L"fSampleSeconds", sampleSeconds);
		WriteFloat(L"General", L"fSmoothSeconds", smoothSeconds);
		WriteInt(L"General", L"iMoveMode", static_cast<int>(moveMode));
		WriteFloat(L"General", L"fStrength", strength);
		WriteFloat(L"General", L"fHorizontalScale", horizontalScale);
		WriteFloat(L"General", L"fVerticalScale", verticalScale);
		WriteFloat(L"General", L"fMaxOffset", maxOffset);
		WriteFloat(L"General", L"fMinHeightDiff", minHeightDiff);
		WriteFloat(L"General", L"fApartDistance", apartDistance);
		WriteFloat(L"General", L"fGroundedHeight", groundedHeight);
		WriteFloat(L"General", L"fGroundedZMobility", groundedZMobility);
		WriteFloat(L"General", L"fLyingHeight", lyingHeight);
		WriteInt(L"LegIK", L"bEnabled", legIK ? 1 : 0);
		WriteFloat(L"LegIK", L"fMaxDrop", maxLegDrop);
		WriteInt(L"LegIK", L"bKeepFeetOnFloor", keepFeetOnFloor ? 1 : 0);
		WriteInt(L"LegIK", L"bKneelLift", kneelLift ? 1 : 0);
		WriteFloat(L"LegIK", L"fKneelRiseShare", kneelRiseShare);
		WriteFloat(L"LegIK", L"fKneelHeight", kneelHeight);
		WriteFloat(L"LegIK", L"fKneelMinHipHeight", kneelMinHipHeight);
		WriteFloat(L"LegIK", L"fMaxKneelRise", maxKneelRise);
		WriteFloat(L"LegIK", L"fTiptoeMax", tiptoeMax);
		WriteFloat(L"LegIK", L"fTiptoeShare", tiptoeShare);
		WriteInt(L"LegIK", L"bTiptoeSex", tiptoeSex ? 1 : 0);
		WriteFloat(L"LegIK", L"fStandRiseMax", standRiseMax);
		WriteFloat(L"LegIK", L"fLyingMeet", lyingMeet);
		WriteFloat(L"LegIK", L"fKneelSink", kneelSink);
		WriteFloat(L"LegIK", L"fSpreadShare", spreadShare);
		WriteFloat(L"LegIK", L"fSpreadMaxAngle", spreadMaxAngle);
		WriteFloat(L"LegIK", L"fSpreadMinDrop", spreadMinDrop);
		WriteFloat(L"LegIK", L"fKneelTorsoUp", kneelTorsoUp);
		WriteInt(L"ArmIK", L"bEnabled", armIK ? 1 : 0);
		WriteFloat(L"ArmIK", L"fReach", handReach);
		WriteFloat(L"ArmIK", L"fMaxShift", maxHandShift);
		WriteFloat(L"ArmIK", L"fSmoothSeconds", handSmoothSeconds);
		WriteFloat(L"ArmIK", L"fWristFollow", wristFollow);
		WriteFloat(L"ArmIK", L"fMaxWristAngle", maxWristAngle);
		WriteFloat(L"ArmIK", L"fElbowSwivel", elbowSwivel);
		WriteFloat(L"ArmIK", L"fWristTwist", wristTwist);
		WriteFloat(L"ArmIK", L"fReleaseDistance", handRelease);
		WriteInt(L"ArmIK", L"bSkipUnfollowableMeshes", skipUnboundSkin ? 1 : 0);
		WriteInt(L"ArmIK", L"bFollowManualMove", followManualMove ? 1 : 0);
		WriteInt(L"ArmIK", L"bFollowOwnLegs", followOwnLegs ? 1 : 0);
		WriteFloat(L"ArmIK", L"fSpineLean", spineLean);
		WriteFloat(L"ArmIK", L"fMaxSpineLean", maxSpineLean);
		WriteFloat(L"ArmIK", L"fBreastUp", breastUp);
		WriteFloat(L"ArmIK", L"fBreastForward", breastForward);
		WriteInt(L"NeckIK", L"bEnabled", neckIK ? 1 : 0);
		WriteInt(L"NeckIK", L"bAllMouthRules", neckAllMouth ? 1 : 0);
		WriteFloat(L"NeckIK", L"fMaxAngle", neckMaxAngle);
		WriteFloat(L"NeckIK", L"fReach", neckReach);
		WriteFloat(L"NeckIK", L"fLipDrop", lipDrop);
		WriteFloat(L"NeckIK", L"fSmoothSeconds", neckSmoothSeconds);
		WriteFloat(L"NeckIK", L"fUprightHeight", neckUpright);
		WriteFloat(L"NeckIK", L"fFaceDown", neckFaceDown);
		WriteFloat(L"NeckIK", L"fHeadRestHeight", neckHeadRest);
		WriteInt(L"General", L"bHeelAware", heelAware ? 1 : 0);
		WriteInt(L"General", L"bRestoreHeels", restoreHeels ? 1 : 0);
		WriteInt(L"General", L"bSceneScale", sceneScale ? 1 : 0);
		WriteInt(L"General", L"bCarryFallback", carryFallback ? 1 : 0);
		WriteInt(L"General", L"bHoldFallback", holdFallback ? 1 : 0);
		WriteInt(L"General", L"bGroupFallback", groupFallback ? 1 : 0);
		WriteInt(L"Creatures", L"bEnabled", creatures ? 1 : 0);
		WriteInt(L"Creatures", L"bBipedIK", bipedIK ? 1 : 0);
		WriteInt(L"Creatures", L"iHeightMode", creatureHeight);
		WriteInt(L"SexLab", L"bEnabled", sexlab ? 1 : 0);
		WriteInt(L"SexLab", L"bHandRules", sexlabHands ? 1 : 0);
		WriteInt(L"FlowerGirls", L"bEnabled", flowerGirls ? 1 : 0);
		WriteFloat(L"SexLab", L"fContactDistance", contactDistance);
		WriteInt(L"PPA", L"bFollowTargets", ppaFollow ? 1 : 0);
		WriteInt(L"PPA", L"bPenisBase", ppaPenisBase ? 1 : 0);
		WriteInt(L"Furniture", L"bEnabled", furniture ? 1 : 0);
		WriteInt(L"Furniture", L"iSurfaceProbe", surfaceProbe);
		WriteFloat(L"Furniture", L"fRestHeight", restHeight);
		WriteFloat(L"Furniture", L"fBodyClearance", bodyClearance);
		WriteFloat(L"Furniture", L"fKneeClearance", kneeClearance);
		WriteFloat(L"Furniture", L"fMaxLift", maxLift);
		WriteInt(L"Furniture", L"bLiftPartners", liftPartners ? 1 : 0);
		WriteInt(L"Furniture", L"bSeatDrop", seatDrop ? 1 : 0);
		WriteInt(L"NST", L"bEnabled", nst ? 1 : 0);
		WriteInt(L"VR", L"bMovePlayer", vrMovePlayer ? 1 : 0);
		WriteInt(L"Debug", L"bVerboseLog", verbose ? 1 : 0);
		WriteInt(L"Debug", L"iUpdateHook", updateHook);
	}
}
