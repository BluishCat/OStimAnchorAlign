#include "Anchors.h"

namespace OAA
{
	namespace
	{
		constexpr auto kJsonPath = "Data/SKSE/Plugins/OStimAnchorAlign/anchors.json";

		std::string Lower(std::string s)
		{
			std::ranges::transform(s, s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return s;
		}

		Anchors Defaults()
		{
			Anchors a;
			a.bones = {
				{ "pelvis", { "NPC Pelvis [Pelv]" } },
				{ "penis", { "NPC Genitals01 [Gen01]", "NPC Pelvis [Pelv]" } },
				{ "vagina", { "VaginaDeep1", "NPC Pelvis [Pelv]" } },
				{ "anus", { "NPC Pelvis [Pelv]" } },
				{ "head", { "NPC Head [Head]" } },
				{ "mouth", { "NPC Head MagicNode [Hmag]", "NPC Head [Head]" } },
				{ "neck", { "NPC Neck [Neck]" } },
				{ "chest", { "NPC Spine2 [Spn2]" } },
				{ "breast", { "NPC L Breast", "NPC Spine2 [Spn2]" } },
				{ "hand", { "NPC R Hand [RHnd]" } },
				{ "foot", { "NPC L Foot [Lft ]" } },
				{ "thigh", { "NPC L Thigh [LThg]" } },
			};
			auto add = [&](std::initializer_list<const char*> ids, const char* actor, const char* target, float w) {
				for (auto id : ids) {
					a.actions[id] = ActionRule{ actor, target, w };
				}
			};
			add({ "vaginalsex" }, "penis", "vagina", 1.0f);
			add({ "analsex" }, "penis", "anus", 1.0f);
			add({ "blowjob", "deepthroating", "penilelicking", "testicularlicking", "rubbingpenisagainstface" }, "mouth", "penis", 1.0f);
			add({ "vulvaleating", "vulvallicking" }, "mouth", "vagina", 1.0f);
			add({ "anallicking", "rimjob" }, "mouth", "anus", 1.0f);
			add({ "kissing", "frenchkissing" }, "mouth", "mouth", 1.0f);
			add({ "kissingcheek" }, "mouth", "head", 0.7f);
			add({ "kissingneck", "vampirebiting" }, "mouth", "neck", 0.7f);
			add({ "suckingnipple", "lickingnipple" }, "mouth", "breast", 0.7f);
			add({ "breastsmothering" }, "chest", "head", 0.6f);
			add({ "buttsmothering" }, "pelvis", "head", 0.6f);
			add({ "boobjob" }, "chest", "penis", 0.8f);
			// also a hand action (arm IK); the body rule keeps the partner's chest at the penis's height,
			// so a large height gap is not left to the arms alone (hands floating up to a tall partner)
			add({ "handjob" }, "chest", "penis", 0.6f);
			add({ "buttjob", "grindingpenis" }, "pelvis", "penis", 0.8f);
			add({ "thighjob" }, "thigh", "penis", 0.6f);
			add({ "footjob" }, "foot", "penis", 0.5f);
			add({ "tribbing" }, "pelvis", "pelvis", 1.0f);
			add({ "grindingthigh" }, "pelvis", "thigh", 0.5f);
			add({ "hug", "hugging", "cuddling", "spooning" }, "chest", "chest", 0.4f);

			const std::string pelvis = "NPC Pelvis [Pelv]";
			a.handTargets = {
				{ "breast", { { "L Breast02", "R Breast02" }, { "NPC L Breast", "NPC R Breast" }, { "NPC Spine2 [Spn2]" } } },
				{ "butt", { { "NPC L Butt", "NPC R Butt" }, { pelvis } } },
				{ "vulva", { { "Clitoral1", "VaginaB1" }, { pelvis } } },
				{ "anus", { { pelvis } } },
				{ "penis", { { "NPC Genitals03 [Gen03]", "NPC Genitals02 [Gen02]" }, { pelvis } } },
				{ "testicles", { { "NPC GenitalsScrotum [GenScrot]" }, { pelvis } } },
				{ "head", { { "NPC Head [Head]" } } },
				{ "neck", { { "NPC Neck [Neck]" } } },
				{ "hip", { { pelvis } } },
				{ "thigh", { { "NPC L FrontThigh", "NPC R FrontThigh" }, { "NPC L Thigh [LThg]", "NPC R Thigh [RThg]" } } },
				// holding a leg grips anywhere from the thigh to the ankle (missionary: the knees/shins);
				// the thigh bones alone were out of reach there, so the hand stayed in the leg
				{ "leg", { { "NPC L Thigh [LThg]", "NPC R Thigh [RThg]", "NPC L Calf [LClf]", "NPC R Calf [RClf]" } } },
				{ "hand", { { "NPC L Hand [LHnd]", "NPC R Hand [RHnd]" } } },
				{ "arm", { { "NPC L Forearm [LLar]", "NPC R Forearm [RLar]" } } },
				{ "foot", { { "NPC L Foot [Lft ]", "NPC R Foot [Rft ]" } } },
				// carry fallback (no scene action): what a carrier's hands hold
				{ "carryback", { { "NPC Spine [Spn0]", "NPC Spine1 [Spn1]", "NPC Spine2 [Spn2]", pelvis } } },
				{ "carryleg", { { "NPC L Thigh [LThg]", "NPC R Thigh [RThg]", "NPC L Calf [LClf]", "NPC R Calf [RClf]" } } },
				{ "body", { { "NPC Spine1 [Spn1]", "NPC Spine2 [Spn2]" } } },
			};
			auto hand = [&](std::initializer_list<const char*> ids, const char* target) {
				for (auto id : ids) {
					a.handActions[id] = target;
				}
			};
			hand({ "gropingbreast", "breastslapping" }, "breast");
			hand({ "gropingbutt" }, "butt");
			hand({ "gropingtesticles" }, "testicles");
			hand({ "handjob" }, "penis");
			hand({ "vaginalfingering", "vaginalfisting", "vulvalrubbing" }, "vulva");
			hand({ "analfingering", "analfisting" }, "anus");
			hand({ "pattinghead", "strokinghead", "holdinghead", "holdingchin" }, "head");
			hand({ "holdingneck" }, "neck");
			hand({ "holdinghip" }, "hip");
			hand({ "holdingthigh" }, "thigh");
			hand({ "holdingleg" }, "leg");
			hand({ "holdinghand" }, "hand");
			hand({ "holdingarm" }, "arm");
			hand({ "holdingfoot" }, "foot");
			hand({ "holdingbody" }, "body");

			// Creature skeletons (vanilla names + BakaFactory / MNC genital bones). The creature is
			// the fixed reference of its scene, so for body rules any bone near the part is enough;
			// for hand targets every candidate sits in one group and the hand picks the nearest.
			const std::vector<std::string> cPelvis{ "NPC Pelvis [Pelv]", "NPC Pelvis", "CME Pelvis [Pelv]", "Canine_Pelvis", "HorsePelvis", "Pelvis" };
			const std::vector<std::string> cHead{ "NPC Head [Head]", "NPC Head", "Canine_Head", "HorseScull", "HEAD", "Sabrecat_Head [Head]" };
			const std::vector<std::string> cJaw{ "NPC Jaw [Jaw]", "NPC Jaw1", "NPC Jaw", "NPC Head [Jaw]", "Canine_JawBone", "HorseJaw", "Jaw", "Sabrecat_Head[jaw]" };
			const std::vector<std::string> cNeck{ "NPC Neck [Neck]", "NPC Neck", "CME Neck [Neck]", "Canine_Neck2", "HorseNeck4", "Neck", "Sabrecat_Neck[Nek2]" };
			const std::vector<std::string> cChest{ "NPC Spine2 [Spn2]", "NPC Spine2", "CME Spine2 [Spn2]", "Canine_Ribcage", "HorseRibcage", "SpineUpperSpine", "Sabrecat_Spine[Spn3]" };
			const std::vector<std::string> cPenis{ "CDPenis 1", "NPC Genitals01 [Gen01]", "CME Genitals01 [Gen01]", "SkeeverD 01" };
			auto cat = [](std::initializer_list<const std::vector<std::string>*> lists) {
				std::vector<std::string> out;
				for (auto l : lists) {
					out.insert(out.end(), l->begin(), l->end());
				}
				return out;
			};
			a.creatureBones = {
				{ "pelvis", cPelvis },
				{ "vagina", cPelvis },
				{ "anus", cPelvis },
				{ "penis", cat({ &cPenis, &cPelvis }) },
				{ "head", cHead },
				{ "mouth", cat({ &cJaw, &cHead }) },
				{ "neck", cNeck },
				{ "chest", cChest },
				{ "foot", { "NPC L Foot [Lft ]", "NPC L Foot [LLft ]", "CME L Foot [Lft ]" } },
				{ "fallback", cat({ &cPelvis, &cChest }) },
			};
			a.creatureBones["fallback"].push_back("NPC Root [Root]");
			a.creatureHandTargets = {
				{ "penis", { { "CDPenis 2", "CDPenis 3", "CDPenis 4", "NPC Genitals02 [Gen02]", "NPC Genitals03 [Gen03]", "CME Genitals02 [Gen02]",
							   "CME Genitals03 [Gen03]", "SkeeverD 02", "SkeeverD 03" },
							 cPelvis } },
				{ "testicles", { { "NPC GenitalsScrotum [GenScrot]", "CME GenitalsScrotum [GenScrot]", "CDBase" }, cPelvis } },
				{ "head", { cat({ &cHead, &cJaw }) } },
				{ "neck", { cNeck } },
				{ "hip", { cPelvis } },
				{ "butt", { cPelvis } },
				{ "anus", { cPelvis } },
				{ "vulva", { cPelvis } },
				{ "body", { cat({ &cChest, &cPelvis }) } },
				{ "breast", { cChest } },
			};
			a.creatureRaces = { "werewolf", "vampirebeast" };

			a.sexlabTags = {
				{ "vaginal", { "vaginalsex" } },
				{ "anal", { "analsex" } },
				{ "doublepen", { "vaginalsex", "analsex" } },
				{ "triplepen", { "vaginalsex", "analsex", "blowjob" } },
				{ "oral", { "blowjob", "vulvaleating", "anallicking" } },
				{ "blowjob", { "blowjob" } },
				{ "deepthroat", { "deepthroating" } },
				{ "spitroast", { "blowjob", "vaginalsex", "analsex" } },
				{ "cunnilingus", { "vulvaleating" } },
				{ "facesit", { "vulvaleating", "anallicking" } },
				{ "69", { "blowjob", "vulvaleating" } },
				{ "rimjob", { "anallicking" } },
				{ "balljob", { "testicularlicking" } },
				{ "kissing", { "kissing" } },
				{ "boobjob", { "boobjob" } },
				{ "titjob", { "boobjob" } },
				{ "footjob", { "footjob" } },
				{ "thighjob", { "thighjob" } },
				{ "buttjob", { "buttjob" } },
				{ "tribbing", { "tribbing" } },
				{ "scissoring", { "tribbing" } },
				{ "lesbian", { "tribbing", "vulvaleating", "kissing" } },
				{ "hugging", { "hugging" } },
				{ "cuddling", { "hugging" } },
				{ "spooning", { "hugging" } },
				{ "handjob", { "handjob" } },
				{ "fingering", { "vaginalfingering", "analfingering" } },
				{ "fisting", { "vaginalfisting" } },
				{ "breastfeeding", { "suckingnipple" } },
			};
			// SexLab P+ position tags (SexLabThread.psc interaction types): a* = this position
			// does it, p* = it is done to this position, b* = both
			a.sexlabPositionTags = {
				{ "avaginal", "pvaginal", { "vaginalsex" } },
				{ "aanal", "panal", { "analsex" } },
				{ "aoral", "poral", { "blowjob", "vulvaleating", "anallicking" } },
				{ "adeepthroat", "pdeepthroat", { "deepthroating" } },
				{ "alickingshaft", "plickingshaft", { "penilelicking" } },
				{ "bkissing", "bkissing", { "kissing" } },
				{ "aboobjob", "pboobjob", { "boobjob" } },
				{ "afootjob", "pfootjob", { "footjob" } },
				{ "ahandjob", "phandjob", { "handjob" } },
				{ "agrinding", "pgrinding", { "tribbing", "grindingthigh" } },
				{ "pgrinding", "agrinding", { "buttjob" } },
				{ "", "pstimulation", { "vaginalfingering", "analfingering" } },
			};
			// walls and wardrobes: the actors stand on the floor next to them, nothing to rest on
			a.furniture = {
				{ "default", { true, true } },
				{ "wall", { true, false } },
				// the vanilla lean marker's collision box stands at a fixed height over its base; a lower
				// table under it (player homes) had bodies lifted out of the invisible box, floating
				{ "tableleanmarker", { true, true, true } },
			};
			return a;
		}

		void ReadBoneLists(const nlohmann::json& a_obj, std::unordered_map<std::string, std::vector<std::string>>& a_out)
		{
			for (auto& [name, list] : a_obj.items()) {
				std::vector<std::string> names;
				if (list.is_string()) {
					names.push_back(list.get<std::string>());
				} else if (list.is_array()) {
					for (auto& n : list) {
						if (n.is_string()) {
							names.push_back(n.get<std::string>());
						}
					}
				}
				if (!names.empty()) {
					a_out[Lower(name)] = std::move(names);
				}
			}
		}

		void ReadBoneGroups(const nlohmann::json& a_obj, std::unordered_map<std::string, std::vector<std::vector<std::string>>>& a_out)
		{
			for (auto& [name, groups] : a_obj.items()) {
				std::vector<std::vector<std::string>> list;
				if (groups.is_array()) {
					for (auto& g : groups) {
						std::vector<std::string> group;
						if (g.is_string()) {
							group.push_back(g.get<std::string>());
						} else if (g.is_array()) {
							for (auto& n : g) {
								if (n.is_string()) {
									group.push_back(n.get<std::string>());
								}
							}
						}
						if (!group.empty()) {
							list.push_back(std::move(group));
						}
					}
				}
				if (!list.empty()) {
					a_out[Lower(name)] = std::move(list);
				}
			}
		}
	}

