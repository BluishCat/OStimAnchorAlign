#include "UI.h"

#include "Aligner.h"
#include "FlowerGirlsBridge.h"
#include "OStimBridge.h"
#include "PPABridge.h"
#include "Settings.h"
#include "SexLabBridge.h"
#include "TestScene.h"

#include "SKSEMenuFramework.h"

namespace OAA::UI
{
	namespace
	{
		using namespace ImGuiMCP;

		Settings g_cfg;
		bool g_dirty = false;
		std::chrono::steady_clock::time_point g_lastChange{};
		std::atomic<bool> g_capturing{ false };
		bool g_registered = false;

		// ---------- language ----------
		// English and Japanese are built in. Other languages (and fixes to the built-in ones) come from
		// SKSE/Plugins/OStimAnchorAlign/lang/<name>.json: { "language": "Deutsch", "gameLanguage": "GERMAN",
		// "strings": { "<English text>": "<translation>" } }. Missing or empty strings fall back to the
		// built-in text, so a file made for an older version still works.

		struct LangFile
		{
			std::string stem;  // file name without .json
			std::string name;  // shown in the language list
			std::string game;  // sLanguage of the game this file is picked for in "Auto", upper case
			std::unordered_map<std::string, std::string> text;
		};

		std::vector<LangFile> g_langFiles;
		const LangFile* g_lang = nullptr;  // active translation file, if any
		bool g_builtinJa = false;
		int g_resolvedFor = -1;
		std::string g_resolvedFile;

		std::string Upper(std::string a_s)
		{
			std::ranges::transform(a_s, a_s.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
			return a_s;
		}

		void LoadLanguageFiles()
		{
			g_langFiles.clear();
			g_lang = nullptr;
			g_resolvedFor = -1;
			const std::filesystem::path dir{ "Data/SKSE/Plugins/OStimAnchorAlign/lang" };
			std::error_code ec;
			if (!std::filesystem::is_directory(dir, ec)) {
				return;
			}
			for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
				const auto& p = entry.path();
				const auto stem = p.stem().string();
				if (!entry.is_regular_file() || _stricmp(p.extension().string().c_str(), ".json") != 0 || stem.empty() || stem.front() == '_') {
					continue;  // _template.json is for translators
				}
				std::ifstream in{ p, std::ios::binary };
				const auto j = nlohmann::json::parse(in, nullptr, false, true);
				if (j.is_discarded() || !j.is_object() || !j.contains("strings") || !j["strings"].is_object()) {
					logger::warn("language file {}: not valid JSON or no \"strings\" object; skipped", p.filename().string());
					continue;
				}
				LangFile f;
				f.stem = stem;
				f.name = j.value("language", stem);
				f.game = Upper(j.value("gameLanguage", std::string{}));
				for (const auto& [k, v] : j["strings"].items()) {
					if (v.is_string() && !v.get_ref<const std::string&>().empty()) {
						f.text.emplace(k, v.get<std::string>());
					}
				}
				logger::info("language file {}: '{}', {} strings", p.filename().string(), f.name, f.text.size());
				g_langFiles.push_back(std::move(f));
			}
			std::ranges::sort(g_langFiles, {}, &LangFile::name);
		}

		const std::string& GameLanguage()
		{
			static std::string lang = [] {
				if (auto ini = RE::INISettingCollection::GetSingleton()) {
					if (auto s = ini->GetSetting("sLanguage:General"); s && s->GetString()) {
						return Upper(s->GetString());
					}
				}
				return std::string{ "ENGLISH" };
			}();
			return lang;
		}

		const LangFile* FileForGame(const std::string& a_game)
		{
			for (const auto& f : g_langFiles) {
				if (f.game == a_game || (f.game.empty() && Upper(f.stem) == a_game)) {
					return &f;
				}
			}
			return nullptr;
		}

		bool IsJapaneseFile(const LangFile& a_file) { return a_file.game == "JAPANESE" || (a_file.game.empty() && Upper(a_file.stem) == "JAPANESE"); }

		void ResolveLanguage()
		{
			if (g_resolvedFor == g_cfg.language && g_resolvedFile == g_cfg.languageFile) {
				return;
			}
			g_resolvedFor = g_cfg.language;
			g_resolvedFile = g_cfg.languageFile;
			g_lang = nullptr;
			g_builtinJa = false;
			switch (g_cfg.language) {
			case 1:
				break;
			case 2:
				g_builtinJa = true;
				g_lang = FileForGame("JAPANESE");
				break;
			case 3:
				for (const auto& f : g_langFiles) {
					if (_stricmp(f.stem.c_str(), g_cfg.languageFile.c_str()) == 0) {
						g_lang = &f;
						g_builtinJa = IsJapaneseFile(f);
					}
				}
				break;
			default:
				g_builtinJa = GameLanguage() == "JAPANESE";
				g_lang = FileForGame(GameLanguage());
				break;
			}
		}

		const char* T(const char* a_en, const char* a_ja)
		{
			ResolveLanguage();
			if (g_lang) {
				if (auto it = g_lang->text.find(a_en); it != g_lang->text.end()) {
					return it->second.c_str();
				}
			}
			return g_builtinJa ? a_ja : a_en;
		}

		// visible label + stable ImGui id (labels change with the language)
		std::string L(const char* a_en, const char* a_ja, const char* a_id) { return std::format("{}##{}", T(a_en, a_ja), a_id); }

		// ---------- key names ----------

		std::string KeyName(uint32_t a_code)
		{
			static const std::unordered_map<uint32_t, const char*> names{
				{ 0x01, "Esc" }, { 0x0E, "Backspace" }, { 0x0F, "Tab" }, { 0x1C, "Enter" }, { 0x1D, "L-Ctrl" }, { 0x2A, "L-Shift" },
				{ 0x36, "R-Shift" }, { 0x38, "L-Alt" }, { 0x39, "Space" }, { 0x3A, "Caps Lock" }, { 0x3B, "F1" }, { 0x3C, "F2" },
				{ 0x3D, "F3" }, { 0x3E, "F4" }, { 0x3F, "F5" }, { 0x40, "F6" }, { 0x41, "F7" }, { 0x42, "F8" }, { 0x43, "F9" },
				{ 0x44, "F10" }, { 0x45, "Num Lock" }, { 0x46, "Scroll Lock" }, { 0x47, "Num 7" }, { 0x48, "Num 8" }, { 0x49, "Num 9" },
				{ 0x4A, "Num -" }, { 0x4B, "Num 4" }, { 0x4C, "Num 5" }, { 0x4D, "Num 6" }, { 0x4E, "Num +" }, { 0x4F, "Num 1" },
				{ 0x50, "Num 2" }, { 0x51, "Num 3" }, { 0x52, "Num 0" }, { 0x53, "Num ." }, { 0x57, "F11" }, { 0x58, "F12" },
				{ 0x9C, "Num Enter" }, { 0x9D, "R-Ctrl" }, { 0xB5, "Num /" }, { 0xB7, "Print Screen" }, { 0xB8, "R-Alt" },
				{ 0xC5, "Pause" }, { 0xC7, "Home" }, { 0xC8, "Up" }, { 0xC9, "Page Up" }, { 0xCB, "Left" }, { 0xCD, "Right" },
				{ 0xCF, "End" }, { 0xD0, "Down" }, { 0xD1, "Page Down" }, { 0xD2, "Insert" }, { 0xD3, "Delete" },
				{ 0x02, "1" }, { 0x03, "2" }, { 0x04, "3" }, { 0x05, "4" }, { 0x06, "5" }, { 0x07, "6" }, { 0x08, "7" },
				{ 0x09, "8" }, { 0x0A, "9" }, { 0x0B, "0" }, { 0x0C, "-" }, { 0x0D, "=" }, { 0x10, "Q" }, { 0x11, "W" },
				{ 0x12, "E" }, { 0x13, "R" }, { 0x14, "T" }, { 0x15, "Y" }, { 0x16, "U" }, { 0x17, "I" }, { 0x18, "O" },
				{ 0x19, "P" }, { 0x1A, "[" }, { 0x1B, "]" }, { 0x1E, "A" }, { 0x1F, "S" }, { 0x20, "D" }, { 0x21, "F" },
				{ 0x22, "G" }, { 0x23, "H" }, { 0x24, "J" }, { 0x25, "K" }, { 0x26, "L" }, { 0x27, ";" }, { 0x28, "'" },
				{ 0x29, "`" }, { 0x2B, "\\" }, { 0x2C, "Z" }, { 0x2D, "X" }, { 0x2E, "C" }, { 0x2F, "V" }, { 0x30, "B" },
				{ 0x31, "N" }, { 0x32, "M" }, { 0x33, "," }, { 0x34, "." }, { 0x35, "/" },
			};
			if (a_code == 0) {
				return "-";
			}
			if (auto it = names.find(a_code); it != names.end()) {
				return it->second;
			}
			return std::format("0x{:02X}", a_code);
		}

		bool IsModifier(uint32_t a_code)
		{
			return a_code == 0x2A || a_code == 0x36 || a_code == 0x1D || a_code == 0x9D || a_code == 0x38 || a_code == 0xB8;
		}

