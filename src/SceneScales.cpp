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
		std::unordered_map<std::string, std::vector<float>> g_scales;  // scene id -> scales (cache)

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

		std::vector<float> Parse(const fs::path& a_file, const std::string& a_id)
		{
			std::vector<float> out;
			try {
				std::ifstream in(a_file, std::ios::binary);
				const auto j = nlohmann::json::parse(in, nullptr, false, true);
				if (j.is_discarded() || !j.is_object()) {
					return out;
				}
				const auto actors = j.find("actors");
				if (actors == j.end() || !actors->is_array()) {
					return out;
				}
				bool any = false;
				for (const auto& a : *actors) {
					float s = 1.0f;
					if (a.is_object()) {
						if (const auto it = a.find("scale"); it != a.end() && it->is_number()) {
							s = it->get<float>();
						}
					}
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
				out.clear();
			}
			return out;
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
			if (const auto it = g_scales.find(id); it != g_scales.end()) {
				return it->second;
			}
			if (const auto it = g_files.find(id); it != g_files.end()) {
				file = it->second;
			}
		}
		auto scales = file.empty() ? std::vector<float>{} : Parse(file, id);
		std::scoped_lock l(g_lock);
		g_scales[id] = scales;
		return scales;
	}
}
