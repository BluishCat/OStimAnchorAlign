#include "DevCommands.h"

#include "Settings.h"
#include "TestScene.h"

namespace OAA::DevCommands
{
	namespace
	{
		std::string Trim(std::string s)
		{
			const auto b = s.find_first_not_of(" \t\r\n");
			if (b == std::string::npos) {
				return {};
			}
			const auto e = s.find_last_not_of(" \t\r\n");
			return s.substr(b, e - b + 1);
		}

		// a console line, run as if typed with a_target selected (nullptr = no selection)
		void RunConsole(const std::string& a_line, RE::TESObjectREFR* a_target)
		{
			const auto factory = RE::IFormFactory::GetConcreteFormFactoryByType<RE::Script>();
			const auto script = factory ? factory->Create() : nullptr;
			if (!script) {
				logger::warn("dev command: no script form for '{}'", a_line);
				return;
			}
			script->SetCommand(a_line);
			script->CompileAndRun(a_target);
			delete script;
		}

		void Run(const std::string& a_line)
		{
			std::istringstream in(a_line);
			std::string cmd;
			in >> cmd;
			std::string rest;
			std::getline(in, rest);
			rest = Trim(rest);
			logger::info("dev command: {}", a_line);
			if (cmd == "console") {
				RunConsole(rest, TestScene::Pick());
			} else if (cmd == "spawn") {
				// spawn <base form id hex> [scale]
				std::istringstream a(rest);
				std::string id;
				float scale = 0.0f;
				a >> id >> scale;
				TestScene::SpawnNpc(static_cast<RE::FormID>(std::stoul(id, nullptr, 16)), scale);
			} else if (cmd == "pick") {
				// pick <ref id hex> | pick none
				if (rest == "none") {
					TestScene::SetPick(nullptr);
				} else {
					const auto ref = RE::TESForm::LookupByID<RE::TESObjectREFR>(static_cast<RE::FormID>(std::stoul(rest, nullptr, 16)));
					TestScene::SetPick(ref ? ref->As<RE::Actor>() : nullptr);
				}
			} else if (cmd == "third") {
				TestScene::SetThird();
			} else if (cmd == "start") {
				TestScene::Start(TestScene::Framework::kOStim, rest);
			} else if (cmd == "furniture") {
				// furniture [type filter, e.g. bed]: "Start on furniture" (nearest of that type)
				TestScene::StartOnFurniture(rest);
			} else if (cmd == "warp") {
				TestScene::Warp(rest, false);
			} else if (cmd == "stop") {
				TestScene::StopPlayerScene();
			} else if (cmd == "clean") {
				TestScene::Cleanup();
			} else {
				logger::warn("dev command: unknown '{}'", cmd);
			}
		}
	}

	void Update()
	{
		static auto next = std::chrono::steady_clock::now();
		const auto now = std::chrono::steady_clock::now();
		if (now < next) {
			return;
		}
		next = now + 1s;
		if (!Settings::Load().commandFile) {
			return;
		}
		auto dir = SKSE::log::log_directory();
		if (!dir) {
			return;
		}
		const auto path = *dir / "OStimAnchorAlign_cmd.txt";
		std::error_code ec;
		if (!std::filesystem::exists(path, ec)) {
			return;
		}
		std::vector<std::string> lines;
		{
			std::ifstream f(path);
			for (std::string line; std::getline(f, line);) {
				if (line = Trim(line); !line.empty() && line[0] != '#') {
					lines.push_back(line);
				}
			}
		}
		std::filesystem::remove(path, ec);
		for (const auto& line : lines) {
			try {
				Run(line);
			} catch (const std::exception& e) {
				logger::warn("dev command '{}' failed: {}", line, e.what());
			}
		}
	}
}