		uint32_t HeldModifier()
		{
			static const std::array<std::pair<int, uint32_t>, 6> mods{ std::pair{ VK_LSHIFT, 0x2Au }, std::pair{ VK_RSHIFT, 0x36u },
				std::pair{ VK_LCONTROL, 0x1Du }, std::pair{ VK_RCONTROL, 0x9Du }, std::pair{ VK_LMENU, 0x38u }, std::pair{ VK_RMENU, 0xB8u } };
			for (auto [vk, code] : mods) {
				if (::GetAsyncKeyState(vk) & 0x8000) {
					return code;
				}
			}
			return 0;
		}

		// ---------- change tracking ----------

		void Changed()
		{
			g_dirty = true;
			g_lastChange = std::chrono::steady_clock::now();
			Aligner::Get().ApplySettings(g_cfg);
		}

		void SaveIfDirty(bool a_force)
		{
			if (!g_dirty) {
				return;
			}
			if (!a_force && std::chrono::steady_clock::now() - g_lastChange < 400ms) {
				return;
			}
			g_cfg.Save();
			g_dirty = false;
		}

		void Help(const char* a_en, const char* a_ja)
		{
			SameLine();
			TextDisabled("(?)");
			if (IsItemHovered()) {
				SetTooltip("%s", T(a_en, a_ja));
			}
		}

		void Check(const char* a_en, const char* a_ja, const char* a_id, bool* a_value)
		{
			if (Checkbox(L(a_en, a_ja, a_id).c_str(), a_value)) {
				Changed();
			}
		}

		void Slider(const char* a_en, const char* a_ja, const char* a_id, float* a_value, float a_min, float a_max, const char* a_fmt = "%.2f")
		{
			if (SliderFloat(L(a_en, a_ja, a_id).c_str(), a_value, a_min, a_max, a_fmt, ImGuiSliderFlags_AlwaysClamp)) {
				Changed();
			}
		}

		template <class E>
		void EnumCombo(const char* a_en, const char* a_ja, const char* a_id, E* a_value, std::initializer_list<std::pair<const char*, const char*>> a_items)
		{
			std::vector<const char*> items;
			for (auto& [en, ja] : a_items) {
				items.push_back(T(en, ja));
			}
			int v = static_cast<int>(*a_value);
			if (Combo(L(a_en, a_ja, a_id).c_str(), &v, items.data(), static_cast<int>(items.size()))) {
				*a_value = static_cast<E>(v);
				Changed();
			}
		}

		// ---------- running scenes: manual override of who moves ----------

		void RenderRunningScenes(Aligner& a_aligner)
		{
			SeparatorText(T("Running scenes", "実行中のシーン"));
			const auto scenes = a_aligner.RunningScenes();
			if (scenes.empty()) {
				TextDisabled("%s", T("No scene is running. Open this menu during a scene to choose who moves and whose hands reach.",
									   "実行中のシーンはありません。シーン中にこのメニューを開くと、誰を動かすか、誰の手を届かせるかを選べます。"));
				return;
			}
			Help("Overrides the automatic choice for one scene. \"Stays in place\": this actor is never moved (hands and neck still reach). \"Takes the whole correction\": this actor moves for everyone, also up and down, even if that lifts its feet off the floor or pushes them into it; the others stay. \"Hands\": \"As animated\" turns the arm IK off for this actor in this scene (for scenes where a bent arm goes into a body); the hands ease back right away. \"Legs\" / \"Neck\": \"As animated\" turns the leg IK / neck IK off for this actor in this scene; without leg IK the actor is handled as with leg IK off on the page \"1. Basic\": a standing actor is no longer lowered by bending the knees and stays at floor height (a height gap is then left to the neck), and without neck IK the head eases back to the animation (in a kiss the partner bends alone). \"Pose\": sets how this actor's pose is read instead of measuring it from the bone heights (which can tip either way with the actor's height in the same scene); it decides how the actor may move: standing only goes down (knees bend), kneeling can raise the hips, lying / sitting is not moved up or down, lifted takes the height difference. Changes apply at once (body and pose: in per-stage mode after the stage is measured again).",
				"自動の選び方を、このシーンだけ上書きします。「動かさない」：この人は動かしません（手と首は届かせます）。「補正を全部引き受ける」：この人が全員分動きます。上下にも動くので、足が床から浮いたり床に沈んだりすることがあります。ほかの人は動かしません。「手」：「アニメのまま」にすると、このシーンではこの人の腕のIKを止めます（曲げた腕が体にめり込むシーン用）。手はすぐ元に戻ります。「脚」「首」：「アニメのまま」にすると、このシーンではこの人の脚のIK／首のIKを止めます。脚のIKを止めると「1. 基本」ページで脚のIKをオフにしたときと同じ扱いになり、立っている人を膝を曲げて下げず、床の高さのままにします（身長差は首で合わせることになります）。首のIKを止めると頭はアニメの向きに戻ります（キスでは相手だけが首を曲げます）。「姿勢」：この人の姿勢を、ボーンの高さから測る代わりに指定します（同じシーンでも身長しだいで判定が変わることがあるため）。姿勢で動き方が決まります：立っている＝下にだけ動く（膝を曲げる）、膝立ち＝腰を上げられる、寝ている・座っている＝上下に動かさない、浮いている＝高さの差を引き受ける。変更はすぐに反映されます（体と姿勢は、ステージごとに固定の方式ではステージを測り直した後）。");
			const char* roleItems[] = { T("Auto", "自動"), T("Stays in place", "動かさない"), T("Takes the whole correction", "補正を全部引き受ける") };
			const char* handItems[] = { T("Reach the partner", "相手に届かせる"), T("As animated", "アニメのまま") };
			const char* legItems[] = { T("Bend to fit", "曲げて合わせる"), T("As animated", "アニメのまま") };
			const char* poseItems[] = { T("Auto (from the bones)", "自動（ボーンから判定）"), T("Standing", "立っている"), T("Kneeling", "膝立ち"),
				T("Lying / sitting", "寝ている・座っている"), T("Lifted (off the floor)", "浮いている（持ち上げ）") };
			for (const auto& s : scenes) {
				PushID(s.threadID);
				Text("%s", std::format("{} {}: {}", FlowerGirls::IsThread(s.threadID) ? "Flower Girls" : s.threadID >= 1000 ? "SexLab" : "OStim",
					FlowerGirls::IsThread(s.threadID) ? s.threadID - FlowerGirls::kThreadBase : s.threadID >= 1000 ? s.threadID - 1000 : s.threadID, s.nodeID).c_str());
				bool off = s.off;
				std::vector<int8_t> roles;
				std::vector<int8_t> noArms;
				std::vector<int8_t> poses;
				std::vector<int8_t> noLegs;
				std::vector<int8_t> noNeck;
				for (const auto& a : s.actors) {
					roles.push_back(a.role);
					noArms.push_back(a.noArms ? 1 : 0);
					poses.push_back(a.poseOverride);
					noLegs.push_back(a.noLegs ? 1 : 0);
					noNeck.push_back(a.noNeck ? 1 : 0);
				}
				bool changed = false;
				if (Checkbox(L("No correction in this scene", "このシーンは補正しない", "off").c_str(), &off)) {
					changed = true;
				}
				BeginDisabled(off);
				for (size_t i = 0; i < s.actors.size(); ++i) {
					const auto& a = s.actors[i];
					PushID(static_cast<int>(i));
					const char* pose = a.pose == "creature" ? T("creature", "クリーチャー") : a.pose == "lying" ? T("lying", "寝ている") :
					                   a.pose == "kneeling"  ? T("kneeling", "膝立ち") : a.pose == "standing" ? T("standing", "立っている") : T("lifted", "浮いている");
					Text("%s", std::format("{}: {}{} - {}{}, {} {:.2f}, {} {:+.1f} / {:+.1f}", i, a.name, a.player ? " (player)" : "", pose, a.poseOverride ? T(" (set by hand)", "（指定）") : "", T("height", "身長"), a.height,
								   T("offset (side / up)", "補正（横／上下）"), std::sqrt(a.offset.x * a.offset.x + a.offset.y * a.offset.y), a.offset.z)
								   .c_str());
					if (a.creature && !a.fixedCreature)
						TextDisabled("%s", T("Creature (biped IK enabled)", "クリーチャー（二足歩行のIK有効）"));
					if (a.fixedCreature) {
						TextDisabled("%s", T("(fixed creature)", "（クリーチャーは動かしません）"));
					} else {
						// one labelled row per thing the override decides: the body (who moves), the hands (arm IK)
						Indent();
						int r = a.role;
						SetNextItemWidth(260.0f);
						if (Combo(L("Body", "体", "role").c_str(), &r, roleItems, 3)) {
							roles[i] = static_cast<int8_t>(r);
							changed = true;
						}
						int p = std::clamp<int>(a.poseOverride, 0, 4);
						SetNextItemWidth(260.0f);
						if (Combo(L("Pose", "姿勢", "pose").c_str(), &p, poseItems, 5)) {
							poses[i] = static_cast<int8_t>(p);
							changed = true;
						}
						// the VR player's arms are only bent with [VR] bMovePlayer
						if (!(REL::Module::IsVR() && a.player && !g_cfg.vrMovePlayer)) {
							BeginDisabled(!g_cfg.armIK);
							int h = a.noArms ? 1 : 0;
							SetNextItemWidth(260.0f);
							if (Combo(L("Hands", "手", "hands").c_str(), &h, handItems, 2)) {
								noArms[i] = static_cast<int8_t>(h);
								changed = true;
							}
							EndDisabled();
							if (!g_cfg.armIK) {
								SameLine();
								TextDisabled("%s", T("(arm IK is off on the page \"1. Basic\")", "（「1. 基本」ページで腕のIKがオフ）"));
							}
							BeginDisabled(!g_cfg.LegIKOn());
							int l = a.noLegs ? 1 : 0;
							SetNextItemWidth(260.0f);
							if (Combo(L("Legs", "脚", "legs").c_str(), &l, legItems, 2)) {
								noLegs[i] = static_cast<int8_t>(l);
								changed = true;
							}
							EndDisabled();
							if (!g_cfg.LegIKOn()) {
								SameLine();
								TextDisabled("%s", T("(leg IK is off)", "（脚のIKがオフ）"));
							}
							BeginDisabled(!g_cfg.neckIK);
							int k = a.noNeck ? 1 : 0;
							SetNextItemWidth(260.0f);
							if (Combo(L("Neck", "首", "neck").c_str(), &k, handItems, 2)) {
								noNeck[i] = static_cast<int8_t>(k);
								changed = true;
							}
							EndDisabled();
							if (!g_cfg.neckIK) {
								SameLine();
								TextDisabled("%s", T("(neck IK is off)", "（首のIKがオフ）"));
							}
						}
						Unindent();
					}
					PopID();
				}
				EndDisabled();
				if (!s.rules.empty()) {
					PushTextWrapPos(0.0f);
					TextDisabled("%s", std::format("{} {}", T("Rules in use:", "使っているルール："), s.rules).c_str());
					PopTextWrapPos();
				}
				bool remember = s.remembered == 1;
				const bool rememberChanged = Checkbox(
					(s.threadID >= 1000 ? L("Remember for this animation (all stages)", "このアニメで覚える（全ステージ）", "remember") :
										  L("Remember for this scene id", "このシーンIDで覚える", "remember"))
						.c_str(),
					&remember);
				Help("Saved in SKSE/Plugins/OStimAnchorAlign/overrides.json (with MO2: in overwrite) and used again whenever this animation plays. Positions are counted as in the list above, whoever plays them. Untick to forget it.",
					"SKSE/Plugins/OStimAnchorAlign/overrides.json（MO2ではoverwrite）に保存し、このアニメが再生されるたびに使います。上の一覧の番号（ポジション）で覚えるので、演じる人が変わっても同じ番号に効きます。チェックを外すと忘れます。");
				bool rememberHeights = s.remembered == 2;
				BeginDisabled(s.heights.empty());
				const bool heightsChanged = Checkbox(
					std::format("{} ({})##rememberHeights", T("Remember only for these heights", "この身長の組み合わせだけで覚える"), s.heights.empty() ? "?" : s.heights).c_str(),
					&rememberHeights);
				EndDisabled();
				Help("Like OStim's alignment: saved for this animation and these heights only (skeleton scale x 100 per position, in the order of the list above). When this animation plays with these heights, this entry is used; with other heights, the entry for the whole animation (if any) is used. Untick to forget it.",
					"OStimのアライメントと同じく、このアニメとこの身長の組み合わせだけに保存します（ポジションごとのスケール×100を上の一覧の順に並べたもの）。同じアニメを同じ身長の組み合わせで再生するとこちらを使い、身長が違うときはアニメ全体の設定（あれば）を使います。チェックを外すと忘れます。");
				if (changed || rememberChanged || heightsChanged) {
					const int8_t mode = heightsChanged ? (rememberHeights ? 2 : 0) : rememberChanged ? (remember ? 1 : 0) : s.remembered;
					a_aligner.SetOverride(s.threadID, off, roles, noArms, poses, noLegs, noNeck, mode);
				}
				PopID();
			}
		}