	Anchors Anchors::Load()
	{
		Anchors a = Defaults();

		std::ifstream in(kJsonPath);
		if (!in) {
			logger::info("anchors.json not found, using built-in defaults ({} actions, {} hand actions, {} SexLab tags)", a.actions.size(), a.handActions.size(), a.sexlabTags.size());
			return a;
		}

		try {
			const auto j = nlohmann::json::parse(in, nullptr, true, true);  // allow comments

			if (j.value("replaceDefaults", false)) {
				a.actions.clear();
				a.handActions.clear();
				a.sexlabTags.clear();
				a.sexlabPositionTags.clear();
			}

			if (auto it = j.find("handTargets"); it != j.end() && it->is_object()) {
				ReadBoneGroups(*it, a.handTargets);
			}
			if (auto it = j.find("creatureHandTargets"); it != j.end() && it->is_object()) {
				ReadBoneGroups(*it, a.creatureHandTargets);
			}
			if (auto it = j.find("creatureBones"); it != j.end() && it->is_object()) {
				ReadBoneLists(*it, a.creatureBones);
			}
			if (auto it = j.find("creatureRaces"); it != j.end() && it->is_array()) {
				a.creatureRaces.clear();
				for (auto& r : *it) {
					if (r.is_string() && !r.get<std::string>().empty()) {
						a.creatureRaces.push_back(Lower(r.get<std::string>()));
					}
				}
			}

			if (auto it = j.find("handActions"); it != j.end() && it->is_object()) {
				for (auto& [id, target] : it->items()) {
					const auto key = Lower(id);
					if (target.is_string() && !target.get<std::string>().empty()) {
						a.handActions[key] = Lower(target.get<std::string>());
					} else {
						a.handActions.erase(key);
					}
				}
			}

			if (auto it = j.find("bones"); it != j.end() && it->is_object()) {
				ReadBoneLists(*it, a.bones);
			}

			if (auto it = j.find("sexlabTags"); it != j.end() && it->is_object()) {
				for (auto& [tag, list] : it->items()) {
					const auto key = Lower(tag);
					std::vector<std::string> ids;
					if (list.is_string()) {
						ids.push_back(Lower(list.get<std::string>()));
					} else if (list.is_array()) {
						for (auto& id : list) {
							if (id.is_string() && !id.get<std::string>().empty()) {
								ids.push_back(Lower(id.get<std::string>()));
							}
						}
					}
					if (ids.empty()) {
						a.sexlabTags.erase(key);  // "tag": null / [] disables a default tag
					} else {
						a.sexlabTags[key] = std::move(ids);
					}
				}
			}

			if (auto it = j.find("flowerGirlsGroups"); it != j.end() && it->is_object()) {
				for (auto& [group, list] : it->items()) {
					std::vector<std::string> tags;
					if (list.is_string()) {
						tags.push_back(Lower(list.get<std::string>()));
					} else if (list.is_array()) {
						for (auto& t : list) {
							if (t.is_string() && !t.get<std::string>().empty()) {
								tags.push_back(Lower(t.get<std::string>()));
							}
						}
					}
					a.flowerGirlsGroups[Lower(group)] = std::move(tags);  // [] = nothing to align
				}
			}

			if (auto it = j.find("sexlabPositionTags"); it != j.end() && it->is_array()) {
				a.sexlabPositionTags.clear();  // the list replaces the built-in one
				for (auto& r : *it) {
					if (!r.is_object()) {
						continue;
					}
					Anchors::PositionTagRule rule;
					rule.actorTag = Lower(r.value("actor", ""s));
					rule.targetTag = Lower(r.value("target", ""s));
					if (auto ids = r.find("actions"); ids != r.end()) {
						if (ids->is_string()) {
							rule.actions.push_back(Lower(ids->get<std::string>()));
						} else if (ids->is_array()) {
							for (auto& id : *ids) {
								if (id.is_string() && !id.get<std::string>().empty()) {
									rule.actions.push_back(Lower(id.get<std::string>()));
								}
							}
						}
					}
					if ((!rule.actorTag.empty() || !rule.targetTag.empty()) && !rule.actions.empty()) {
						a.sexlabPositionTags.push_back(std::move(rule));
					}
				}
			}

			if (auto it = j.find("furniture"); it != j.end() && it->is_object()) {
				for (auto& [id, p] : it->items()) {
					const auto key = Lower(id);
					if (p.is_null()) {
						a.furniture.erase(key);
						continue;
					}
					if (p.is_boolean()) {
						a.furniture[key] = { p.get<bool>(), p.get<bool>() };
						continue;
					}
					if (!p.is_object()) {
						continue;
					}
					auto& f = a.furniture[key];
					f.enabled = p.value("enabled", f.enabled);
					f.probe = p.value("probe", f.probe);
					f.invisible = p.value("invisible", f.invisible);
				}
			}

			if (auto it = j.find("actions"); it != j.end() && it->is_object()) {
				for (auto& [id, rule] : it->items()) {
					const auto key = Lower(id);
					if (rule.is_null() || (rule.is_boolean() && !rule.get<bool>())) {
						a.actions.erase(key);  // "id": null / false disables a default rule
						continue;
					}
					if (!rule.is_object()) {
						continue;
					}
					ActionRule r;
					r.actorAnchor = Lower(rule.value("actor", ""s));
					r.targetAnchor = Lower(rule.value("target", ""s));
					r.weight = rule.value("weight", 1.0f);
					if (r.actorAnchor.empty() || r.targetAnchor.empty() || r.weight <= 0.0f) {
						a.actions.erase(key);
						continue;
					}
					a.actions[key] = std::move(r);
				}
			}
		} catch (const std::exception& e) {
			logger::error("anchors.json parse error: {} (using built-in defaults)", e.what());
			return Defaults();
		}

		// drop rules that reference unknown anchors
		std::erase_if(a.actions, [&](const auto& kv) {
			const bool ok = a.bones.contains(kv.second.actorAnchor) && a.bones.contains(kv.second.targetAnchor);
			if (!ok) {
				logger::warn("action '{}' references an unknown anchor, ignored", kv.first);
			}
			return !ok;
		});

		std::erase_if(a.handActions, [&](const auto& kv) {
			const bool ok = a.handTargets.contains(kv.second);
			if (!ok) {
				logger::warn("hand action '{}' references an unknown hand target, ignored", kv.first);
			}
			return !ok;
		});

		for (auto& [tag, ids] : a.sexlabTags) {
			std::erase_if(ids, [&](const std::string& id) {
				const bool ok = a.actions.contains(id) || a.handActions.contains(id);
				if (!ok) {
					logger::warn("SexLab tag '{}' maps to unknown action '{}', ignored", tag, id);
				}
				return !ok;
			});
		}
		std::erase_if(a.sexlabTags, [](const auto& kv) { return kv.second.empty(); });

		for (auto& rule : a.sexlabPositionTags) {
			std::erase_if(rule.actions, [&](const std::string& id) {
				const bool ok = a.actions.contains(id) || a.handActions.contains(id);
				if (!ok) {
					logger::warn("SexLab position tag '{}' -> '{}' maps to unknown action '{}', ignored", rule.actorTag, rule.targetTag, id);
				}
				return !ok;
			});
		}
		std::erase_if(a.sexlabPositionTags, [](const auto& r) { return r.actions.empty(); });

		logger::info("anchors.json loaded: {} anchors, {} actions, {} hand targets, {} hand actions, {} creature anchors, {} creature hand targets, {} SexLab tags, {} SexLab position tag rules, {} furniture types",
			a.bones.size(), a.actions.size(), a.handTargets.size(), a.handActions.size(), a.creatureBones.size(), a.creatureHandTargets.size(), a.sexlabTags.size(),
			a.sexlabPositionTags.size(), a.furniture.size());
		return a;
	}

	Anchors::FurniturePolicy Anchors::FurnitureFor(const std::vector<std::string>& a_typeChain, std::string* a_matched) const
	{
		for (const auto& id : a_typeChain) {
			if (auto it = furniture.find(id); it != furniture.end()) {
				if (a_matched) {
					*a_matched = id;
				}
				return it->second;
			}
		}
		if (auto it = furniture.find("default"); it != furniture.end()) {
			if (a_matched) {
				*a_matched = "default";
			}
			return it->second;
		}
		if (a_matched) {
			*a_matched = "(built-in)";
		}
		return {};
	}
}
