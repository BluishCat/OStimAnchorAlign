#include "Overrides.h"

namespace OAA::Overrides
{
	namespace
	{
		constexpr auto kPath = "Data/SKSE/Plugins/OStimAnchorAlign/overrides.json";

		std::mutex g_lock;
		bool g_loaded = false;
		std::unordered_map<std::string, Entry> g_entries;

		void LoadLocked()
		{
			if (g_loaded) {
				return;
			}
			g_loaded = true;
			std::ifstream in{ kPath, std::ios::binary };
			if (!in) {
				return;
			}
			const auto j = nlohmann::json::parse(in, nullptr, false, true);
			if (j.is_discarded() || !j.is_object() || !j.contains("scenes") || !j["scenes"].is_object()) {
				logger::warn("overrides.json: not valid JSON or no \"scenes\" object; ignored");
				return;
			}
			for (const auto& [key, v] : j["scenes"].items()) {
				if (!v.is_object()) {
					continue;
				}
				Entry e;
				e.off = v.value("off", false);
				if (v.contains("roles") && v["roles"].is_array()) {
					for (const auto& r : v["roles"]) {
						const int x = r.is_number_integer() ? r.get<int>() : 0;
						e.roles.push_back(static_cast<int8_t>(x == kStay || x == kTake ? x : kAuto));
					}
				}
				if (v.contains("noArmIK") && v["noArmIK"].is_array()) {
					for (const auto& x : v["noArmIK"]) {
						const bool on = x.is_boolean() ? x.get<bool>() : x.is_number_integer() && x.get<int>() != 0;
						e.noArms.push_back(static_cast<int8_t>(on ? 1 : 0));
					}
				}
				if (!e.Empty()) {
					g_entries.emplace(key, std::move(e));
				}
			}
			logger::info("overrides.json: {} remembered scene override(s)", g_entries.size());
		}

		void SaveLocked()
		{
			nlohmann::json scenes = nlohmann::json::object();
			for (const auto& [key, e] : g_entries) {
				nlohmann::json v;
				v["off"] = e.off;
				v["roles"] = e.roles;
				if (std::ranges::any_of(e.noArms, [](int8_t x) { return x != 0; })) {
					v["noArmIK"] = e.noArms;
				}
				scenes[key] = std::move(v);
			}
			nlohmann::json j;
			j["comment"] =
				"Written by the in-game menu (Running scenes). roles per position: 0 = auto, 1 = stays in place, 2 = takes the whole correction. noArmIK per position: 1 = arm IK off for that actor. off = no correction in this scene.";
			j["scenes"] = std::move(scenes);
			std::error_code ec;
			std::filesystem::create_directories(std::filesystem::path{ kPath }.parent_path(), ec);
			std::ofstream out{ kPath, std::ios::binary | std::ios::trunc };
			if (!out) {
				logger::warn("overrides.json: can't write {}", kPath);
				return;
			}
			out << j.dump(2);
		}
	}

	std::string KeyFor(int32_t a_threadID, const std::string& a_nodeID)
	{
		if (a_threadID >= 1000) {
			// SexLab: "<animation> / <stage>"; the override is for the whole animation
			const auto cut = a_nodeID.rfind(" / ");
			return "sexlab:" + (cut == std::string::npos ? a_nodeID : a_nodeID.substr(0, cut));
		}
		return "ostim:" + a_nodeID;
	}

	std::string HeightsOf(const std::vector<float>& a_heights)
	{
		std::string s;
		for (const auto h : a_heights) {
			s += std::format("{}{}", s.empty() ? "" : ",", std::lround(h * 100.0f));
		}
		return s;
	}

	std::string WithHeights(const std::string& a_key, const std::string& a_heights)
	{
		return a_key + "@" + a_heights;
	}

	std::optional<Entry> Find(const std::string& a_key)
	{
		std::scoped_lock lock(g_lock);
		LoadLocked();
		if (const auto it = g_entries.find(a_key); it != g_entries.end()) {
			return it->second;
		}
		return std::nullopt;
	}

	void Store(const std::string& a_key, const Entry& a_entry)
	{
		std::scoped_lock lock(g_lock);
		LoadLocked();
		if (a_entry.Empty()) {
			if (g_entries.erase(a_key) == 0) {
				return;
			}
			logger::info("overrides.json: '{}' forgotten", a_key);
		} else {
			g_entries[a_key] = a_entry;
			logger::info("overrides.json: '{}' remembered: {}", a_key, Describe(a_entry));
		}
		SaveLocked();
	}

	std::string Describe(const Entry& a_entry)
	{
		if (a_entry.off) {
			return "no correction";
		}
		std::string s;
		for (size_t i = 0; i < a_entry.roles.size(); ++i) {
			const auto r = a_entry.roles[i];
			s += std::format("{}{}={}", s.empty() ? "" : " ", i, r == kStay ? "stays" : r == kTake ? "takes all" : "auto");
		}
		for (size_t i = 0; i < a_entry.noArms.size(); ++i) {
			if (a_entry.noArms[i]) {
				s += std::format("{}{}=arm IK off", s.empty() ? "" : " ", i);
			}
		}
		return s.empty() ? "auto" : s;
	}
}