		// ---------- the pages ----------
		// 1. Basic: what most users touch. 2. Running scenes: manual override during a scene.
		// 3. Advanced: every tuning value, one closed heading per feature. 4. Exceptions & tests.

		void RenderStatus(Aligner& a_aligner)
		{
			const bool paused = a_aligner.IsPaused();
			if (!g_cfg.enabled) {
				TextColored(ImVec4{ 1.0f, 0.5f, 0.4f, 1.0f }, "%s", T("Disabled", "無効"));
			} else if (paused) {
				TextColored(ImVec4{ 1.0f, 0.8f, 0.3f, 1.0f }, "%s", T("Paused", "一時停止中"));
			} else {
				TextColored(ImVec4{ 0.5f, 0.9f, 0.5f, 1.0f }, "%s", T("Active", "動作中"));
			}
			SameLine();
			if (Button(paused ? L("Resume", "再開", "pause").c_str() : L("Pause", "一時停止", "pause").c_str())) {
				a_aligner.TogglePause();
			}
		}

		void Footer()
		{
			Spacing();
			TextDisabled("%s", T("Changes apply immediately and are saved to OStimAnchorAlign.ini.",
								   "変更はすぐに反映され、OStimAnchorAlign.ini に保存されます。"));
		}

		// page names in the menu's language. SMF keeps the order of registration, the numbers are a
		// fallback for versions that sort by name. RenameSection (SMF 3) relabels them when the language changes.
		struct PageName
		{
			const char* en;
			const char* ja;
		};
		constexpr PageName kPages[] = { { "1. Basic", "1. 基本" }, { "2. Running scenes", "2. 実行中のシーン" },
			{ "3. Advanced", "3. 詳細設定" }, { "4. Exceptions & tests", "4. 例外対応・テスト" } };
		constexpr const char* kSection = "OStim Anchor Align";
		std::string g_pageNames[std::size(kPages)];  // names the pages are registered under now

		std::string EscapePath(const std::string& a_name)
		{
			std::string out;
			for (const char c : a_name) {
				if (c == '/') {
					out += '\\';
				}
				out += c;
			}
			return out;
		}

		void SyncPageNames()
		{
			for (std::size_t i = 0; i < std::size(kPages); ++i) {
				const std::string want = T(kPages[i].en, kPages[i].ja);
				if (want.empty() || want == g_pageNames[i]) {
					continue;
				}
				if (SKSEMenuFramework::RenameSection(std::format("{}/{}", kSection, EscapePath(g_pageNames[i])), EscapePath(want))) {
					g_pageNames[i] = want;
				}
			}
		}

