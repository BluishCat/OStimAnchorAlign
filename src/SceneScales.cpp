#include "SceneScales.h"

#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>
#include <unordered_map>

namespace OAA::SceneScales
{
	namespace
	{
		namespace fs = std::filesystem;

		// OStim's own scene folder; its scene id is the file name without ".json", lower case
		constexpr auto kSceneDir = "Data/SKSE/Plugins/OStim/scenes";

		std::mutex g_lock;
		std::condition_variable g_ready;
		bool g_started = false;
		bool g_indexed = false;
		std::unordered_map<std::string, fs::path> g_files;               // scene id -> file
		struct SceneInfo
		{
			std::vector<float> scales;                 // empty = all 1.0
			std::vector<std::array<float, 4>> offsets;  // per actor x, y, z, r; empty = file not found
		};
		std::unordered_map<std::string, SceneInfo> g_scenes;  // scene id -> parsed (cache)

		std::string Lower(std::string a_s)
		{
			std::ranges::transform(a_s, a_s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return a_s;
		}

		void Index()
		{
			const auto start = std::chrono::steady_clock::now();
			std::unordered_map<std::string, fs::path> files;
			std::error_code ec;
			if (fs::exists(kSceneDir, ec)) {
				for (auto it = fs::recursive_directory_iterator(kSceneDir, fs::directory_options::skip_permission_denied, ec);
					 !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
					const auto& p = it->path();
					if (it->is_regular_file(ec) && Lower(p.extension().string()) == ".json") {
						files.emplace(Lower(p.stem().string()), p);
					}
				}
			}
			const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
			logger::info("OStim scene files indexed: {} scenes in {} ms (per-actor scene scale is read from them)", files.size(), ms);
			{
				std::scoped_lock l(g_lock);
				g_files = std::move(files);
				g_indexed = true;
			}
			g_ready.notify_all();
		}

		float Num(const nlohmann::json& a_obj, const char* a_key)
		{
			if (const auto it = a_obj.find(a_key); it != a_obj.end() && it->is_number()) {
				const float v = it->get<float>();
				return std::isfinite(v) && std::fabs(v) < 10000.0f ? v : 0.0f;
			}
			return 0.0f;
		}

		SceneInfo Parse(const fs::path& a_file, const std::string& a_id)
		{
			SceneInfo info;
			auto& out = info.scales;
			try {
				std::ifstream in(a_file, std::ios::binary);
				const auto j = nlohmann::json::parse(in, nullptr, false, true);
				if (j.is_discarded() || !j.is_object()) {
					return info;
				}
				const auto actors = j.find("actors");
				if (actors == j.end() || !actors->is_array()) {
					return info;
				}
				bool any = false;
				for (const auto& a : *actors) {
					float s = 1.0f;
					std::array<float, 4> off{};
					if (a.is_object()) {
						if (const auto it = a.find("scale"); it != a.end() && it->is_number()) {
							s = it->get<float>();
						}
						// where OStim places this actor relative to the scene center (before the
						// user's alignment): Thread::alignActor adds the alignment offset on top
						if (const auto it = a.find("offset"); it != a.end() && it->is_object()) {
							off = { Num(*it, "x"), Num(*it, "y"), Num(*it, "z"), Num(*it, "r") };
						}
					}
					info.offsets.push_back(off);
					if (!std::isfinite(s) || s < 0.2f || s > 5.0f) {
						s = 1.0f;  // nonsense values: ignore
					}
					any = any || std::fabs(s - 1.0f) > 0.001f;
					out.push_back(s);
				}
				if (!any) {
					out.clear();
				}
			} catch (const std::exception& e) {
				logger::warn("scene '{}': can't read its scale ({})", a_id, e.what());
				info = {};
			}
			return info;
		}

		SceneInfo Lookup(const std::string& a_sceneID)
		{
			if (a_sceneID.empty()) {
				return {};
			}
			const auto id = Lower(a_sceneID);
			fs::path file;
			{
				std::unique_lock l(g_lock);
				if (!g_started) {
					return {};
				}
				// the index takes a moment at startup; a scene can't start before it in practice
				g_ready.wait_for(l, std::chrono::seconds(5), [] { return g_indexed; });
				if (const auto it = g_scenes.find(id); it != g_scenes.end()) {
					return it->second;
				}
				if (const auto it = g_files.find(id); it != g_files.end()) {
					file = it->second;
				}
			}
			auto info = file.empty() ? SceneInfo{} : Parse(file, id);
			std::scoped_lock l(g_lock);
			g_scenes[id] = info;
			return info;
		}
	}

	void StartIndex()
	{
		{
			std::scoped_lock l(g_lock);
			if (g_started) {
				return;
			}
			g_started = true;
		}
		std::thread(Index).detach();
	}

	std::vector<float> Get(const std::string& a_sceneID)
	{
		return Lookup(a_sceneID).scales;
	}

	std::vector<std::array<float, 4>> GetLayout(const std::string& a_sceneID)
	{
		return Lookup(a_sceneID).offsets;
	}
}