		void __stdcall RenderBasic()
		{
			SaveIfDirty(false);
			SyncPageNames();  // after a language change
			auto& aligner = Aligner::Get();
			RenderStatus(aligner);
			if (const auto n = aligner.RunningScenes().size(); n > 0) {
				TextDisabled("%s", std::format("{} {}", n, T("scene(s) running: to choose who moves or whose hands reach, open the page \"2. Running scenes\".",
															   "件のシーンが実行中です。動かす人や手を届かせる人を選ぶには「2. 実行中のシーン」ページを開いてください。"))
									   .c_str());
			}

			SeparatorText(T("General", "全般"));
			Check("Enable", "有効にする", "enabled", &g_cfg.enabled);

			// language
			{
				// built-in entries, then every translation file except Japanese ones (those refine "日本語")
				std::vector<const char*> items{ T("Auto (game language)", "自動（ゲームの言語）"), "English", "日本語" };
				std::vector<const LangFile*> files;
				int lang = std::min(g_cfg.language, 2);
				for (const auto& f : g_langFiles) {
					if (IsJapaneseFile(f)) {
						continue;
					}
					if (g_cfg.language == 3 && _stricmp(f.stem.c_str(), g_cfg.languageFile.c_str()) == 0) {
						lang = static_cast<int>(items.size());
					}
					items.push_back(f.name.c_str());
					files.push_back(&f);
				}
				if (Combo("Language / 言語##lang", &lang, items.data(), static_cast<int>(items.size()))) {
					if (lang < 3) {
						g_cfg.language = lang;
						g_cfg.languageFile.clear();
					} else {
						g_cfg.language = 3;
						g_cfg.languageFile = files[lang - 3]->stem;
					}
					Changed();
				}
				Help("Japanese text needs \"EnableJapanese = true\" in SKSEMenuFramework.ini (Chinese, Korean, Cyrillic etc. likewise). Other languages: put a translation file in SKSE/Plugins/OStimAnchorAlign/lang (copy _template.json; \"Reload INI\" on the page \"4. Exceptions & tests\" reloads it).",
					"日本語を表示するには、SKSEMenuFramework.ini で EnableJapanese = true にしてください（中国語・韓国語・キリル文字なども同様）。ほかの言語は、SKSE/Plugins/OStimAnchorAlign/lang に翻訳ファイルを置いてください（_template.json をコピーして作ります。「4. 例外対応・テスト」ページの「INIを読み直す」で再読み込みします）。");
			}

			// hotkey
			{
				Text("%s", T("Pause hotkey", "一時停止キー"));
				SameLine();
				std::string current = g_cfg.pauseModifier ? KeyName(g_cfg.pauseModifier) + " + " + KeyName(g_cfg.pauseKey) : KeyName(g_cfg.pauseKey);
				if (g_capturing) {
					current = T("Press a key... (Esc: cancel)", "キーを押してください…（Esc：キャンセル）");
				}
				if (Button(std::format("{}##hotkey", current).c_str())) {
					g_capturing = true;
				}
				SameLine();
				if (Button(L("Clear", "解除", "hotkeyclear").c_str())) {
					g_cfg.pauseKey = 0;
					g_cfg.pauseModifier = 0;
					g_capturing = false;
					Changed();
				}
				Help("Click, then press the key. Hold Shift/Ctrl/Alt while pressing it to add a modifier.",
					"クリックしてからキーを押してください。Shift・Ctrl・Alt を押しながら押すと、同時押しのキーとして登録されます。");
			}

			SeparatorText(T("Body alignment", "体の位置合わせ"));
			EnumCombo("Mode", "補正方式", "mode", &g_cfg.mode,
				{ { "Realtime (every frame)", "毎フレーム追従" }, { "Per stage (steady)", "ステージごとに固定（安定）" } });
			EnumCombo("Who moves", "動かす側", "movemode", &g_cfg.moveMode,
				{ { "Split between all", "全員で分担" }, { "Shorter actors", "背の低い側" }, { "Taller actors", "背の高い側" }, { "NPCs only", "NPCだけ" } });
			Help("Mainly decides the sideways part. Up and down follow the poses: lying actors and fixed creatures keep their height, standing actors only go down (bending the knees), and when one actor is on the floor and the other isn't, the one off the floor takes it all. To choose the actor yourself, use the page \"2. Running scenes\" during the scene.",
				"主に横方向の分担を決めます。上下は姿勢で決まります。寝ている人と固定されたクリーチャーは高さを変えず、立っている人は下にだけ動き（膝を曲げる）、片方が床にいてもう片方が浮いているときは浮いている側が全部動きます。動かす人を自分で選ぶには、シーン中に「2. 実行中のシーン」ページを使ってください。");
			Slider("Strength", "補正の強さ", "strength", &g_cfg.strength, 0.0f, 2.0f);
			Slider("Max offset", "移動の上限", "maxoffset", &g_cfg.maxOffset, 0.0f, 100.0f, "%.0f");

			SeparatorText(T("Features", "機能"));
			TextDisabled("%s", T("Fine-tuning for each feature is on the page \"3. Advanced\".", "機能ごとの細かい調整は「3. 詳細設定」ページにあります。"));
			Check("Bend knees of tall standing actors", "背の高い側の膝を曲げる", "legik", &g_cfg.legIK);
			Check("Make touching hands reach", "触る手を相手に届かせる", "armik", &g_cfg.armIK);
			Help("Touching hands (groping, holding, handjob ...) bend the arm so the palm reaches the partner. To turn it off for one actor in one scene, use \"Hands\" on the page \"2. Running scenes\".",
				"触る手（揉む、つかむ、手コキなど）の腕を曲げて、手のひらを相手に届かせます。特定のシーンの特定の人だけ止めるには、「2. 実行中のシーン」ページの「手」を使ってください。");
			Check("Turn the head so mouths meet", "首と頭を回して口を届かせる", "neckik", &g_cfg.neckIK);
			Help("When the body correction can't line up the mouths (for example a kiss during sex, where the hips come first), the neck and head turn so the mouth reaches. The player's head is never turned in VR.",
				"体全体の補正だけでは口が合わないとき（セックス中のキスなど、腰が優先されるステージ）、首と頭を回して口を届かせます。VRではプレイヤーの頭は動かしません。");
			BeginDisabled(!g_cfg.neckIK);
			Check("Also other mouth actions (oral, nipples ...)", "キス以外の口の動作にも使う（オーラル、乳首など）", "neckall", &g_cfg.neckAllMouth);
			EndDisabled();
			Check("Include high-heel lift", "ハイヒールの高さも補正する", "heel", &g_cfg.heelAware);
			Help("Heels lift the whole body, which the animation doesn't expect. With this on, the lift counts as part of the height difference (hips, faces and hands). No effect when OStim removes heels.",
				"ヒールは体全体を持ち上げますが、アニメはそれを想定していません。オンにすると、ヒールの分も身長差として補正します（腰・顔・手）。OStimがヒールを外している場合は影響しません。");
			BeginDisabled(!g_cfg.heelAware);
			Check("Keep heels on the floor", "ヒールが床に埋まらないようにする", "restoreheels", &g_cfg.restoreHeels);
			Help("Many standing scenes make OStim remove the heel lift, so the shoes sink into the floor. This gives the lift back while the actor stands.",
				"多くの立ちシーンでOStimがヒールの持ち上げを外すため、靴が床に埋まります。立っている間はその持ち上げを戻します。");
			EndDisabled();
			Check("Align creature scenes", "クリーチャーとのシーンも補正する", "creatures", &g_cfg.creatures);
			Help("Compatible bipeds can share the correction when biped IK is enabled. Off = creature scenes are left alone.",
				"二足歩行のIKが有効な場合、対応するクリーチャーも補正されます。オフにすると、クリーチャーとのシーンは何もしません。");
			Check("Align furniture scenes", "家具のシーンも補正する", "furniture", &g_cfg.furniture);
			Help("OStim scenes on beds, chairs, benches, tables and walls. Per furniture type settings are in anchors.json (\"furniture\").",
				"ベッド・椅子・ベンチ・テーブル・壁などを使うOStimのシーンです。家具の種類ごとの設定は anchors.json の \"furniture\" にあります。");
			if (SexLab::IsConnected()) {
				Check("Align SexLab scenes", "SexLabのシーンも補正する", "sexlab", &g_cfg.sexlab);
				Help("SexLab only tags whole animations (Vaginal, Oral, Kissing...), without saying who does what in which stage. The rules are guessed from the tags and the position genders; of each guess only the pairing whose body parts the animation really brings together is used.",
					"SexLabのアニメにはタグ（Vaginal、Oral、Kissingなど）しかなく、ステージごとに誰が何をしているかの情報がありません。タグとポジションの性別から補正ルールを推測し、その中からアニメで実際に近づいている部位の組み合わせだけを使います。");
			}
			if (FlowerGirls::Loaded()) {
				Check("Align Flower Girls scenes", "Flower Girlsのシーンも補正する", "flowergirls", &g_cfg.flowerGirls);
				Help("Flower Girls says nothing about its scenes except the animation name. The kind of contact is guessed from the name (Blowjob, Doggy, Kissing...) and handled like a SexLab scene: only the pairing whose body parts the animation really brings together is used. Turn off \"Scale actors\" in Flower Girls' MCM, or Flower Girls itself evens out the heights. anchors.json \"flowerGirlsGroups\" can set the tags of an animation by hand.",
					"Flower Girlsはアニメ名以外の情報を出しません。アニメ名（Blowjob、Doggy、Kissingなど）から接触の種類を推測し、SexLabのシーンと同じように、アニメで実際に近づいている部位の組み合わせだけを使います。Flower GirlsのMCMの「Scale actors」はオフにしてください（オンだとFlower Girls自身が身長をそろえます）。アニメごとのタグは anchors.json の \"flowerGirlsGroups\" で指定できます。");
			}

			SeparatorText(T("Common adjustments", "よく使う調整"));
			BeginDisabled(!g_cfg.legIK);
			Slider("Max lowering", "下げる量の上限", "maxdrop", &g_cfg.maxLegDrop, 0.0f, 60.0f, "%.0f");
			Slider("Kiss / oral: max tiptoe", "キス・オーラル：背伸びの上限", "tiptoe", &g_cfg.tiptoeMax, 0.0f, 10.0f, "%.1f");
			Help("When two standing actors kiss, the shorter one rises on tiptoe up to this far (heels up, balls of the feet on the floor) instead of the taller one bending all the way down. Oral: a standing actor rises the same way to a taller partner who sits or kneels and can't come down. 0 = off.",
				"立ったままキスするとき、背の高い側がすべて膝を曲げる代わりに、背の低い側がここまで背伸びします（かかとを上げ、つま先側は床に付けたまま）。オーラルでは、座るか膝立ちで下がれない背の高い相手に合わせて、立っている側が同じように背伸びします。0でオフ。");
			EndDisabled();
			BeginDisabled(!g_cfg.armIK);
			Slider("Breast: hand up/down", "胸：手の位置（上下）", "breastup", &g_cfg.breastUp, -15.0f, 15.0f, "%.1f");
			Help("Moves hands on breasts up (+) or down (-). Useful when the body has bigger breasts than the animation was made for.",
				"胸に触れる手を上（＋）か下（－）にずらします。アニメの想定より胸が大きい体型のときに使います。");
			Slider("Breast: hand forward/back", "胸：手の位置（前後）", "breastfwd", &g_cfg.breastForward, -15.0f, 15.0f, "%.1f");
			Help("Moves hands on breasts away from (+) or toward (-) the chest.", "胸に触れる手を体から離す（＋）か、体に寄せる（－）方向にずらします。");
			EndDisabled();

			Footer();
		}

		void __stdcall RenderScenes()
		{
			SaveIfDirty(false);
			auto& aligner = Aligner::Get();
			RenderStatus(aligner);
			RenderRunningScenes(aligner);
		}

		// a closed-by-default heading for one feature; greyed out (still openable) while the feature is off
		bool Section(const char* a_en, const char* a_ja, const char* a_id, bool a_featureOn = true)
		{
			const auto label = a_featureOn ? L(a_en, a_ja, a_id) : std::format("{}  {}##{}", T(a_en, a_ja), T("(off on page 1)", "（1ページ目でオフ）"), a_id);
			return CollapsingHeader(label.c_str());
		}

		void __stdcall RenderAdvanced()
		{
			SaveIfDirty(false);
			PushTextWrapPos(0.0f);
			TextDisabled("%s", T("Fine-tuning. The defaults suit most setups; open a heading only when something looks off.",
								   "細かい調整です。ほとんどの環境では標準値のままで大丈夫です。気になる点があるときだけ見出しを開いてください。"));
			PopTextWrapPos();

			if (Section("Body alignment", "体の位置合わせ", "secbody")) {
				Slider("Horizontal scale", "水平方向の倍率", "hscale", &g_cfg.horizontalScale, 0.0f, 2.0f);
				Slider("Vertical scale", "上下方向の倍率", "vscale", &g_cfg.verticalScale, 0.0f, 2.0f);
				Slider("Smoothing (s)", "なめらかさ（秒）", "smooth", &g_cfg.smoothSeconds, 0.0f, 2.0f);
				Slider("Settle time (s)", "開始待ち（秒）", "settle", &g_cfg.settleSeconds, 0.0f, 3.0f);
				Slider("Sample time (s)", "計測時間（秒）", "sample", &g_cfg.sampleSeconds, 0.1f, 5.0f);
				Slider("Standing: foot height", "立っている判定：足の高さ", "grounded", &g_cfg.groundedHeight, 0.0f, 60.0f, "%.0f");
				Slider("Lying: pelvis/chest height", "寝そべり判定：骨盤・胸の高さ", "lying", &g_cfg.lyingHeight, 0.0f, 60.0f, "%.0f");
				PushTextWrapPos(0.0f);
				TextDisabled("%s", T("To set the pose of one actor in one scene by hand: \"Pose\" on the page \"2. Running scenes\".",
									   "特定のシーンの特定の人だけ姿勢を指定する：「2. 実行中のシーン」ページの「姿勢」"));
				PopTextWrapPos();
			}

			if (Section("Leg IK", "脚のIK", "secleg", g_cfg.legIK)) {
				BeginDisabled(!g_cfg.legIK);
				Check("Keep feet on the floor", "足を床の上に保つ", "keepfeet", &g_cfg.keepFeetOnFloor);
				Help("When a standing actor was placed lower than its partner (OStim's alignment menu, SexLab's position adjust) and its feet would sink into the floor, the knees bend so the feet stay on the floor. Up to Max lowering. Slopes and uneven ground are left as they are.",
					"立っている側が相手より低く置かれていて（OStimのアライメント、SexLabの位置調整）、足が床に沈むとき、膝を曲げて足を床の上に保ちます。最大で「下げる量の上限」まで。坂や地面の凹凸はそのままにします。");
				Check("Raise hips of kneeling actors", "膝立ちの側の腰を上げる", "kneellift", &g_cfg.kneelLift);
				BeginDisabled(!g_cfg.kneelLift);
				Slider("Kneeling actor's share", "膝立ち側の分担", "kneelshare", &g_cfg.kneelRiseShare, 0.05f, 0.95f);
				Slider("Max raise", "上げる量の上限", "maxrise", &g_cfg.maxKneelRise, 0.0f, 40.0f, "%.0f");
				EndDisabled();
				BeginDisabled(g_cfg.tiptoeMax <= 0.0f);
				Slider("Kiss: shorter actor's share", "キス：背の低い側の分担", "tipshare", &g_cfg.tiptoeShare, 0.05f, 0.95f);
				Check("Tiptoe in standing sex and embraces too", "立ったままの挿入や抱擁でも背伸びする", "tiptoesex", &g_cfg.tiptoeSex);
				Help("Standing vaginal or anal sex, and standing embraces or holds (chests kept together, e.g. fingering or groping while standing): the shorter actor rises on tiptoe by the same share and limit as in a kiss, so the taller one doesn't have to bend all the way down.",
					"立ったままの膣・アナルの挿入や、立ったままの抱擁・抱き寄せ（胸の高さを合わせるステージ。立ったままの手マンや愛撫など）でも、キスと同じ分担と上限で背の低い側が背伸びし、背の高い側だけが膝を曲げ切らないようにします。");
				EndDisabled();
				Slider("Spread the feet: share", "足を開く：分担", "spreadshare", &g_cfg.spreadShare, 0.0f, 0.9f);
				Help("A standing actor that is lowered also spreads its feet outward instead of only bending the knees, the way people stand wider to get down to a shorter partner. Share of the lowering done by the wider stance (0.4 = 40%). 0 = off.",
					"下げられる立ち姿勢の側は、膝を曲げるだけでなく足を外に開いて腰を下げます（背の低い相手に合わせて足幅を広げる立ち方）。下げる分のうち、足を開いて受け持つ割合です（0.4 = 40%）。0でオフ。");
				BeginDisabled(g_cfg.spreadShare <= 0.0f);
				Slider("Spread the feet: max stance angle", "足を開く：開く角度の上限", "spreadangle", &g_cfg.spreadMaxAngle, 0.0f, 35.0f, "%.0f");
				Slider("Spread the feet: knees alone up to", "足を開く：膝だけで下げる量", "spreadmin", &g_cfg.spreadMinDrop, 0.0f, 20.0f, "%.1f");
				Help("Small lowerings are done by the knees alone up to this far (x height); the feet spread only for the part beyond it. A foot never moves onto a partner's foot or calf.",
					"この量（身長倍）までの小さな下げは膝だけで行い、それを超えた分だけ足を開きます。相手の足やふくらはぎの上には足を動かしません。");
				EndDisabled();
				Slider("Max rise toward a partner who can't move", "動けない相手に向けて上げる量の上限", "standrise", &g_cfg.standRiseMax, 0.0f, 30.0f, "%.0f");
				Slider("Two lying partners meet halfway (max)", "寝ている2人が上下に寄せ合う量の上限", "lyingmeet", &g_cfg.lyingMeet, 0.0f, 15.0f, "%.0f");
				Help("Lying actors normally keep their height (they rest on the floor). When a rule joins two lying actors (oral while both lie, 69), each may leave the floor up to this far, up or down, so a big height difference doesn't leave the mouth above or below the part. 0 = off.",
					"寝ている人は普段は高さを変えません（床に接しているため）。寝ている2人の間にルールがある場合（2人とも寝た姿勢のオーラル、69など）だけ、それぞれこの量まで上下に動いて寄せ合います。身長差が大きいと口と部位が上下にずれたまま残るのを防ぎます。0 = オフ。");
				Slider("Kneeling kiss: max lowering", "膝立ちのキス：下げる量の上限", "kneelsink", &g_cfg.kneelSink, 0.0f, 30.0f, "%.0f");
				Help("A kneeling actor whose only contact is with the mouth (a kiss while both kneel) normally can't go down, so a taller kneeler stays upright. It goes down up to this far by sitting back toward the heels, knees planted, with the upper body leaning forward so the head stays over the partner. Also limited by the thigh and lean angles. 0 = off.",
					"口の接触（2人とも膝立ちでのキスなど）だけを持つ膝立ちの人は、普段は下がれないため、背の高い側が直立したままになります。膝を床に付けたまま腰をかかとの方へ落とし、上半身を前に傾けて頭を相手の上に保ちながら、最大でこの量まで下げます。太ももと前傾の角度でも制限されます。0でオフ。");
				Help("A standing or squatting actor whose partner can't move up or down (lying on the floor, a fixed creature) straightens the knees to go up this far, feet kept flat on the floor (e.g. cowgirl squats over a lying partner). Also limited by how far the knees can straighten. 0 = off.",
					"立っている／しゃがんでいる側の相手が上下に動けないとき（床に横になっている、固定されたクリーチャー）、足を床に付けたまま膝を伸ばして、ここまで上がります（例：横になった相手にまたがってしゃがむ騎乗位）。膝を伸ばせる量でも制限されます。0でオフ。");
				EndDisabled();
			}

			if (Section("Arm IK", "腕のIK", "secarm", g_cfg.armIK)) {
				TextDisabled("%s", T("Off for one actor in one scene: \"Hands\" on the page \"2. Running scenes\".", "特定のシーンの特定の人だけ止める：「2. 実行中のシーン」ページの「手」"));
				BeginDisabled(!g_cfg.armIK);
				Slider("Touch distance", "触っているとみなす距離", "reach", &g_cfg.handReach, 1.0f, 50.0f, "%.0f");
				Slider("Max hand shift", "手の移動の上限", "maxshift", &g_cfg.maxHandShift, 0.0f, 80.0f, "%.0f");
				Check("Hands follow manual alignment", "手動で位置調整しても手を離さない", "followmove", &g_cfg.followManualMove);
				Help("When you move an actor with OStim's alignment menu (or SexLab's position adjust), touching hands follow the partner instead of letting go, up to Max hand shift. Kissing heads (neck IK) turn after the partner's mouth the same way.",
					"OStim の位置調整メニュー（SexLab の位置調整）でアクターを動かしても、触れている手が相手についていきます。手の移動の上限まで。キス中の頭（首IK）も同じように相手の口を追います。");
				Check("Hands on own knees follow them", "自分の膝に置いた手を膝に合わせる", "ownlegs", &g_cfg.followOwnLegs);
				Help("When the knees are bent or straightened to correct the height (also for high heels), a hand resting on the actor's own knee or leg moves along instead of going through it.",
					"身長差（ハイヒールの分も含む）の補正で膝を曲げ伸ばししたとき、自分の膝や脚に置いた手が一緒に動き、突き抜けなくなります。");
				Slider("Max wrist bend (deg)", "手首の曲がりの上限（度）", "wrist", &g_cfg.maxWristAngle, 0.0f, 180.0f, "%.0f");
				Slider("Elbow swivel (deg)", "肘の回転（度）", "swivel", &g_cfg.elbowSwivel, 0.0f, 120.0f, "%.0f");
				Slider("Upper-body lean", "上半身の傾き", "lean", &g_cfg.spineLean, 0.0f, 1.0f);
				Slider("Max lean (deg)", "傾きの上限（度）", "maxlean", &g_cfg.maxSpineLean, 0.0f, 60.0f, "%.0f");
				Slider("Hand follows forearm", "手が前腕についていく割合", "follow", &g_cfg.wristFollow, 0.0f, 1.0f);
				Slider("Wrist twist kept", "手首のひねりを残す割合", "wtwist", &g_cfg.wristTwist, 0.0f, 1.0f);
				Help("0 = the hand turns around the forearm with it. 1 = the hand keeps the animation's twist (before 0.10.2).",
					"0 = 手は前腕と一緒に回ります。1 = アニメのひねりを残します（0.10.2 より前の動作）。");
				Slider("Let go distance (x touch distance)", "手を離す距離（触る距離の倍率）", "release", &g_cfg.handRelease, 1.0f, 3.0f, "%.2f");
				Slider("Hand smoothing (s)", "手のなめらかさ（秒）", "handsmooth", &g_cfg.handSmoothSeconds, 0.0f, 1.0f);
				EndDisabled();
			}

			if (Section("Neck IK", "首のIK", "secneck", g_cfg.neckIK)) {
				BeginDisabled(!g_cfg.neckIK);
				Slider("Max neck/head turn (deg)", "首と頭の回転の上限（度）", "neckmax", &g_cfg.neckMaxAngle, 0.0f, 60.0f, "%.0f");
				Slider("Touch distance", "触れているとみなす距離", "neckreach", &g_cfg.neckReach, 1.0f, 50.0f, "%.0f");
				Slider("Oral: shaft below the mouth point", "オーラル：口の基準点からペニスを通す位置（下向き）", "lipdrop", &g_cfg.lipDrop, -1.0f, 6.0f, "%.1f");
				Help("A mouth on a penis is turned so the shaft passes this far below the head's mouth point (which sits in front of the face, above the lips), measured on the head. Higher = the penis enters lower (toward the chin), lower = higher (toward the nose). -1 = off: the mouth keeps the animation's distance to the penis as before.",
					"ペニスをくわえる口は、頭の口の基準点（顔の少し前、唇より上にある）からこの量だけ下をペニスが通るように向きを合わせます。大きくすると顎寄り、小さくすると鼻寄りに入ります。-1 = オフ（従来どおりアニメの距離を保つ）。");
				Slider("Neck smoothing (s)", "首のなめらかさ（秒）", "necksmooth", &g_cfg.neckSmoothSeconds, 0.0f, 1.0f);
				Slider("Upright: head above pelvis", "上体が起きているとみなす頭と腰の高さの差", "neckupright", &g_cfg.neckUpright, 0.0f, 80.0f, "%.0f");
				Slider("Face down below", "顔が下向きとみなす値", "neckfacedown", &g_cfg.neckFaceDown, -1.0f, 1.0f, "%.2f");
				Slider("Resting head height", "頭が床についているとみなす高さ", "neckrest", &g_cfg.neckHeadRest, 0.0f, 50.0f, "%.0f");
				Help("Actors on the floor are turned when they sit up (head this far above the pelvis) or lie face down over the partner with the head off the floor. Lying on the back, side or front with the head on the floor, the head is left alone.",
					"床にいる人は、上体が起きているとき（頭が腰よりこの値以上高い）か、相手に覆いかぶさって顔が下を向き、頭が床から離れているときだけ首を回します。仰向け・横向き・うつ伏せで頭が床についているときは動かしません。");
				EndDisabled();
			}

			if (Section("Creatures", "クリーチャー", "seccreature", g_cfg.creatures)) {
				BeginDisabled(!g_cfg.creatures);
				Check("Biped IK (next scene)", "二足歩行のIK（次のシーンから）", "bipedik", &g_cfg.bipedIK);
				Help("Enable body and limb correction on compatible non-player creatures from the next scene. Unsupported skeletons stay fixed.", "次のシーンから対応するクリーチャーの体と手足を補正します。プレイヤーと非対応の骨格は対象外です。");
				int hm = g_cfg.creatureHeight;
				const char* items[] = { T("Animation reference (1.0)", "アニメの基準（1.0）"), T("Measured skeleton scale", "スケルトンの実際の大きさ") };
				if (Combo(L("Creature height", "クリーチャーの大きさ", "crheight").c_str(), &hm, items, 2)) {
					g_cfg.creatureHeight = hm;
					Changed();
				}
				Help("Reference: the creature counts as the size the animation was made for (safe default). Measured: a scaled creature is corrected for too.",
					"基準：クリーチャーはアニメが想定した大きさとみなします（安全な標準）。実際の大きさ：拡大・縮小されたクリーチャーの分も補正します。");
				EndDisabled();
			}

			if (Section("Furniture", "家具", "secfurn", g_cfg.furniture)) {
				BeginDisabled(!g_cfg.furniture);
				EnumCombo("Measure the surface", "面の高さを測る", "probe", &g_cfg.surfaceProbe,
					{ { "Off", "測らない" }, { "Furniture scenes", "家具のシーンで" }, { "Every scene (experimental)", "すべてのシーンで（試験的）" } });
				Help("Finds the seat, bed or table top under the body with the game's collision. Actors sitting or lying on it are not pushed down into it, and bodies that sank into it are lifted out.",
					"体の下にある座面・ベッド・天板の高さを、ゲームの当たり判定で調べます。その上に座っている・寝ている人を押し下げないようにし、沈み込んだ体は持ち上げます。");
				BeginDisabled(g_cfg.surfaceProbe == 0);
				Slider("Max lift", "持ち上げる量の上限", "maxlift", &g_cfg.maxLift, 0.0f, 40.0f, "%.0f");
				Check("Lift partners along", "相手も一緒に持ち上げる", "liftpartners", &g_cfg.liftPartners);
				Help("When a body is lifted out of the bed, the partners touching it (lying on top, kneeling behind) go up by the same amount, so the bodies don't go into each other. Actors standing on the floor beside the bed follow through the usual rules.",
					"沈み込んだ体を持ち上げるとき、触れている相手（上に乗っている人、後ろで膝立ちの人）も同じだけ持ち上げ、体どうしがめり込まないようにします。ベッド脇の床に立っている人は通常のルールで追従します。");
				Check("Lower taller actors onto the seat", "背の高い人を座面まで下げる", "seatdrop", &g_cfg.seatDrop);
				Help("An actor taller than the animation expects, sitting on a table or seat with the feet off the floor, floats above it by the extra height. This brings the hips down onto the surface. Actors whose feet rest on the floor are left as they are.",
					"アニメの想定より背の高い人がテーブルや座面に足を浮かせて座っていると、身長の差だけ浮きます。これを面まで下げます。足が床に着いている人はそのままです。");
				Slider("Resting: pelvis/chest above the surface", "座っている判定：面から骨盤・胸までの高さ", "rest", &g_cfg.restHeight, 0.0f, 40.0f, "%.0f");
				Slider("Body clearance", "体と面の間隔", "bodyclear", &g_cfg.bodyClearance, 0.0f, 20.0f, "%.1f");
				Help("A pelvis or chest bone closer than this to the surface under it counts as sunk in, and the actor is lifted. Larger = lifted sooner.",
					"骨盤・胸のボーンと下の面がこれより近いと、沈み込んでいるとみなして持ち上げます。大きくすると、早めに持ち上げます。");
				Slider("Knee clearance", "膝と面の間隔", "kneeclear", &g_cfg.kneeClearance, 0.0f, 20.0f, "%.1f");
				EndDisabled();
				EndDisabled();
			}

			if (SexLab::IsConnected() && Section("SexLab", "SexLab", "secsexlab", g_cfg.sexlab)) {
				BeginDisabled(!g_cfg.sexlab);
				Check("Hand tags bend arms (handjob, fingering)", "手のタグで腕を曲げる（Handjob、Fingering）", "sexlabhands", &g_cfg.sexlabHands);
				Help("Arm IK for hand tags. The hand only moves when it is already near the part in the animation.", "手のタグで腕のIKを使います。アニメで手がその部位の近くにある場合だけ動きます。");
				Slider("Contact distance", "接触とみなす距離", "contact", &g_cfg.contactDistance, 5.0f, 60.0f, "%.0f");
				Help("A guessed rule is used only when its two body parts are this close at the animation's reference height. Smaller = fewer, safer rules.",
					"推測したルールは、アニメ基準の身長で2つの部位がこの距離以内にある場合だけ使います。小さくすると、使うルールは減りますが安全になります。");
				if (PPA::Available()) {
					Check("Follow PPA's hole choice", "PPAが選んだ穴に合わせる", "ppafollow", &g_cfg.ppaFollow);
					Help("PPA (Penetration Physics) picks the hole itself. Guessed penis rules then use only that hole (the one set in PPA's menu or tags, else the one PPA reports contact with). Without this, our guess and PPA's choice can push each other back and forth: the penis between both holes, both holes' sounds at once.",
						"PPA（Penetration Physics）は挿入する穴を自分で選びます。推測したペニスのルールは、その穴だけを使います（PPAのメニューやタグで指定した穴、なければPPAが接触を報告した穴）。オフにすると、こちらの推測とPPAの選択が互いを押し合い、ペニスが両方の穴の間に来て、両方の穴の音が同時に鳴ることがあります。");
				}
				EndDisabled();
			}
			if (PPA::Loaded() && Section("PPA", "PPA", "secppa")) {
				Check("Penis anchor at the base", "ペニスの基準を根元にする", "ppabase", &g_cfg.ppaPenisBase);
				Help("PPA bends the shaft toward the hole it picked, so its bones no longer show where the animation put the penis. The base bone (GenitalsBase) still does.",
					"PPAは選んだ穴に向けて竿を曲げるので、竿のボーンはアニメ本来のペニスの位置を表さなくなります。根元のボーン（GenitalsBase）はアニメの位置のままです。");
			}

			Footer();
		}

		void RenderTestScene()
		{
			static int pick = 0;
			const auto& choices = TestScene::Choices();
			std::vector<const char*> names;
			for (const auto& c : choices) {
				names.push_back(T(c.en, c.ja));
			}
			Combo(L("Creature", "クリーチャー", "testpick").c_str(), &pick, names.data(), static_cast<int>(names.size()));
			if (Button(L("Spawn next to me", "目の前に出す", "testspawn").c_str())) {
				TestScene::Spawn(pick);
			}
			if (Bridge::IsConnected()) {
				SameLine();
				if (Button(L("Start scene", "シーン開始", "teststart").c_str())) {
					TestScene::Start(TestScene::Framework::kOStim);
				}
				SameLine();
				if (Button(L("Start on furniture", "家具でシーン開始", "teststartfurn").c_str())) {
					TestScene::StartOnFurniture();
				}
			}
			if (Bridge::IsConnected()) {
				// start straight at a given OStim scene (stages that are hard to navigate to)
				static char ostimScene[96] = "";
				static int preset = 0;
				static const char* kPresets[] = { "-", "OARE_StandingHoldingSexKiss", "OARE_SittingSexKissing", "OStim2PMissionaryKissMF", "OARE_MissionaryHugKiss",
					"OARE_PrincessCarryEmbrace", "OARE_PrincessCarryHandOnFace", "OARE_PrincessCarryKiss", "BillyySitbj-2", "BillyyKneelbj2-2",
					"OARE_CowgirlSquattingLetGo", "OStim2PStandingHoldingMF", "OStim2PStandingHoldingFromBehindMF", "OStim2PStandingHugMF", "OStim2PStandingSpankMF", "OA3PP_3PStandingRearSexF2HoldF1", "OA3PP_3PBackAndKissing", "BillyyStandface-2",
					"BillyyFinger2-1", "BillyyFinger2-3", "OStim2PStandingGropingBreastsFromBehindMF", "OARE_StandingGropingBreasts" };
				if (Combo(L("OStim scene preset (kisses, carrying, oral, holding)", "OStimシーンのプリセット（キス・抱き上げ・オーラル・抱擁）", "ostimpreset").c_str(), &preset, kPresets, static_cast<int>(std::size(kPresets))) && preset > 0) {
					strncpy_s(ostimScene, kPresets[preset], _TRUNCATE);
				}
				InputText(L("OStim scene id", "OStimのシーンID", "ostimscene").c_str(), ostimScene, sizeof(ostimScene));
				if (Button(L("Console-selected actor = 3rd actor", "コンソールで選んだ人を3人目にする", "testthird").c_str())) {
					TestScene::SetThird();
				}
				SameLine();
				if (Button(L("Clear 3rd actor", "3人目を外す", "testthirdclear").c_str())) {
					TestScene::ClearThird();
				}
				if (const auto third = TestScene::ThirdName(); !third.empty()) {
					TextDisabled("%s", std::format("{}: {}", T("3rd actor", "3人目"), third).c_str());
				}
				Help("For 3-actor scene ids: select the 3rd actor in the console and press this, then select the partner in the console (e.g. prid <formID>) before starting. The 3rd actor goes into the scene's last slot. \"Start on furniture\" takes the 3rd actor along too (a 3-actor scene on the bed).",
					"3人用のシーンID向けです。3人目をコンソールで選んでこのボタンを押し、開始する前に相手をコンソールで選び直してください（例：prid <フォームID>）。3人目はシーンの最後の位置に入ります。「家具でシーン開始」でも3人目が加わります（ベッドでの3人のシーン）。");
				// the buttons below need a scene id: greyed out (with a hint) instead of doing nothing
				BeginDisabled(!ostimScene[0]);
				if (Button(L("Start this OStim scene", "このOStimシーンで開始", "teststartid").c_str()) && ostimScene[0]) {
					TestScene::Start(TestScene::Framework::kOStim, ostimScene);
				}
				SameLine();
				if (Button(L("Warp to it (Papyrus)", "このシーンへワープ（Papyrus）", "testwarp").c_str()) && ostimScene[0]) {
					TestScene::Warp(ostimScene, false);
				}
				SameLine();
				if (Button(L("Warp and end at once", "ワープして即終了", "testwarpstop").c_str()) && ostimScene[0]) {
					TestScene::Warp(ostimScene, true);
				}
				EndDisabled();
				if (!ostimScene[0]) {
					TextDisabled("%s", T("Pick a preset or type an OStim scene id first.", "先にプリセットを選ぶか、OStimのシーンIDを入力してください。"));
				}
				Help("Starts OStim directly at this scene id (the scene file name without .json), with the same partner as \"Start scene\". The male is put in the male slot.",
					"このシーンID（.json を除いたシーンファイル名）から直接OStimを開始します。相手は「シーン開始」と同じ選び方で、男性を男性側の位置に入れます。");
				Help("Warp: changes the running player scene to this id through Papyrus OThread.WarpTo, the way other mods do. Warp and end at once: also calls OThread.Stop right after (stress test for scene changes and scene end overlapping). Wait ~15 s after \"Start this OStim scene\": until then the test keeps warping back to the start scene.",
					"ワープ：実行中のプレイヤーのシーンを、他のMODと同じくPapyrusの OThread.WarpTo でこのIDに切り替えます。ワープして即終了：直後に OThread.Stop も呼びます（シーン切り替えと終了が重なる場合の負荷テスト）。「このOStimシーンで開始」の後は15秒ほど待ってください。それまではテストが開始シーンへ戻します。");
			}
			if (FlowerGirls::Loaded()) {
				static int fgKind = 0;
				std::vector<const char*> fgNames;
				for (const auto& k : FlowerGirls::SceneKinds()) {
					fgNames.push_back(T(k.en, k.ja));
				}
				Combo(L("Flower Girls scene (test)", "Flower Girls のシーン（テスト）", "fgkind").c_str(), &fgKind, fgNames.data(), static_cast<int>(fgNames.size()));
				if (Button(L("Start Flower Girls scene", "Flower Girls シーン開始", "fgstart").c_str())) {
					TestScene::StartFlowerGirls(fgKind);
				}
				Help("Diagnostic: starts the scene through Flower Girls' own script with the player and the partner (same choice as \"Start scene\"). Flower Girls picks the roles from the sexes. Its animation events are written to the log.",
					"診断用：Flower Girls 自身のスクリプトで、プレイヤーと相手（「シーン開始」と同じ選び方）のシーンを始めます。役は性別から Flower Girls が決めます。アニメのイベントはログに書かれます。");
			}
			static std::string slAnim;  // picked SexLab animation (empty = random)
			if (SexLab::IsConnected()) {
				SameLine();
				if (Button(L("Start SexLab scene", "SexLabシーン開始", "teststartsl").c_str())) {
					TestScene::Start(TestScene::Framework::kSexLab, slAnim);
				}
			}
			SameLine();
			if (Button(L("Remove spawned", "出したものを消す", "testclean").c_str())) {
				TestScene::Cleanup();
			}
			Help("Close the menu after pressing a button; it runs when the game resumes. Partner: the actor selected in the console, else the actor under the crosshair, else the creature spawned last, else the nearest creature, else the nearest NPC. Furniture: the one under the crosshair, else the nearest within ~10 m (select the partner in the console first, then look at the furniture).",
				"ボタンを押したらメニューを閉じてください。ゲームに戻った時点で実行されます。相手は「コンソールで選んだアクター」→「照準の先のアクター」→「最後に出したクリーチャー」→「近くのクリーチャー」→「近くのNPC」の順に選びます。家具は「照準の先の家具」→「10mほど以内でいちばん近い家具」の順です（相手をコンソールで選んでから、家具を見てください）。");
			if (SexLab::IsConnected()) {
				static char filter[64] = "";
				static std::vector<SexLab::AnimInfo> anims;
				static bool requested = false;
				if (Button(L("Load SexLab animations", "SexLabのアニメ一覧を読み込む", "slanimload").c_str())) {
					TestScene::LoadSexLabAnimations();
					anims.clear();
					requested = true;
				}
				if (requested && anims.empty()) {
					anims = SexLab::Animations();  // filled by the main-thread task a frame later
				}
				SameLine();
				SetNextItemWidth(200.0f);
				InputText(L("Filter (name or tag)", "絞り込み（名前・タグ）", "slanimfilter").c_str(), filter, sizeof(filter));
				std::string f = filter;
				std::ranges::transform(f, f.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
				auto lower = [](std::string s) {
					std::ranges::transform(s, s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
					return s;
				};
				const std::string randomLabel = T("(random: SexLab picks)", "（ランダム：SexLabが選ぶ）");
				static std::string slAnimLabel;  // display name of slAnim (P+: slAnim is the scene id)
				if (BeginCombo(L("Animation", "アニメ", "slanimpick").c_str(), slAnim.empty() ? randomLabel.c_str() : slAnimLabel.c_str())) {
					if (Selectable(randomLabel.c_str(), slAnim.empty())) {
						slAnim.clear();
						slAnimLabel.clear();
					}
					int shown = 0;
					for (const auto& a : anims) {
						if (a.actors != 2 || !a.enabled) {
							continue;
						}
						if (!f.empty() && lower(a.name).find(f) == std::string::npos && lower(a.tags).find(f) == std::string::npos) {
							continue;
						}
						if (++shown > 300) {
							TextDisabled("%s", T("... (narrow the filter)", "…（絞り込んでください）"));
							break;
						}
						const auto& key = a.id.empty() ? a.name : a.id;
						const auto label = std::format("{}{}##{}", a.creature ? "[C] " : "", a.name, key);
						if (Selectable(label.c_str(), slAnim == key)) {
							slAnim = key;
							slAnimLabel = a.name;
						}
						if (IsItemHovered() && !a.tags.empty()) {
							SetTooltip("%s", a.tags.c_str());
						}
					}
					EndCombo();
				}
				Help("Press 'Load' once (if the list stays empty, close and reopen the menu). Only enabled 2-actor animations are listed; [C] = creature. The partner must fit the animation, or SexLab refuses or picks another.",
					"最初に「読み込む」を押してください（一覧が空のままなら、メニューを一度閉じて開き直してください）。有効な2人用のアニメだけを表示します。[C] はクリーチャー用です。相手がアニメに合わないと、SexLabは開始を拒否するか別のアニメを選びます。");
				if (requested) {
					TextDisabled("%s", std::format("{} {}", anims.size(), T("animations loaded", "件のアニメを読み込み済み")).c_str());
				}
			}
			if (const auto st = TestScene::Status(); !st.empty()) {
				TextDisabled("%s", st.c_str());
			}
		}

		void __stdcall RenderExtra()
		{
			SaveIfDirty(false);

			SeparatorText(T("Special cases", "例外対応"));
			PushTextWrapPos(0.0f);
			TextDisabled("%s", T("Switches for particular animations or bodies. Change them only when such a case looks wrong.",
								   "特定のアニメや体型のためのスイッチです。その場合の見た目がおかしいときだけ変えてください。"));
			PopTextWrapPos();
			Check("Respect heights set by the scene", "シーンが指定した身長差を活かす", "scenescale", &g_cfg.sceneScale);
			Help("Some OStim scenes are made for a height difference (e.g. OARE Size Difference) and say so in the scene file (\"scale\"). With this on, that difference is kept and only the rest is corrected.",
				"OStimのシーンには身長差を前提に作られ、シーンファイルにそれを書いているものがあります（\"scale\"、例：OARE Size Difference）。オンにすると、その身長差はそのまま残し、残りの差だけを補正します。");
			Check("Align carried actors in stages without contact", "接触の指定がない抱き上げステージも合わせる", "carry", &g_cfg.carryFallback);
			Help("Some carrying stages declare no contact at all (e.g. OARE Princess Carry Embrace), so a taller carried actor floats above a shorter carrier's arms. With this on, the carried actor is aligned to the carrier's arms.",
				"抱き上げのステージには接触の指定が何もないものがあります（例：OARE Princess Carry Embrace）。そのままでは、背の高い人を背の低い人が抱くと腕の上に浮きます。オンにすると、抱かれている側を抱く側の腕に合わせます。");
			Check("Align standing holds without body contact", "体の接触の指定がない立ったままの抱擁も合わせる", "hold", &g_cfg.holdFallback);
			Help("Some standing stages only declare hands on the partner (body, hips, breasts, butt, thighs, or fingering / a handjob; e.g. OStim Standing Holding / Holding From Behind), so nothing evened out the height and a taller actor stood upright over a shorter partner while the arm stretched down. With this on, their chests are kept together as in an embrace and the taller actor bends down.",
				"立ったままのステージには、相手に手を添えることしか指定がないものがあります（体・腰・胸・尻・太もも、手マンや手コキ。例：OStimのStanding Holding / Holding From Behind）。そのままでは身長差が補正されず、背の高い人が背の低い相手の上で棒立ちになり、腕だけが伸びます。オンにすると、抱擁と同じように胸の高さを合わせ、背の高い人がかがみます。");
			Check("Align actors a group scene leaves out", "グループシーンで取り残された人も合わせる", "group", &g_cfg.groupFallback);
			Help("In scenes with three or more actors, the scene file sometimes declares nothing between one actor and the others (e.g. one woman only leaning on the second), so that actor got no correction and a taller one stood upright. With this on, such an actor keeps its nearest body contact (head, chest, pelvis or hands) as in the animation and bends down too.",
				"3人以上のシーンでは、ある人と他の人の間に何も指定がないことがあります（例：1人目が2人目に寄りかかるだけ）。その人は補正されず、背が高いと棒立ちのままでした。オンにすると、アニメ上でいちばん近い体の接触（頭・胸・腰・手）を保つように合わせ、その人もかがみます。");
			BeginDisabled(!g_cfg.armIK);
			Check("Skip arms whose meshes can't follow", "皮膚が追従できない腕には使わない", "skipskin", &g_cfg.skipUnboundSkin);
			Help("Some meshes (the vanilla male body, vanilla hands, many vanilla outfits) skin the forearm and fingers in a way that can't follow arm IK: the arm stretches and tears. Arm IK is then skipped for that arm.",
				"一部のメッシュ（バニラの男性の体、バニラの手、多くのバニラの服）は、前腕や指の皮膚が腕IKについてこられず、引き伸ばされて裂けます。その腕には腕IKを使いません。");
			EndDisabled();

			if (CollapsingHeader(L("Test scene", "テスト用シーン", "test").c_str())) {
				RenderTestScene();
			}

			SeparatorText(T("Other", "その他"));
			Check("Verbose log", "詳しいログ", "verbose", &g_cfg.verbose);
			if (Button(L("Reset to defaults", "標準値に戻す", "reset").c_str())) {
				const auto keep = std::tuple{ g_cfg.pauseKey, g_cfg.pauseModifier, g_cfg.language, g_cfg.languageFile };
				g_cfg = Settings{};
				std::tie(g_cfg.pauseKey, g_cfg.pauseModifier, g_cfg.language, g_cfg.languageFile) = keep;
				Changed();
			}
			SameLine();
			if (Button(L("Reload INI", "INIを読み直す", "reload").c_str())) {
				g_cfg = Settings::Load();
				g_dirty = false;
				Aligner::Get().ApplySettings(g_cfg);
				LoadLanguageFiles();
			}
			Footer();
		}

		// key capture for the hotkey button
		bool __stdcall OnInput(RE::InputEvent* a_event)
		{
			if (!g_capturing || !a_event || a_event->GetDevice() != RE::INPUT_DEVICE::kKeyboard) {
				return false;
			}
			const auto button = a_event->AsButtonEvent();
			if (!button || !button->IsDown()) {
				return g_capturing.load();
			}
			const auto code = button->GetIDCode();
			if (code == 0x01) {  // Esc
				g_capturing = false;
				return true;
			}
			if (IsModifier(code)) {
				return true;  // wait for the main key
			}
			g_cfg.pauseKey = code;
			g_cfg.pauseModifier = HeldModifier();
			g_capturing = false;
			Changed();
			return true;
		}

		void __stdcall OnEvent(SKSEMenuFramework::Model::EventType a_type)
		{
			if (a_type == SKSEMenuFramework::Model::kCloseMenu) {
				g_capturing = false;
				SaveIfDirty(true);
			} else if (a_type == SKSEMenuFramework::Model::kOpenMenu) {
				if (!g_dirty) {
					g_cfg = Settings::Load();  // pick up manual INI edits
				}
				SyncPageNames();
			}
		}
	}

	void Register()
	{
		if (!SKSEMenuFramework::IsInstalled() || !GetMenuFrameworkModule()) {
			logger::info("SKSE Menu Framework not found; settings are INI only");
			return;
		}
		g_cfg = Settings::Load();
		LoadLanguageFiles();
		SKSEMenuFramework::SetSection(kSection);
		// registered in English (the game language may not be known yet); SyncPageNames relabels them when the menu opens
		constexpr SKSEMenuFramework::Model::RenderFunction renders[] = { RenderBasic, RenderScenes, RenderAdvanced, RenderExtra };
		for (std::size_t i = 0; i < std::size(kPages); ++i) {
			g_pageNames[i] = kPages[i].en;
			SKSEMenuFramework::AddSectionItem(g_pageNames[i], renders[i]);
		}
		SKSEMenuFramework::AddInputEvent(OnInput);
		SKSEMenuFramework::AddEvent(OnEvent, 0.0f);
		g_registered = true;
		logger::info("settings page registered with SKSE Menu Framework {:.2f}", SKSEMenuFramework::GetMenuFrameworkVersion());
	}

	bool IsCapturingKey() { return g_capturing.load(); }

	bool IsMenuOpen() { return g_registered && SKSEMenuFramework::IsAnyBlockingWindowOpened(); }
}
