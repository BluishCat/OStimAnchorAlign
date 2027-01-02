#include "Aligner.h"
#include "Environment.h"
#include "FlowerGirlsBridge.h"

#include "LegIK.h"
#include "NSTBridge.h"
#include "OStimBridge.h"
#include "Overrides.h"
#include "PPABridge.h"
#include "SceneScales.h"
#include "Skeleton.h"

namespace OAA
{
	namespace
	{
		const RE::BSFixedString kNpcRootNode{ "NPC Root [Root]" };
		// frames in a row with the NPC node changed under our offset before we leave it to the other mod
		constexpr int kForeignFramesToSwitch = 5;
		// tiptoe: ankle -> ball of the foot never steeper than this (a flat standing foot is about
		// -40 on XPMSE skeletons; -75 = high on the toes)
		constexpr float kTipMinPitch = -80.0f * 0.0174533f;
		constexpr float kTipLegReach = 0.998f;
		// [LegIK] fKneelSink: thighs at most this far back from upright, upper body leaning at most this far
		constexpr float kKneelSinkThigh = 55.0f * 0.0174533f;
		constexpr float kKneelSinkLean = 35.0f * 0.0174533f;
		const RE::BSFixedString kSpine0Node{ "NPC Spine [Spn0]" };  // knees straighten up to this share of the full leg length
		constexpr float kTipFootLift = 1.5f;    // the foot that can't pitch as far may leave the floor this much (x scale)

		// probed bones: the rig's support bones (feet 0-1, calves 2-3), then pelvis (4) and chest (5)
		constexpr size_t kProbePelvis = 4, kProbeChest = 5;

		// Some meshes (the vanilla male body's forearms, vanilla hands' fingers, many vanilla outfits)
		// skin part of the arm through bone slots that aren't skeleton nodes: the renderer reads a
		// transform we can't move, so bending the arm stretches and tears that skin. Returns the name of
		// the first worn mesh with such a slot near this arm (forearm or hand), or empty if the arm is safe.
		std::string SkinBlocksArm(RE::NiAVObject* a_root, RE::NiAVObject* a_forearm, RE::NiAVObject* a_hand)
		{
			if (!a_root || !a_forearm || !a_hand || REL::Module::IsVR()) {
				return {};  // NiSkinData layout differs on VR; not checked there
			}
			const float radius = 9.0f * std::max(a_hand->world.scale, 0.1f);
			std::string found;
			std::function<void(RE::NiAVObject*)> walk = [&](RE::NiAVObject* o) {
				if (!o || !found.empty()) {
					return;
				}
				if (auto g = o->AsGeometry(); g && g->GetAppCulled() == false) {
					auto* sk = g->GetGeometryRuntimeData().skinInstance.get();
					if (sk && sk->skinData && sk->bones && sk->boneWorldTransforms) {
						// NiSkinData::bones (+0x58 on flat runtimes)
						const auto nb = *reinterpret_cast<const std::uint32_t*>(reinterpret_cast<std::uintptr_t>(sk->skinData.get()) + 0x58);
						for (std::uint32_t bi = 0; nb <= 512 && bi < nb; ++bi) {
							const auto* wt = sk->boneWorldTransforms[bi];
							if (sk->bones[bi] || !wt) {
								continue;
							}
							if ((wt->translate - a_forearm->world.translate).Length() < radius || (wt->translate - a_hand->world.translate).Length() < radius) {
								found = g->name.c_str() ? g->name.c_str() : "?";
								return;
							}
						}
					}
				}
				if (auto nd = o->AsNode()) {
					for (auto& ch : nd->GetChildren()) {
						walk(ch.get());
					}
				}
			};
			walk(a_root);
			return found;
		}

		bool PPALoaded()
		{
			static const bool loaded = [] {
				const bool l = GetModuleHandleW(L"AccuratePenetration.dll") != nullptr;
				if (l) {
					logger::info("PPA (AccuratePenetration.dll) is loaded");
				}
				return l;
			}();
			return loaded;
		}

		bool IsBodyLayer(RE::COL_LAYER a_layer)
		{
			using L = RE::COL_LAYER;
			return a_layer == L::kBiped || a_layer == L::kCharController || a_layer == L::kDeadBip || a_layer == L::kBipedNoCC;
		}

		// loose objects (plates, cups, weapons, debris) are nothing to sit, lie or kneel on
		bool IsLooseLayer(RE::COL_LAYER a_layer)
		{
			using L = RE::COL_LAYER;
			return a_layer == L::kClutter || a_layer == L::kWeapon || a_layer == L::kDebrisSmall || a_layer == L::kDebrisLarge ||
			       a_layer == L::kTransparentSmall || a_layer == L::kTransparentSmallAnim || a_layer == L::kTrigger;
		}

		struct RayHit
		{
			float z = std::numeric_limits<float>::quiet_NaN();
			const RE::hkpCollidable* collidable = nullptr;
			RE::TESObjectREFR* ref = nullptr;
			bool ignored = false;  // an actor or a loose object
		};

		// first collision on the vertical segment a_from.z -> a_toZ (either direction)
		RayHit CastZ(RE::bhkWorld* a_world, const RE::NiPoint3& a_from, float a_toZ)
		{
			constexpr float kHavok = 0.0142875f;  // game units -> havok units
			RayHit hit;
			RE::bhkPickData pick{};
			pick.rayInput.from = RE::hkVector4(a_from * kHavok);
			pick.rayInput.to = RE::hkVector4(RE::NiPoint3{ a_from.x, a_from.y, a_toZ } * kHavok);
			pick.rayInput.filterInfo.SetCollisionLayer(RE::COL_LAYER::kLOS);
			{
				RE::BSReadLockGuard guard(a_world->worldLock);
				a_world->PickObject(pick);
			}
			if (!pick.rayOutput.HasHit() || pick.rayOutput.hitFraction >= 1.0f) {
				return hit;
			}
			hit.z = a_from.z + (a_toZ - a_from.z) * pick.rayOutput.hitFraction;
			hit.collidable = pick.rayOutput.rootCollidable;
			hit.ref = RE::TESHavokUtilities::FindCollidableRef(*hit.collidable);
			const auto layer = hit.collidable->GetCollisionLayer();
			hit.ignored = IsBodyLayer(layer) || IsLooseLayer(layer) || (hit.ref && hit.ref->Is(RE::FormType::ActorCharacter));
			return hit;
		}

		// World z of the surface the bone at a_boneZ rests on (or sank into): the first collision
		// straight below a_from (which starts a_up above the bone) that is not an actor or a loose
		// object and not an overhang (a table top, beam or shelf the bone is under). NaN = nothing.
		// first surface going down from a_top to a_bottom (actors and other ignored layers skipped).
		// The caller keeps the window tight (from just above where the floor can be): a sunk foot is
		// below the surface, so a probe that starts at the foot, or a wide window, finds the wrong
		// surface (a log above the ground, a mesh under it).
		float ProbeFloor(RE::bhkWorld* a_world, float a_x, float a_y, float a_top, float a_bottom)
		{
			RE::NiPoint3 from{ a_x, a_y, a_top };
			for (int tries = 0; tries < 6 && from.z > a_bottom; ++tries) {
				const auto hit = CastZ(a_world, from, a_bottom);
				if (std::isnan(hit.z)) {
					break;
				}
				if (!hit.ignored) {
					return hit.z;
				}
				from.z = hit.z - 2.0f;
			}
			return std::numeric_limits<float>::quiet_NaN();
		}

		float ProbeDown(RE::bhkWorld* a_world, const RE::NiPoint3& a_from, float a_boneZ, float a_maxRise, float a_depth, std::string* a_what, float a_sinkTol,
			const RE::TESObjectREFR* a_skip = nullptr, float a_refZ = std::numeric_limits<float>::quiet_NaN())
		{
			const float endZ = a_from.z - a_depth;
			RE::NiPoint3 from = a_from;
			for (int tries = 0; tries < 6 && from.z > endZ; ++tries) {
				const auto hit = CastZ(a_world, from, endZ);
				if (std::isnan(hit.z)) {
					return hit.z;
				}
				if (hit.ignored || (a_skip && hit.ref == a_skip)) {
					from.z = hit.z - 2.0f;  // look further down
					continue;
				}
				// a hit above the bone is either the surface the bone sank into, or something the
				// bone is under. Under it = there is an underside between the bone and the top:
				// cast up from the bone (a ray starting inside a solid doesn't report it, and a
				// mesh's top face is at the hit itself)
				if (hit.z > a_boneZ + a_maxRise && !(a_refZ >= hit.z)) {
					// too far above to have sunk into it; the bone may be inside its collision
					// (a ray starting in a solid doesn't report it), so continue just above the bone
					from.z = std::min(hit.z - 0.5f, a_boneZ + 1.0f);
					continue;
				}
				// (a top up to a_sinkTol above the bone is one it sank into: a mattress's collision can
				// have inner faces that an upward cast from a sunk foot or pelvis reports as an underside,
				// which sent the probe on to the floor under the bed)
				// (nor is a top the bone is above at the animation's reference height: a short actor sitting on
				// a thin table top sank through it, the up-cast found its underside and the seat was missed)
				if (hit.z > a_boneZ + a_sinkTol && !(a_refZ >= hit.z)) {
					const auto up = CastZ(a_world, { from.x, from.y, a_boneZ }, hit.z + 0.5f);
					if (!std::isnan(up.z) && !up.ignored && up.z < hit.z - 0.5f) {
						from.z = std::min(up.z, a_boneZ + 1.0f) - 0.5f;  // continue below the underside
						continue;
					}
				}
				if (a_what) {
					if (hit.ref) {
						const auto base = hit.ref->GetBaseObject();
						*a_what = std::format("{:08X}{}{}", hit.ref->GetFormID(), base && base->Is(RE::FormType::Furniture) ? " furniture" : "",
							hit.ref->GetDisplayFullName() && *hit.ref->GetDisplayFullName() ? std::format(" '{}'", hit.ref->GetDisplayFullName()) : ""s);
					} else {
						*a_what = std::format("layer {}", static_cast<int>(hit.collidable->GetCollisionLayer()));
					}
				}
				return hit.z;
			}
			return std::numeric_limits<float>::quiet_NaN();
		}

		// heel height of a shoe mesh, read the same way OStim / the heel frameworks do
		float MeshHeel(RE::NiAVObject* a_obj)
		{
			if (!a_obj) {
				return 0.0f;
			}
			if (auto hh = a_obj->GetExtraData<RE::NiFloatExtraData>("HH_OFFSET")) {
				return hh->value;
			}
			if (auto sdta = a_obj->GetExtraData<RE::NiStringExtraData>("SDTA"); sdta && sdta->value) {
				const auto j = nlohmann::json::parse(sdta->value, nullptr, false);
				if (j.is_array()) {
					for (const auto& e : j) {
						if (e.is_object() && e.value("name", "") == "NPC" && e.contains("pos") && e["pos"].is_array() && e["pos"].size() >= 3) {
							return e["pos"][2].get<float>();
						}
					}
				}
			}
			return 0.0f;
		}

		float ShoeHeel(RE::Actor* a_actor)
		{
			auto& biped = a_actor->GetBiped(false);
			if (!biped) {
				return 0.0f;
			}
			for (auto& data : biped->objects) {
				if (!data.partClone || !data.item || data.item->GetFormType() != RE::FormType::Armor || !data.addon ||
					!data.addon->HasPartOf(RE::BIPED_MODEL::BipedObjectSlot::kFeet)) {
					continue;
				}
				auto obj = data.partClone.get();
				if (float h = MeshHeel(obj); h != 0.0f) {
					return h;
				}
				if (auto node = obj->AsNode()) {
					for (auto& child : node->GetChildren()) {
						if (float h = MeshHeel(child.get()); h != 0.0f) {
							return h;
						}
					}
				}
			}
			return 0.0f;
		}

		bool Near(const RE::NiPoint3& a, const RE::NiPoint3& b, float eps = 0.001f)
		{
			return std::fabs(a.x - b.x) <= eps && std::fabs(a.y - b.y) <= eps && std::fabs(a.z - b.z) <= eps;
		}

		std::string Fmt(const RE::NiPoint3& p)
		{
			return std::format("({:.2f}, {:.2f}, {:.2f})", p.x, p.y, p.z);
		}

		// diagnostic (actors sinking into outdoor terrain): where the skeleton's top nodes sit
		// relative to the actor's position and 3D root (dz = world z - 3D root z)
		std::string SkeletonDiag(RE::Actor* a_ref, RE::NiAVObject* a_root)
		{
			if (!a_ref || !a_root) {
				return "(no 3D)"s;
			}
			const auto& r = a_root->world.translate;
			std::string s = std::format("ref=({:.1f}, {:.1f}, {:.1f}) 3D root={}", a_ref->GetPositionX(), a_ref->GetPositionY(), a_ref->GetPositionZ(), Fmt(r));
			static const std::array<std::pair<RE::BSFixedString, const char*>, 4> kNodes{ std::pair{ RE::BSFixedString{ "NPC" }, "NPC" },
				std::pair{ RE::BSFixedString{ "NPC Root [Root]" }, "Root" }, std::pair{ RE::BSFixedString{ "NPC COM [COM ]" }, "COM" },
				std::pair{ RE::BSFixedString{ "NPC Pelvis [Pelv]" }, "Pelvis" } };
			for (const auto& [name, label] : kNodes) {
				if (const auto n = a_root->GetObjectByName(name)) {
					s += std::format(" {}: local={} dz={:.1f}", label, Fmt(n->local.translate), n->world.translate.z - r.z);
				} else {
					s += std::format(" {}: missing", label);
				}
			}
			return s;
		}

		// SexLab position genders: which body parts a position has (-1 = unknown, anything goes)
		bool HasPenis(int32_t a_gender) { return a_gender < 0 || a_gender == 0 || a_gender == 2; }
		bool HasVagina(int32_t a_gender) { return a_gender < 0 || a_gender == 1 || a_gender == 3; }
		bool Fits(const std::string& a_part, int32_t a_gender)
		{
			if (a_part == "penis" || a_part == "testicles") {
				return HasPenis(a_gender);
			}
			if (a_part == "vagina" || a_part == "vulva") {
				return HasVagina(a_gender);
			}
			return true;
		}

		// SexLab only tags whole animations, without roles: turn every tag into candidate actions
		// for every pair of positions whose genders fit. Body rules of one tag and pair form a
		// group, of which only the nearest rule at reference height is used.
		void ExpandTags(const SceneSnapshot& a_snap, const Anchors& a_anchors, bool a_hands, std::vector<SceneSnapshot::RawAction>& a_out, std::string& a_log)
		{
			const auto n = static_cast<int32_t>(a_snap.actors.size());
			auto gender = [&](int32_t i) { return i < static_cast<int32_t>(a_snap.genders.size()) ? a_snap.genders[i] : -1; };
			std::set<std::tuple<int32_t, int32_t, std::string>> seen;
			int32_t group = 0;
			for (const auto& tag : a_snap.tags) {
				const auto it = a_anchors.sexlabTags.find(tag);
				if (it == a_anchors.sexlabTags.end()) {
					continue;
				}
				a_log += " " + tag;
				for (int32_t i = 0; i < n; ++i) {
					for (int32_t j = i + 1; j < n; ++j) {
						const int32_t gid = group++;
						for (const auto& id : it->second) {
							for (const auto [a, b] : { std::pair{ i, j }, std::pair{ j, i } }) {
								if (const auto r = a_anchors.actions.find(id); r != a_anchors.actions.end()) {
									const bool symmetric = r->second.actorAnchor == r->second.targetAnchor;
									if ((!symmetric || a == i) && Fits(r->second.actorAnchor, gender(a)) && Fits(r->second.targetAnchor, gender(b)) &&
										seen.emplace(a, b, id).second) {
										a_out.push_back({ id, a, b, gid, true, false });
									}
								}
								// an action can be both (handjob: body rule + arm IK); the hand entry is kept apart
								if (const auto h = a_anchors.handActions.find(id); a_hands && h != a_anchors.handActions.end()) {
									if (Fits(h->second, gender(b)) && seen.emplace(a, b, id + "#hand").second) {
										a_out.push_back({ id, a, b, -1, false, true });
									}
								}
							}
						}
					}
				}
			}
		}

		// SexLab P+: position tags say who does what. Each rule and actor position forms one
		// candidate group over every fitting partner and action (only the nearest is used).
		void ExpandPositionTags(const SceneSnapshot& a_snap, const Anchors& a_anchors, bool a_hands, std::vector<SceneSnapshot::RawAction>& a_out,
			std::string& a_log)
		{
			const auto n = static_cast<int32_t>(a_snap.actors.size());
			auto gender = [&](int32_t i) { return i < static_cast<int32_t>(a_snap.genders.size()) ? a_snap.genders[i] : -1; };
			auto has = [&](int32_t i, const std::string& tag) {
				if (tag.empty()) {
					return true;
				}
				if (i >= static_cast<int32_t>(a_snap.positionTags.size())) {
					return false;
				}
				const auto& t = a_snap.positionTags[i];
				return std::ranges::find(t, tag) != t.end();
			};
			std::set<std::tuple<int32_t, int32_t, std::string>> seen;
			int32_t group = 10000;  // apart from ExpandTags' groups
			for (const auto& rule : a_anchors.sexlabPositionTags) {
				const bool symmetric = rule.actorTag == rule.targetTag;
				// the side that carries a tag anchors the group (pStimulation: the target)
				const bool byTarget = rule.actorTag.empty();
				for (int32_t k = 0; k < n; ++k) {
					if (!has(k, byTarget ? rule.targetTag : rule.actorTag)) {
						continue;
					}
					const int32_t gid = group++;
					bool any = false;
					for (int32_t o = 0; o < n; ++o) {
						if (o == k || (symmetric && o < k) || !has(o, byTarget ? rule.actorTag : rule.targetTag)) {
							continue;
						}
						const int32_t a = byTarget ? o : k;
						const int32_t b = byTarget ? k : o;
						for (const auto& id : rule.actions) {
							if (const auto r = a_anchors.actions.find(id); r != a_anchors.actions.end()) {
								if (Fits(r->second.actorAnchor, gender(a)) && Fits(r->second.targetAnchor, gender(b)) && seen.emplace(a, b, id).second) {
									a_out.push_back({ id, a, b, gid, true, false });
									any = true;
								}
							}
							if (const auto h = a_anchors.handActions.find(id); a_hands && h != a_anchors.handActions.end()) {
								if (Fits(h->second, gender(b)) && seen.emplace(a, b, id + "#hand").second) {
									a_out.push_back({ id, a, b, -1, false, true });
									any = true;
								}
							}
						}
					}
					if (any) {
						a_log += std::format(" {}{}", k, byTarget ? rule.targetTag : rule.actorTag);
					}
				}
			}
		}

		template <class T>
		bool SameActors(const std::vector<RE::ActorHandle>& a_handles, const std::vector<T>& a_states)
		{
			if (a_handles.size() != a_states.size()) {
				return false;
			}
			for (size_t i = 0; i < a_handles.size(); ++i) {
				if (!(a_handles[i] == a_states[i].handle)) {
					return false;
				}
			}
			return true;
		}

		// manual override remembered in overrides.json: the entry for this animation at the cast's
		// heights first, then the one for the animation; called when either key changes
		template <class State>
		void ApplyRememberedOverride(State& a_state)
		{
			if (a_state.overrideKey.empty()) {
				return;
			}
			std::string used;
			int8_t mode = 0;
			std::optional<Overrides::Entry> e;
			if (!a_state.heightKey.empty()) {
				used = Overrides::WithHeights(a_state.overrideKey, a_state.heightKey);
				e = Overrides::Find(used);
				mode = 2;
			}
			if (!e) {
				used = a_state.overrideKey;
				e = Overrides::Find(used);
				mode = 1;
			}
			const bool wasRemembered = a_state.remembered != 0;
			if (e) {
				const bool changed = a_state.off != e->off || a_state.roles != e->roles || a_state.poses != e->poses || a_state.noLegs != e->noLegs;
				const bool armsChanged = a_state.noArms != e->noArms || a_state.noNeck != e->noNeck;
				if (!changed && !armsChanged && a_state.remembered == mode) {
					return;
				}
				a_state.off = e->off;
				a_state.roles = e->roles;
				a_state.noArms = e->noArms;
				a_state.poses = e->poses;
				a_state.noLegs = e->noLegs;
				a_state.noNeck = e->noNeck;
				a_state.remembered = mode;
				if (changed) {
					a_state.RestartSampling();
				}
				logger::info("thread {} '{}': remembered override for '{}': {}", a_state.threadID, a_state.nodeID, used, Overrides::Describe(*e));
			} else if (wasRemembered) {
				a_state.off = false;
				a_state.roles.clear();
				a_state.noArms.clear();
				a_state.poses.clear();
				a_state.noLegs.clear();
				a_state.noNeck.clear();
				a_state.remembered = 0;
				a_state.RestartSampling();
				logger::info("thread {} '{}': override remembered for the previous animation or heights no longer applies", a_state.threadID, a_state.nodeID);
			}
		}
	}

	void Aligner::OnNodeChanged(SceneSnapshot a_snapshot)
	{
		const auto settings = Settings::Load();
		_vrMovePlayer = settings.vrMovePlayer;
		_vrReapply = REL::Module::IsVR() && settings.LegIKOn() ? settings.vrLegIKReapply : 0;
		Environment::LogSettingsIfChanged(settings);
		s_penisBase.store(settings.ppaPenisBase, std::memory_order_relaxed);

		std::scoped_lock lock(_lock);

		if (!_anchorsLoaded || !_threads.contains(a_snapshot.threadID)) {
			// re-read anchors.json whenever a new scene starts, so edits apply without a restart
			_anchors = Anchors::Load();
			_anchorsLoaded = true;
		}

		// tag-guessed scenes: SexLab, or Flower Girls with its own switch and tag table override
		const bool tagScene = FlowerGirls::IsThread(a_snapshot.threadID) ? settings.flowerGirls : settings.sexlab;
		if (!a_snapshot.flowerGirlsGroup.empty()) {
			if (const auto it = _anchors.flowerGirlsGroups.find(a_snapshot.flowerGirlsGroup); it != _anchors.flowerGirlsGroups.end()) {
				a_snapshot.tags = it->second;
				a_snapshot.sceneTags = it->second;
				logger::info("thread {} '{}': tags from anchors.json flowerGirlsGroups", a_snapshot.threadID, a_snapshot.nodeID);
			}
		}

		auto& state = _threads[a_snapshot.threadID];
		state.threadID = a_snapshot.threadID;
		state.nodeID = a_snapshot.nodeID;
		state.settings = settings;

		if (!SameActors(a_snapshot.actors, state.actors)) {
			for (auto& old : state.actors) {
				_pendingRestore.push_back(std::move(old));
			}
			state.actors.clear();
			state.heightKey.clear();  // measured again on the next update (then the override is looked up again)
			for (auto h : a_snapshot.actors) {
				ActorState s;
				s.handle = h;
				state.actors.push_back(std::move(s));
			}
		}

		// manual override (menu "Running scenes"): remembered per animation (or per animation and
		// height combination) in overrides.json; one set only for this scene lasts until the thread ends
		if (const auto key = Overrides::KeyFor(a_snapshot.threadID, a_snapshot.nodeID); key != state.overrideKey) {
			state.overrideKey = key;
			ApplyRememberedOverride(state);
		}

		{
			const bool useScale = settings.sceneScale && !a_snapshot.sceneScales.empty();
			for (size_t i = 0; i < state.actors.size(); ++i) {
				state.actors[i].sceneScale = useScale && i < a_snapshot.sceneScales.size() ? a_snapshot.sceneScales[i] : 1.0f;
			}
			state.layoutKnown = !a_snapshot.sceneLayout.empty();
			for (size_t i = 0; i < state.actors.size(); ++i) {
				state.actors[i].layout = i < a_snapshot.sceneLayout.size() ? a_snapshot.sceneLayout[i] : std::array<float, 4>{};
			}
			if (useScale && settings.verbose) {
				std::string list;
				for (const auto s : a_snapshot.sceneScales) {
					list += std::format(" {:.3f}", s);
				}
				logger::info("thread {} '{}': scene scales{} used as reference heights", a_snapshot.threadID, a_snapshot.nodeID, list);
			}

			// SexLab animations made for a height difference (Petite packs) carry no heights, only a tag:
			// keep the actors' own heights as the reference, so the height difference is not corrected
			std::string skip;
			if (tagScene) {
				for (const auto& want : settings.skipHeightTags) {
					if (std::ranges::find(a_snapshot.sceneTags, want) != a_snapshot.sceneTags.end()) {
						skip = want;
						break;
					}
				}
			}
			if (skip != state.heightSkipTag) {
				if (!skip.empty()) {
					logger::info("thread {} '{}': tag '{}' ([SexLab] sSkipHeightTags) - animated for these heights, no height alignment", a_snapshot.threadID,
						a_snapshot.nodeID, skip);
				} else {
					logger::info("thread {} '{}': no skip tag, height alignment on", a_snapshot.threadID, a_snapshot.nodeID);
				}
				state.heightSkipTag = skip;
			}
		}

		auto actions = a_snapshot.actions;
		if ((!a_snapshot.tags.empty() || !a_snapshot.positionTags.empty()) && tagScene) {
			std::string used;
			bool byPosition = false;
			if (!a_snapshot.positionTags.empty()) {
				ExpandPositionTags(a_snapshot, _anchors, settings.sexlabHands, actions, used);
				byPosition = !actions.empty();
			}
			if (!byPosition) {
				used.clear();
				ExpandTags(a_snapshot, _anchors, settings.sexlabHands, actions, used);
			}
			std::string genders;
			for (auto g : a_snapshot.genders) {
				genders += std::format("{}", g == 0 ? "M" : g == 1 ? "F" : g == 2 ? "Cm" : g == 3 ? "Cf" : "?");
			}
			logger::info("thread {} '{}': genders {}, {} tags used:{} -> {} candidate actions", a_snapshot.threadID, a_snapshot.nodeID, genders,
				byPosition ? "position" : "animation", used.empty() ? " (none)"s : used, actions.size());
		}

		if (state.furnitureTypes != a_snapshot.furnitureTypes) {
			state.furnitureTypes = a_snapshot.furnitureTypes;
			state.furniturePolicy = _anchors.FurnitureFor(state.furnitureTypes, &state.furnitureMatched);
			if (!state.furnitureTypes.empty()) {
				std::string chain;
				for (const auto& t : state.furnitureTypes) {
					chain += (chain.empty() ? "" : " < ") + t;
				}
				auto fref = a_snapshot.furniture.get();
				logger::info("thread {} furniture: {} ({:08X}), anchors.json entry '{}': enabled={} probe={}{}{}", a_snapshot.threadID, chain,
					fref ? fref->GetFormID() : 0, state.furnitureMatched, state.furniturePolicy.enabled, state.furniturePolicy.probe,
					state.furniturePolicy.invisible ? " invisible (probes look through it)" : "",
					settings.furniture ? "" : " [furniture scenes off in INI]");
			}
		}
		state.furniture = a_snapshot.furniture;

		state.constraints.clear();
		state.picked.clear();
		state.pickNotes.clear();
		state.pickedLast.clear();
		state.candidateReason.clear();
		state.beyondReach.clear();
		state.carryLogged = -1;
		state.holdLogged = -1;
		state.groupLinks.clear();
		state.groupLogged.clear();
		const auto count = static_cast<int32_t>(state.actors.size());
		std::string summary;
		for (const auto& act : actions) {
			if (!act.body) {
				continue;
			}
			const auto it = _anchors.actions.find(act.id);
			if (it == _anchors.actions.end()) {
				continue;
			}
			if (act.actor < 0 || act.target < 0 || act.actor >= count || act.target >= count || act.actor == act.target) {
				continue;
			}
			Constraint c;
			c.a = act.actor;
			c.b = act.target;
			c.anchorA = it->second.actorAnchor;
			c.anchorB = it->second.targetAnchor;
			c.weight = it->second.weight;
			c.action = act.id;
			c.group = act.group;
			summary += act.group >= 0 ? std::format(" {}[{}:{}->{}:{} w{:.1f} g{}]", c.action, c.a, c.anchorA, c.b, c.anchorB, c.weight, c.group) :
			                            std::format(" {}[{}:{}->{}:{} w{:.1f}]", c.action, c.a, c.anchorA, c.b, c.anchorB, c.weight);
			state.constraints.push_back(std::move(c));
		}

		state.handRules.clear();
		std::string handSummary;
		for (const auto& act : actions) {
			if (!act.hand) {
				continue;
			}
			const auto it = _anchors.handActions.find(act.id);
			if (it == _anchors.handActions.end()) {
				continue;
			}
			if (act.actor < 0 || act.target < 0 || act.actor >= count || act.target >= count || act.actor == act.target) {
				continue;
			}
			state.handRules.push_back({ act.actor, act.target, it->second, act.id });
			handSummary += std::format(" {}[{}:hand->{}:{}]", act.id, act.actor, act.target, it->second);
		}
		if (!handSummary.empty()) {
			logger::info("thread {} node '{}' hand rules:{}", state.threadID, state.nodeID, handSummary);
		}

		state.lastOk = -1;
		state.failReason = "not updated yet";
		state.timer = 0.0f;
		state.samples = 0;
		state.sampleLogged = false;
		state.vrPlacementLogged = false;
		state.remeasured = 0;
		state.resampled = 0;
		state.apart = false;
		state.memo = nullptr;
		if (state.settings.mode == Mode::kStage) {
			if (auto it = state.stageMemo.find(state.nodeID); it != state.stageMemo.end() && it->second.ids.size() == state.actors.size()) {
				bool same = true;
				for (size_t i = 0; i < state.actors.size(); ++i) {
					same &= state.actors[i].formID == it->second.ids[i];
				}
				if (same) {
					state.memo = &it->second;
					logger::info("thread {} node '{}': seen before in this scene, starting from its last offsets while it is measured again", state.threadID, state.nodeID);
				}
			}
		}
		// Keep the owned VRIK placement during stage sampling; target smoothing blends to the new correction.
		for (auto& a : state.actors) {
			a.sampleSum = {};
			a.groundedLatch = false;
			a.kneelingLatch = false;
			a.lyingLatch = false;
			a.kneelSinkOn = false;
			a.latchWrongFor = 0.0f;
			a.seated = false;
			a.sampleCls = 0;
			a.sampleLift = 0.0f;
		}

		Overrides::Entry ov{ state.off, state.roles, state.noArms, state.poses, state.noLegs, state.noNeck };
		logger::info("thread {} -> node '{}' ({} actors, {} actions, {} rules){}{}{}", state.threadID, state.nodeID, count,
			actions.size(), state.constraints.size(), summary, settings.enabled ? "" : " [disabled in INI]",
			ov.Empty() ? ""s : " [manual override: " + Overrides::Describe(ov) + "]");
	}

	std::vector<Aligner::SceneView> Aligner::RunningScenes()
	{
		std::scoped_lock lock(_lock);
		std::vector<SceneView> out;
		for (const auto& [id, t] : _threads) {
			SceneView v;
			v.threadID = id;
			v.nodeID = t.nodeID;
			v.key = t.overrideKey;
			v.heights = t.heightKey;
			v.off = t.off;
			v.remembered = t.remembered;
			for (size_t k = 0; k < t.constraints.size(); ++k) {
				const auto& c = t.constraints[k];
				const bool used = c.group < 0 || (k < t.pickedLast.size() && t.pickedLast[k]);  // fixed rules, or the candidate picked
				if (used) {
					v.rules += std::format("{}{} ({}:{} -> {}:{})", v.rules.empty() ? "" : ", ", c.action, c.a, c.anchorA, c.b, c.anchorB);
				}
			}
			for (size_t i = 0; i < t.actors.size(); ++i) {
				const auto& a = t.actors[i];
				SceneView::Actor x;
				x.name = a.name.empty() ? std::format("{:08X}", a.formID) : a.name;
				x.height = a.height;
				x.creature = a.creature;
				x.fixedCreature = a.FixedCreature();
				x.player = a.isPlayer;
				x.pose = a.FixedCreature() ? "creature" : a.lying ? "lying" : a.kneeling ? "kneeling" : a.grounded ? "standing" : "lifted";
				x.offset = a.currentWorld;
				x.role = t.Role(i);
				x.noArms = t.NoArms(i);
				x.poseOverride = t.Pose(i);
				x.noLegs = t.NoLegs(i);
				x.noNeck = t.NoNeck(i);
				v.actors.push_back(std::move(x));
			}
			out.push_back(std::move(v));
		}
		std::ranges::sort(out, {}, &SceneView::threadID);
		return out;
	}

	void Aligner::SetOverride(int32_t a_threadID, bool a_off, const std::vector<int8_t>& a_roles, const std::vector<int8_t>& a_noArms, const std::vector<int8_t>& a_poses, const std::vector<int8_t>& a_noLegs, const std::vector<int8_t>& a_noNeck, int8_t a_remember)
	{
		std::string key, heightsKey;
		int8_t before = 0;
		Overrides::Entry e{ a_off, a_roles, a_noArms, a_poses, a_noLegs, a_noNeck };
		{
			std::scoped_lock lock(_lock);
			const auto it = _threads.find(a_threadID);
			if (it == _threads.end()) {
				return;
			}
			auto& t = it->second;
			const bool changed = t.off != a_off || t.roles != a_roles || t.poses != a_poses || t.noLegs != a_noLegs;
			const bool armsChanged = t.noArms != a_noArms || t.noNeck != a_noNeck;
			t.off = a_off;
			t.roles = a_roles;
			t.poses = a_poses;  // read by the pose classification; the restart below re-latches the classes
			t.noArms = a_noArms;  // read every frame by the arm IK: no re-measuring needed
			t.noNeck = a_noNeck;  // same for the neck IK
			t.noLegs = a_noLegs;  // changes how the actor may move up/down: re-measured like roles
			key = t.overrideKey;
			heightsKey = t.heightKey.empty() || key.empty() ? ""s : Overrides::WithHeights(key, t.heightKey);
			if (a_remember == 2 && heightsKey.empty()) {
				a_remember = 0;  // heights not measured yet
			}
			before = t.remembered;
			// the tick stays even while everything is auto: the next change is then stored right away
			t.remembered = a_remember;
			if (changed) {
				t.RestartSampling();  // stage mode: average the stage again with the new roles
			}
			if (changed || armsChanged) {
				logger::info("thread {} '{}': manual override: {}", a_threadID, t.nodeID, Overrides::Describe(e));
			}
		}
		if (key.empty()) {
			return;
		}
		// the entry the scene uses now gets the change; switching between "animation" and "these
		// heights" moves it, and unticking forgets it (the animation-wide entry stays the fallback
		// for other heights when "these heights" is unticked)
		if (a_remember == 1) {
			Overrides::Store(key, e);
			if (before == 2 && !heightsKey.empty()) {
				Overrides::Store(heightsKey, {});
			}
		} else if (a_remember == 2) {
			Overrides::Store(heightsKey, e);
		} else if (before == 1) {
			Overrides::Store(key, {});
		} else if (before == 2 && !heightsKey.empty()) {
			Overrides::Store(heightsKey, {});
		}
	}

	void Aligner::ApplySettings(const Settings& a_settings)
	{
		std::scoped_lock lock(_lock);
		_vrMovePlayer = a_settings.vrMovePlayer;
		_vrReapply = REL::Module::IsVR() && a_settings.LegIKOn() ? a_settings.vrLegIKReapply : 0;
		const bool baseChanged = s_penisBase.exchange(a_settings.ppaPenisBase, std::memory_order_relaxed) != a_settings.ppaPenisBase;
		for (auto& [id, t] : _threads) {
			t.settings = a_settings;
			if (baseChanged) {
				for (auto& a : t.actors) {
					a.boneCache.erase("penis");  // look the penis anchor up again
				}
			}
		}
	}

	void Aligner::QueueNodeChanged(SceneSnapshot a_snapshot, bool a_resolveSceneFiles)
	{
		QueuedEvent e;
		e.resolveSceneFiles = a_resolveSceneFiles;
		e.threadID = a_snapshot.threadID;
		e.snapshot = std::move(a_snapshot);
		std::scoped_lock lock(_eventLock);
		_events.push_back(std::move(e));
	}

	void Aligner::QueueThreadStop(int32_t a_threadID)
	{
		QueuedEvent e;
		e.stop = true;
		e.threadID = a_threadID;
		std::scoped_lock lock(_eventLock);
		_events.push_back(std::move(e));
	}

	// main thread: form ids recorded by a worker-thread listener -> handles
	void Aligner::ResolveRefs(SceneSnapshot& a_snapshot)
	{
		if (!a_snapshot.actorIDs.empty()) {
			a_snapshot.actors.clear();
			for (const auto id : a_snapshot.actorIDs) {
				auto actor = id ? RE::TESForm::LookupByID<RE::Actor>(id) : nullptr;
				a_snapshot.actors.push_back(actor && !actor->IsDeleted() ? actor->GetHandle() : RE::ActorHandle{});
			}
			a_snapshot.actorIDs.clear();
		}
		if (a_snapshot.furnitureID) {
			auto ref = RE::TESForm::LookupByID<RE::TESObjectREFR>(a_snapshot.furnitureID);
			a_snapshot.furniture = ref && !ref->IsDeleted() ? ref->GetHandle() : RE::ObjectRefHandle{};
			a_snapshot.furnitureID = 0;
		}
	}

	void Aligner::DrainEvents()
	{
		std::vector<QueuedEvent> events;
		{
			std::scoped_lock lock(_eventLock);
			events.swap(_events);
		}
		// in arrival order, so a stop queued after a node change still wins
		for (auto& e : events) {
			if (e.stop) {
				OnThreadStop(e.threadID);
				continue;
			}
			ResolveRefs(e.snapshot);
			if (e.resolveSceneFiles && !e.snapshot.nodeID.empty()) {
				e.snapshot.sceneScales = SceneScales::Get(e.snapshot.nodeID);
				e.snapshot.sceneLayout = SceneScales::GetLayout(e.snapshot.nodeID);
			}
			OnNodeChanged(std::move(e.snapshot));
		}
	}

	void Aligner::OnThreadStop(int32_t a_threadID)
	{
		std::scoped_lock lock(_lock);
		if (auto it = _threads.find(a_threadID); it != _threads.end()) {
			for (auto& a : it->second.actors) {
				if (it->second.settings.verbose) {
					_postStop.push_back({ a.handle, a.formID, a_threadID, 1.0f, 0 });
				}
				_pendingRestore.push_back(std::move(a));
			}
			_threads.erase(it);
			logger::info("thread {} stopped, offsets queued for removal", a_threadID);
		}
	}

	void Aligner::RestoreAll()
	{
		std::scoped_lock lock(_lock);
		for (auto& [id, t] : _threads) {
			for (auto& a : t.actors) {
				Restore(a);
			}
		}
		_threads.clear();
		for (auto& a : _pendingRestore) {
			Restore(a);
		}
		_pendingRestore.clear();
	}

	void Aligner::ReleaseArm(ArmState& a_arm)
	{
		if (a_arm.written && a_arm.upper && a_arm.lower && a_arm.end) {
			auto same = [](const RE::NiMatrix3& x, const RE::NiMatrix3& y) {
				for (int r = 0; r < 3; ++r) {
					for (int c = 0; c < 3; ++c) {
						if (std::fabs(x.entry[r][c] - y.entry[r][c]) > 1e-5f) {
							return false;
						}
					}
				}
				return true;
			};
			// only undo if the animation hasn't re-posed the arm since (paused animation)
			if (same(a_arm.upper->local.rotate, a_arm.wroteU) && same(a_arm.lower->local.rotate, a_arm.wroteL) &&
				same(a_arm.end->local.rotate, a_arm.wroteE)) {
				a_arm.upper->local.rotate = a_arm.origU;
				a_arm.lower->local.rotate = a_arm.origL;
				a_arm.end->local.rotate = a_arm.origE;
				RE::NiUpdateData ud{};
				a_arm.upper->Update(ud);
			}
		}
		a_arm.written = false;
	}

	void Aligner::ReleaseSpine(SpineState& a_spine)
	{
		if (a_spine.written) {
			bool same = true;
			for (size_t b = 0; b < 2 && same; ++b) {
				if (!a_spine.bones[b]) {
					continue;
				}
				const auto& m = a_spine.bones[b]->local.rotate;
				for (int r = 0; r < 3 && same; ++r) {
					for (int c = 0; c < 3; ++c) {
						if (std::fabs(m.entry[r][c] - a_spine.wrote[b].entry[r][c]) > 1e-5f) {
							same = false;
							break;
						}
					}
				}
			}
			if (same) {
				for (size_t b = 0; b < 2; ++b) {
					if (a_spine.bones[b]) {
						a_spine.bones[b]->local.rotate = a_spine.orig[b];
					}
				}
				if (a_spine.bones[0]) {
					RE::NiUpdateData ud{};
					a_spine.bones[0]->Update(ud);
				}
			}
		}
		a_spine.written = false;
		a_spine.angle = 0.0f;
	}

	void Aligner::ReleaseNeck(NeckState& a_neck)
	{
		if (a_neck.written) {
			bool same = true;
			for (size_t b = 0; b < 2 && same; ++b) {
				if (!a_neck.bones[b]) {
					continue;
				}
				const auto& m = a_neck.bones[b]->local.rotate;
				for (int r = 0; r < 3 && same; ++r) {
					for (int c = 0; c < 3; ++c) {
						if (std::fabs(m.entry[r][c] - a_neck.wrote[b].entry[r][c]) > 1e-5f) {
							same = false;
							break;
						}
					}
				}
			}
			// only undo if the animation hasn't re-posed the neck since (paused animation)
			if (same) {
				for (size_t b = 0; b < 2; ++b) {
					if (a_neck.bones[b]) {
						a_neck.bones[b]->local.rotate = a_neck.orig[b];
					}
				}
				if (a_neck.bones[0]) {
					RE::NiUpdateData ud{};
					a_neck.bones[0]->Update(ud);
				}
			}
		}
		a_neck.written = false;
		a_neck.angle = 0.0f;
	}

	void Aligner::ReleaseLean(LeanState& a_lean)
	{
		if (a_lean.written && a_lean.bone) {
			const auto& m = a_lean.bone->local.rotate;
			bool same = true;
			for (int r = 0; r < 3 && same; ++r) {
				for (int c = 0; c < 3; ++c) {
					if (std::fabs(m.entry[r][c] - a_lean.wrote.entry[r][c]) > 1e-5f) {
						same = false;
						break;
					}
				}
			}
			// only undo if the animation hasn't re-posed the spine since (paused animation)
			if (same) {
				a_lean.bone->local.rotate = a_lean.orig;
				RE::NiUpdateData ud{};
				a_lean.bone->Update(ud);
			}
		}
		a_lean.written = false;
		a_lean.angle = 0.0f;
	}

	void Aligner::UpdateNecks(ThreadState& a_state, float a_delta)
	{

		const auto& cfg = a_state.settings;
		const bool active = cfg.enabled && cfg.neckIK && !IsPaused() && !a_state.off;
		const size_t n = a_state.actors.size();

		// 1. undo last frame's edit where the animation didn't overwrite it, and remember the pose
		for (auto& a : a_state.actors) {
			if (a.FixedCreature() || !a.root) {
				continue;
			}
			auto& nk = a.neck;
			if (!nk.resolved) {
				nk.resolved = true;
				auto neck = a.root->GetObjectByName(a.Bones().neck);
				auto head = a.root->GetObjectByName(a.Bones().head);
				if (neck && head && neck->parent && head->parent && LegIK::IsAncestorOf(neck, head)) {
					nk.bones[0].reset(neck);
					nk.bones[1].reset(head);
					// the mouth anchor must turn with the head, or turning it can't move the mouth
					if (auto m = FindBone(a, "mouth"s, _anchors); m && (m == head || LegIK::IsAncestorOf(head, m))) {
						nk.mouth.reset(m);
					}
				}
			}
			ReleaseNeck(nk);
			for (size_t b = 0; b < 2; ++b) {
				if (nk.bones[b]) {
					nk.orig[b] = nk.bones[b]->local.rotate;
				}
			}
			auto& ln = a.lean;
			if (!ln.resolved) {
				ln.resolved = true;
				if (!a.rig) {
					if (auto s = a.root->GetObjectByName(kSpine0Node); s && s->parent && nk.bones[0] && LegIK::IsAncestorOf(s, nk.bones[0].get())) {
						ln.bone.reset(s);
					}
				}
			}
			ReleaseLean(ln);
			ln.mouthMove = {};
			if (ln.bone) {
				ln.orig = ln.bone->local.rotate;
			}
		}

		// [LegIK] fKneelSink: a kneeler whose hips sat back toward the heels leans forward at the lower
		// spine by as much, so the head goes back over the partner. Done before the mouth goals below:
		// they start from the leaned head, and the lean is taken out of their reference gap.
		if (cfg.enabled && !IsPaused() && !a_state.off) {
			for (auto& a : a_state.actors) {
				auto& ln = a.lean;
				if (!ln.bone || !a.neck.mouth || a.leanBackWorld.SqrLength() < 0.09f) {
					continue;
				}
				const auto m0 = a.neck.mouth->world.translate;
				if (!LegIK::Finite(m0) || !LegIK::Finite(a.leanBackWorld)) {
					continue;
				}
				// target on the mouth's own circle around Spine0, 'back' further forward: aiming at
				// m0 + back fell short (a torso already leaning toward the partner: about half of it,
				// faces ~9 apart in OA3PP 3P Back And Kissing)
				const auto P = ln.bone->world.translate;
				const auto v = m0 - P;
				const float back = a.leanBackWorld.Length();
				const RE::NiPoint3 u = a.leanBackWorld * (-1.0f / back);
				const float fw = v.x * u.x + v.y * u.y + v.z * u.z;
				const RE::NiPoint3 up{ 0.0f, 0.0f, 1.0f };
				const auto upPart = up - u * u.z;  // up, made perpendicular to u
				const float upLen = upPart.Length();
				RE::NiPoint3 target = m0 - a.leanBackWorld;
				if (upLen > 0.5f) {
					const auto w = upPart / upLen;
					const float zc = v.x * w.x + v.y * w.y + v.z * w.z;
					const auto lat = v - u * fw - w * zc;
					const float rho = std::sqrt(fw * fw + zc * zc);
					if (rho > 1.0f && zc > 0.0f) {
						const float t0 = std::atan2(fw, zc);
						const float t1 = std::min({ std::asin(std::clamp((fw + back) / rho, -1.0f, 1.0f)), t0 + kKneelSinkLean, 1.5f });
						if (t1 > t0) {
							target = P + lat + u * (rho * std::sin(t1)) + w * (rho * std::cos(t1));
						}
					}
				}
				ln.angle = LegIK::SwingToward(ln.bone.get(), m0, target, 1.0f, kKneelSinkLean);
				ln.wrote = ln.bone->local.rotate;
				ln.written = true;
				ln.mouthMove = a.neck.mouth->world.translate - m0;
			}
		}

		// world position the bone would have if its actor had reference height (and no offset of ours)
		auto ref = [](const ActorState& s, const RE::NiPoint3& p) {
			const auto rootP = s.base;
			return rootP + (p - s.offsetWorld - rootP - s.heelWorld) / s.RefRatio();
		};
		// An actor classed as lying (which also covers sitting
		// on the floor and riding) is skipped only when the body is horizontal (head not much higher
		// than the pelvis) AND the face doesn't point down: lying on the back or the side, the head
		// rests on the floor/pillow and must not be lifted off it. Horizontal with the face down and
		// the head well off the floor/surface = on top of the partner (missionary), the head is free;
		// face down with the head near the floor = lying prone, left alone too.
		auto headResting = [&](const ActorState& a) {
			auto& nk = const_cast<ActorState&>(a).neck;
			nk.torsoRise = std::numeric_limits<float>::quiet_NaN();
			nk.faceZ = std::numeric_limits<float>::quiet_NaN();
			nk.headHeight = std::numeric_limits<float>::quiet_NaN();
			if (!a.lying) {
				return false;
			}
			const auto head = nk.bones[1]->world.translate;
			if (const auto pelvis = a.root->GetObjectByName(a.Bones().pelvis)) {
				nk.torsoRise = (head.z - pelvis->world.translate.z) / a.height;
			}
			if (nk.mouth.get() != nk.bones[1].get()) {  // the mouth node sits in front of the face
				auto f = nk.mouth->world.translate - head;
				if (const float len = f.Length(); len > 0.01f) {
					nk.faceZ = f.z / len;
				}
			}
			if (!std::isnan(nk.torsoRise) && nk.torsoRise >= cfg.neckUpright) {
				return false;  // sitting / riding: upright torso
			}
			// head above the floor, or the surface under the body when it was measured (bed, table)
			float floor = a.base.z;
			if (a.probed) {
				for (size_t k = 4; k < a.surface.size(); ++k) {  // pelvis, chest
					if (!std::isnan(a.surface[k])) {
						floor = std::max(floor, a.surface[k]);
					}
				}
			}
			nk.headHeight = (head.z - floor) / a.height;
			if (!std::isnan(nk.faceZ) && nk.faceZ <= cfg.neckFaceDown && nk.headHeight >= cfg.neckHeadRest) {
				return false;  // face down over the partner (not lying prone with the head on the floor)
			}
			return true;
		};
		auto eligible = [&](size_t i) {
			const auto& a = a_state.actors[i];
			return !a.FixedCreature() && a.neck.mouth && a.neck.bones[0] && (!a.vrPlayer || cfg.vrMovePlayer) && !headResting(a);
		};

		// 2. per actor: the nearest mouth rule in use this stage (in reference space) and the move of
		// the mouth that would restore the animated relation. Kissing (mouth to mouth) is shared, the
		// taller actor bending more; other mouth rules are done by the mouth's owner alone.
		std::vector<RE::NiPoint3> move(n), gaps(n);
		std::vector<float> best(n, 1e9f);
		std::vector<const std::string*> names(n, nullptr);
		if (active) {
			for (size_t ci = 0; ci < a_state.constraints.size(); ++ci) {
				const auto& c = a_state.constraints[ci];
				if (c.anchorA != "mouth") {
					continue;
				}
				const bool mutual = c.anchorB == "mouth";
				if (!mutual && !cfg.neckAllMouth) {
					continue;
				}
				// SexLab candidates: only the ones picked this frame
				if (c.group >= 0 && (ci >= a_state.pickedLast.size() || !a_state.pickedLast[ci])) {
					continue;
				}
				const size_t ia = static_cast<size_t>(c.a), ib = static_cast<size_t>(c.b);
				if (ia >= n || ib >= n || ia == ib) {
					continue;
				}
				auto& A = a_state.actors[ia];
				auto& B = a_state.actors[ib];
				// neck IK off for an actor in "Running scenes": no goal, so its head eases back to the
				// animation (fSmoothSeconds) and a kissing partner bends the whole way
				const bool ea = !a_state.NoNeck(ia) && eligible(ia);
				const bool eb = mutual && !a_state.NoNeck(ib) && eligible(ib);
				if ((!ea && !eb) || !A.root || !B.root) {
					continue;
				}
				RE::NiAVObject* pa = A.neck.mouth ? A.neck.mouth.get() : FindBone(A, c.anchorA, _anchors);
				RE::NiAVObject* pb = (mutual && B.neck.mouth) ? B.neck.mouth.get() : FindBone(B, c.anchorB, _anchors);
				if (!pa || !pb) {
					continue;
				}
				// moved apart/together by hand (OStim's alignment menu): the head moved with its owner,
				// so measure as if the actors still stood where the scene puts them and the head turns
				// after the partner's mouth (like the hands, [ArmIK] bFollowManualMove); beyond what
				// the neck can make up, let go as before
				auto moved = cfg.followManualMove ? A.manual - B.manual : RE::NiPoint3{};
				if (!LegIK::Finite(moved) || moved.Length() > cfg.neckReach * A.height) {
					moved = {};
				}
				if ((moved - A.neck.manualLogged).Length() > 2.0f) {
					A.neck.manualLogged = moved;
					logger::info("thread {} actor {:08X}: '{}' mouth goal follows a manual move of {} relative to actor {:08X}", a_state.threadID, A.formID,
						c.action, Fmt(moved), B.formID);
				}
				const auto gap = ref(A, pa->world.translate - (pa == A.neck.mouth.get() ? A.lean.mouthMove : RE::NiPoint3{})) -
				                 ref(B, pb->world.translate - (pb == B.neck.mouth.get() ? B.lean.mouthMove : RE::NiPoint3{})) - moved;
				const float d = gap.Length();
				// where A's mouth should be: the reference gap, scaled with the target's size
				auto r = pb->world.translate + gap * B.RefRatio() - pa->world.translate;
				// mouth on a penis: the depth along the shaft follows the animation, but across the
				// shaft the lips go onto it. Keeping the reference gap there left the shaft ~3 below
				// the mouth point of a smaller head, i.e. in her chin (0.82 on 1.03, BillyyLay692)
				if (!mutual && c.anchorB == "penis" && cfg.lipDrop >= 0.0f && A.neck.bones[1]) {
					static const char* kGen[] = { "NPC Genitals01 [Gen01]", "NPC Genitals02 [Gen02]", "NPC Genitals03 [Gen03]", "NPC Genitals04 [Gen04]",
						"NPC Genitals05 [Gen05]", "NPC Genitals06 [Gen06]" };
					std::vector<RE::NiPoint3> shaft;
					for (const auto nm : kGen) {
						if (const auto b = B.root->GetObjectByName(nm)) {
							shaft.push_back(b->world.translate);
						}
					}
					const auto head = A.neck.bones[1].get();
					const auto lip = pa->world.translate + head->world.rotate * RE::NiPoint3{ 0.0f, 0.0f, -cfg.lipDrop } * head->world.scale;
					float bestD = 1e9f;
					RE::NiPoint3 q{}, u{};
					for (size_t k = 0; k + 1 < shaft.size(); ++k) {
						const auto ab = shaft[k + 1] - shaft[k];
						const float len2 = ab.SqrLength();
						if (len2 < 1e-6f) {
							continue;
						}
						const float t = std::clamp((lip - shaft[k]).Dot(ab) / len2, 0.0f, 1.0f);
						const auto p = shaft[k] + ab * t;
						if ((p - lip).Length() < bestD) {
							bestD = (p - lip).Length();
							q = p;
							u = ab / std::sqrt(len2);
						}
					}
					if (bestD < 0.5f * cfg.neckReach * A.height) {
						const auto across = (q - lip) - u * (q - lip).Dot(u);
						r = u * r.Dot(u) + across;
					}
				}
				float sa = 1.0f, sb = 0.0f;
				if (mutual) {
					if (ea && eb) {
						const float ha = A.height * A.height, hb = B.height * B.height;
						sa = ha / (ha + hb);
						sb = 1.0f - sa;
					} else if (!ea) {
						sa = 0.0f;
						sb = 1.0f;
					}
				}
				if (ea && sa > 0.0f && d < best[ia]) {
					best[ia] = d;
					move[ia] = r * sa;
					gaps[ia] = gap;
					names[ia] = &c.action;
				}
				if (eb && sb > 0.0f && d < best[ib]) {
					best[ib] = d;
					move[ib] = r * -sb;
					gaps[ib] = gap * -1.0f;
					names[ib] = &c.action;
				}
			}
		}

		// 3. smooth, then swing Neck (part of the way) and Head (the rest) toward the goal
		const float alpha = cfg.neckSmoothSeconds <= 0.0f ? 1.0f : 1.0f - std::exp(-a_delta / cfg.neckSmoothSeconds);
		const float maxA = cfg.neckMaxAngle * 0.0174533f;
		for (size_t i = 0; i < n; ++i) {
			auto& A = a_state.actors[i];
			auto& nk = A.neck;
			if (A.FixedCreature() || !nk.mouth || !nk.bones[0]) {
				continue;
			}
			const float reach = cfg.neckReach * A.height;
			const float wanted = names[i] ? std::clamp((1.5f * reach - best[i]) / (0.5f * reach), 0.0f, 1.0f) : 0.0f;
			if (wanted > 0.0f) {
				nk.delta += (move[i] - nk.delta) * alpha;
				nk.target = *names[i];
				nk.gap = gaps[i];
			}
			nk.weight += (wanted - nk.weight) * alpha;
			const auto mouth = nk.mouth->world.translate;
			if (!LegIK::Finite(mouth) || !LegIK::Finite(nk.delta) || !std::isfinite(nk.weight)) {
				if (!A.nanLogged) {
					A.nanLogged = true;
					logger::warn("thread {} actor {:08X}: non-finite mouth target '{}' dropped", a_state.threadID, A.formID, nk.target);
				}
				nk.delta = {};
				nk.weight = 0.0f;
				continue;
			}
			if (!eligible(i)) {
				nk.weight = 0.0f;
				nk.delta = {};
				continue;
			}
			if (nk.weight <= 0.01f) {
				if (wanted <= 0.0f) {  // faded out; a weight still rising is kept
					nk.weight = 0.0f;
					nk.delta = {};
				}
				continue;
			}
			const auto goal = mouth + nk.delta * nk.weight;
			if ((goal - mouth).Length() < 0.2f || maxA <= 0.0f) {
				continue;
			}
			float total = LegIK::SwingToward(nk.bones[0].get(), mouth, goal, 0.4f, maxA * 0.4f);
			total += LegIK::SwingToward(nk.bones[1].get(), nk.mouth->world.translate, goal, 1.0f, maxA - total);
			nk.lastError = (goal - nk.mouth->world.translate).Length();
			for (size_t b = 0; b < 2; ++b) {
				nk.wrote[b] = nk.bones[b]->local.rotate;
			}
			nk.written = true;
			nk.angle = total;
			auto& logged = A.rig ? A.bipedNeckLogged : _neckLogged;
			if (!logged) {
				logged = true;
				logger::info("neck IK applied for the first time (actor {:08X}, rule '{}', shift {:.1f}, turn {:.0f} deg, remaining error {:.2f})", A.formID,
					nk.target, (goal - mouth).Length(), total * 57.3f, nk.lastError);
			}
		}
	}

	const std::vector<RE::NiPointer<RE::NiAVObject>>& Aligner::HandTargets(ActorState& a_actor, const std::string& a_name)
	{
		if (auto it = a_actor.targetCache.find(a_name); it != a_actor.targetCache.end()) {
			return it->second;
		}
		std::vector<RE::NiPointer<RE::NiAVObject>> found;
		auto scan = [&](const std::unordered_map<std::string, std::vector<std::vector<std::string>>>& a_map) {
			if (auto it = a_map.find(a_name); it != a_map.end()) {
				for (const auto& group : it->second) {
					for (const auto& name : group) {
						if (auto obj = BipedRig::Slot(a_actor.root, a_actor.rig.get(), name)) {
							found.emplace_back(obj);
						}
					}
					if (!found.empty()) {
						break;
					}
				}
			}
		};
		if (a_actor.root) {
			if (a_actor.creature) {
				scan(_anchors.creatureHandTargets);
			}
			if (found.empty()) {
				scan(_anchors.handTargets);
			}
		}
		return a_actor.targetCache[a_name] = std::move(found);
	}

	void Aligner::LogActor(const ThreadState& a_state, size_t a_index, RE::Actor* a_actor, RE::NiAVObject* a_root, const ActorState& a_s)
	{
		const auto base = a_actor->GetActorBase();
		const auto sex = base ? base->GetSex() : RE::SEX::kNone;
		const auto race = a_actor->GetRace();
		const char* skeleton = "";
		if (race && (sex == RE::SEX::kMale || sex == RE::SEX::kFemale)) {
			skeleton = race->skeletonModels[sex].model.c_str();
		}
		// anchors that had to fall back to a later bone, or found none (missing genital bones etc.)
		std::vector<std::string> names;
		for (const auto& [name, list] : _anchors.bones) {
			names.push_back(name);
		}
		std::sort(names.begin(), names.end());
		std::string fallback, missing;
		for (const auto& name : names) {
			const auto& list = _anchors.bones.at(name);
			size_t found = list.size();
			for (size_t k = 0; k < list.size(); ++k) {
				if (a_root->GetObjectByName(list[k])) {
					found = k;
					break;
				}
			}
			if (found == list.size()) {
				missing += (missing.empty() ? "" : ", ") + name;
			} else if (found > 0) {
				fallback += std::format("{}{}->'{}'", fallback.empty() ? "" : ", ", name, list[found]);
			}
		}
		const char* npcName = a_actor->GetDisplayFullName();
		logger::info("thread {} actor {} ({:08X}) '{}'{}: race '{}', {}, scale {:.3f} (skeleton {:.3f}), skeleton '{}'; anchor fallbacks: {}; missing: {}",
			a_state.threadID, a_index, a_s.formID, npcName ? npcName : "", a_s.isPlayer ? " [player]" : "", a_s.race,
			sex == RE::SEX::kFemale ? "female" : sex == RE::SEX::kMale ? "male" : "sex ?", a_actor->GetScale(), a_s.measuredHeight, skeleton,
			fallback.empty() ? "none"s : fallback, missing.empty() ? "none"s : missing);
	}

	void Aligner::ProbeSurfaces(ActorState& a_actor, RE::Actor* a_ref, float a_maxRise, const RE::TESObjectREFR* a_seeThrough, bool a_seatAtRef)
	{
		a_actor.surface.fill(std::numeric_limits<float>::quiet_NaN());
		a_actor.surfaceBelow.fill(std::numeric_limits<float>::quiet_NaN());
		const auto cell = a_ref->GetParentCell();
		const auto world = cell ? cell->GetbhkWorld() : nullptr;
		if (!world || !a_actor.root) {
			a_actor.probed = false;
			return;
		}

		const float h = a_actor.height;
		for (size_t k = 0; k < a_actor.surface.size(); ++k) {
			const auto& bones = a_actor.Bones();
			const auto& name = k < kProbePelvis ? bones.Support(k) : k == kProbePelvis ? bones.pelvis : bones.chest;
			const auto bone = a_actor.root->GetObjectByName(name);
			if (!bone) {
				continue;
			}
			// start above the bone, so a bone that already sank into the surface still finds it
			const bool body = k >= 4;
			const float up = (body ? 25.0f : 12.0f) * h;
			const float down = (body ? 70.0f : 40.0f) * h;
			const auto p = bone->world.translate - a_actor.prevWorld;
			// knees keep a tight tolerance (a knee close under a table top is under it, not in it)
			const float sinkTol = (k == 2 || k == 3 ? 1.0f : 8.0f) * h;
			// furniture scenes: the pelvis's height at the animation's reference size; a top below it is
			// the seat it sank into (a short actor on a table), not something it is under
			const float ratio = a_actor.RefRatio();
			const float refZ = a_seatAtRef && k == kProbePelvis && ratio > 0.01f ? a_actor.base.z + (p.z - a_actor.base.z - a_actor.heelWorld.z) / ratio : std::numeric_limits<float>::quiet_NaN();
			a_actor.surface[k] = ProbeDown(world, p + RE::NiPoint3{ 0.0f, 0.0f, up }, p.z, a_maxRise, up + down, &a_actor.surfaceRef[k], sinkTol, nullptr, refZ);
			// the scene's invisible marker was hit: also find what is really under it (the visible table)
			if (a_seeThrough && !std::isnan(a_actor.surface[k]) && a_actor.surfaceRef[k].starts_with(std::format("{:08X}", a_seeThrough->GetFormID()))) {
				a_actor.surfaceBelow[k] = ProbeDown(world, p + RE::NiPoint3{ 0.0f, 0.0f, up }, p.z, a_maxRise, up + down, &a_actor.surfaceBelowRef[k], sinkTol, a_seeThrough, refZ);
			}
		}
		a_actor.probed = true;
	}

	void Aligner::Restore(ActorState& a_actor)
	{
		a_actor.vrPlacement.Release();
		ClearIK(a_actor.formID);
		for (auto& arm : a_actor.arms) {
			ReleaseArm(arm);
			arm = ArmState{};
		}
		ReleaseSpine(a_actor.spine);
		a_actor.spine = SpineState{};
		ReleaseNeck(a_actor.neck);
		a_actor.neck = NeckState{};
		ReleaseLean(a_actor.lean);
		a_actor.lean = LeanState{};
		if (a_actor.staged) {
			// NSFW Scene Tilt holds our offset as a share of its stage: release it (never write the node)
			NST::Scope scope;
			uint32_t code = 0;
			if (!NST::Release(a_actor.formID, a_actor.stageEpoch, a_actor.stageRevision, &code)) {
				logger::info("actor {:08X}: NSFW Scene Tilt did not take the share release (code {}); its stage is probably gone already", a_actor.formID, code);
			}
			a_actor.staged = false;
			a_actor.appliedLocal = {};
		}
		RemoveDirectOffset(a_actor);
	}

	void Aligner::RemoveDirectOffset(ActorState& a_actor)
	{
		if (!a_actor.written) {
			return;
		}
		const auto node = a_actor.writeNode ? a_actor.writeNode : a_actor.npcNode;
		if (node) {
			auto& t = node->local.translate;
			if (Near(t, a_actor.lastWritten)) {
				t = a_actor.lastWritten - a_actor.writtenNodeLocal;
				RE::NiUpdateData ud{};
				node->Update(ud);
			} else if (node == a_actor.npcNode) {
				// somebody (NiOverride, heel mods) rewrote the node since; our offset is already gone
				// (NPC Root: the animation rewrote it, as it does every frame)
				logger::info("actor {:08X}: NPC node changed since our last write, left as it is (now {}, we wrote {}, our share {})", a_actor.formID, Fmt(t),
					Fmt(a_actor.lastWritten), Fmt(a_actor.writtenNodeLocal));
			}
		}
		a_actor.written = false;
		a_actor.appliedLocal = {};
		a_actor.writtenNodeLocal = {};
	}

	void Aligner::SetIK(RE::FormID a_id, const RE::NiPoint3& a_offsetLocal, bool a_kneel, const std::shared_ptr<const BipedRig>& a_rig, const LegIK::Spread* a_spread)
	{
		std::scoped_lock lock(_ikLock);
		auto& e = _ik[a_id];
		if (e.rig != a_rig) {
			ReleaseLegs(e);
			e.poseRoot.reset();
			e.rig = a_rig;
		}
		if (e.kneel != a_kneel) {
			e.applied = false;
			e.calf.reset();
		}
		e.kneel = a_kneel;
		e.offsetLocal = a_offsetLocal;
		if (a_spread)
			e.request = *a_spread;
		_ikCount = _ik.size();
	}

	void Aligner::ClearIK(RE::FormID a_id)
	{
		if (a_id == 0) {
			return;
		}
		RE::NiPointer<RE::NiAVObject> refresh;
		{
			std::scoped_lock lock(_ikLock);
			if (auto it = _ik.find(a_id); it != _ik.end() && ReleaseLegs(it->second))
				refresh = it->second.poseRoot;
			_ik.erase(a_id);
			_ikCount = _ik.size();
		}
		if (auto* npc = FindNpcNode(refresh.get())) {
			RE::NiUpdateData ud{};
			npc->Update(ud);
		}
	}

	int Aligner::OwnOffsetState(RE::FormID a_actor) const
	{
		for (const auto& [id, st] : _threads) {
			for (const auto& a : st.actors) {
				if (a.formID != a_actor) {
					continue;
				}
				if (!a.written || !a.writeNode || a.writtenNodeLocal.SqrLength() < 0.01f) {
					return -1;
				}
				return Near(a.writeNode->local.translate, a.lastWritten) ? 1 : 0;
			}
		}
		return -1;
	}

	void Aligner::OnActorAnimated(RE::Actor* a_actor)
	{
		_animCalls.fetch_add(1, std::memory_order_relaxed);
		(void)a_actor;  // diagnostics only; the IK runs from the per-frame update
	}

	bool Aligner::ReleaseLegs(IKEntry& e)
	{
		bool restored = false;
		if (e.poseStored) {
			for (size_t i = 0; i < e.bones.size(); ++i) {
				if (e.bones[i] && e.bones[i]->local.rotate == e.wrote[i]) {
					e.bones[i]->local.rotate = e.original[i];
					restored = true;
				}
			}
		}
		e.poseStored = false;
		return restored;
	}

	void Aligner::OnPostAnimation(RE::Actor* actor)
	{
		_postCalls.fetch_add(1, std::memory_order_relaxed);
		// Sample before _ikLock: waiting for the main pass must not hide an overlap.
		if (_updateActive.load())
			_postOverlap.fetch_add(1, std::memory_order_relaxed);
		if (!actor || (actor->IsPlayerRef() && !_vrMovePlayer.load()) || IsPaused() || _gamePaused || _vrReapply.load() == 0 || _ikCount.load() == 0)
			return;
		static thread_local bool inside = false;
		if (inside)
			return;
		struct Guard { bool& flag; ~Guard() { flag = false; } } guard{ inside };
		inside = true;
		std::scoped_lock lock(_ikLock);
		const auto it = _ik.find(actor->GetFormID());
		const auto root = actor->Get3D(false);
		if (it == _ik.end() || !root)
			return;
		auto& e = it->second;
		if (root != e.poseRoot.get()) {
			e.poseStored = false;
			e.poseRoot.reset(root);
			static const std::array<RE::BSFixedString, 6> names{
				"NPC L Thigh [LThg]", "NPC L Calf [LClf]", "NPC L Foot [Lft ]",
				"NPC R Thigh [RThg]", "NPC R Calf [RClf]", "NPC R Foot [Rft ]" };
			for (size_t i = 0; i < names.size(); ++i) {
				const auto& name = names[i];
				if (e.rig) {
					const auto& leg = e.rig->legs[i / 3];
					e.bones[i].reset(root->GetObjectByName(i % 3 == 0 ? leg.thigh : i % 3 == 1 ? leg.calf : leg.foot));
				} else {
					e.bones[i].reset(root->GetObjectByName(name));
				}
			}
		}
		ReleaseLegs(e);
		for (size_t i = 0; i < e.bones.size(); ++i)
			if (e.bones[i]) e.original[i] = e.bones[i]->local.rotate;
		if (auto* npc = FindNpcNode(root)) {
			RE::NiUpdateData ud{};
			npc->Update(ud);
		}
		e.request.prev = e.spread;
		std::string failInfo;
		const auto r = LegIK::Apply(root, e.offsetLocal, e.kneel ? LegIK::Mode::kKneel : LegIK::Mode::kStand,
			e.failLogged ? nullptr : &failInfo, e.request.share > 0.0f ? &e.request : nullptr, e.rig ? &e.rig->legs : nullptr);
		(r.applied ? _postApplied : _postFailed).fetch_add(1, std::memory_order_relaxed);
		if (r.applied && !e.logged) {
			e.logged = true;
			logger::info("leg IK applied for the first time (actor {:08X}, foot error {:.2f}, post-animation)", actor->GetFormID(), r.footError);
		}
		if (!r.applied && !e.failLogged) {
			e.failLogged = true;
			logger::warn("leg IK could not use the leg bones of actor {:08X}: {} (post-animation)", actor->GetFormID(),
				failInfo.empty() ? "too short / degenerate"s : failInfo);
		}
		e.request.follow = 0.0f;  // repeated callbacks keep the spread from the latest frame's solve
		e.applied = r.applied;
		e.poseStored = true;
		e.footError = r.footError;
		e.spread = r.spread;
		e.calf.reset(r.calf);
		e.calfLocal = r.calfLocal;
		for (size_t i = 0; i < e.bones.size(); ++i)
			if (e.bones[i]) e.wrote[i] = e.bones[i]->local.rotate;
	}

	// How far the user moved each actor away from where the scene puts it. OStim places actor i at
	// center + R(center.r) * (scene offset + alignment offset) (Thread::alignActor), so base minus
	// the rotated scene offset leaves center + the rotated alignment: equal for all actors unless
	// someone was moved by hand, and the alignment is kept when OStim re-applies it on a later visit
	// of the stage. Without a known layout (SexLab), the bases at the start of the stage are the
	// reference, so only moves made during the stage count.
	void Aligner::UpdateManualMoves(ThreadState& a_state)
	{
		const auto& cfg = a_state.settings;
		const size_t n = a_state.actors.size();
		float cr = 0.0f;
		bool haveCenter = false;
		if (a_state.layoutKnown && n > 0) {
			if (const auto ref = a_state.actors[0].handle.get()) {
				// actor 0's heading = center.r + its scene r (+ its alignment rotation, rarely used)
				cr = ref->GetAngleZ() - a_state.actors[0].layout[3] * 0.0174533f;
				haveCenter = std::isfinite(cr);
			}
		}
		const float c = std::cos(cr), s = std::sin(cr);
		for (size_t i = 0; i < n; ++i) {
			auto& a = a_state.actors[i];
			if (!cfg.followManualMove || !a.root) {
				a.manual = {};
				continue;
			}
			if (a_state.layoutKnown) {
				if (!haveCenter) {
					a.manual = {};
					continue;
				}
				const float x = a.layout[0], y = a.layout[1];
				a.manual = a.base - RE::NiPoint3{ c * x + s * y, -s * x + c * y, a.layout[2] };
			} else {
				if (a_state.timer < cfg.settleSeconds) {
					a.layoutBase = a.base;
				}
				a.manual = a.base - a.layoutBase;
			}
			if (!LegIK::Finite(a.manual)) {
				a.manual = {};
			}
		}
		if (!cfg.followManualMove || n < 2) {
			return;
		}
		// log a change of the relative placement (the common part is the scene center)
		RE::NiPoint3 mean{};
		for (const auto& a : a_state.actors) {
			mean += a.manual;
		}
		mean = mean / static_cast<float>(n);
		for (auto& a : a_state.actors) {
			const auto rel = a.manual - mean;
			if ((rel - a.manualLogged).Length() > 3.0f) {
				a.manualLogged = rel;
				logger::info("thread {} actor {:08X}: placed {} away from the scene's layout ({}); touching hands follow up to fMaxShift", a_state.threadID,
					a.formID, Fmt(rel), a_state.layoutKnown ? "scene offsets" : "position at stage start");
			}
		}
	}

	// Hands the animation rests on the actor's own knees / legs (squatting cowgirl): the leg IK moves
	// the knees while the arms stay with the torso, so the hands went through the knees (8 units of
	// heel lift raise the knees of a deep squat by 12). Call right before the leg IK, with the legs
	// still in the animated pose (moved with the body): notes which leg bone each palm rests on and
	// where. UpdateArms then keeps the palm there on the bent leg.
	void Aligner::CaptureOwnLegTouch(ThreadState& a_state, size_t a_index)
	{
		constexpr float kReach = 9.0f;       // palm to the leg's bone line, x height
		constexpr float kRelease = 1.3f;     // a resting hand stays up to this x kReach away
		constexpr float kHipPart = 0.35f;    // upper part of the thigh: hands there are on the hips / groin
		struct LegBones
		{
			RE::BSFixedString thigh, calf, foot;
		};
		static const std::array<LegBones, 2> kLegs{ LegBones{ "NPC L Thigh [LThg]", "NPC L Calf [LClf]", "NPC L Foot [Lft ]" },
			LegBones{ "NPC R Thigh [RThg]", "NPC R Calf [RClf]", "NPC R Foot [Rft ]" } };
		static const std::array<std::pair<RE::BSFixedString, RE::BSFixedString>, 4> kPartnerParts{
			std::pair{ RE::BSFixedString{ "NPC Pelvis [Pelv]" }, RE::BSFixedString{ "NPC Spine2 [Spn2]" } },
			std::pair{ RE::BSFixedString{ "NPC Spine2 [Spn2]" }, RE::BSFixedString{ "NPC Head [Head]" } },
			std::pair{ RE::BSFixedString{ "NPC L Forearm [LLar]" }, RE::BSFixedString{ "NPC L Hand [LHnd]" } },
			std::pair{ RE::BSFixedString{ "NPC R Forearm [RLar]" }, RE::BSFixedString{ "NPC R Hand [RHnd]" } }
		};
		// distance to the segment a-b; a_t = where along it (0 = a, 1 = b)
		auto distance = [](const RE::NiPoint3& p, const RE::NiPoint3& a, const RE::NiPoint3& b, float* a_t = nullptr) {
			const auto ab = b - a;
			const float len2 = ab.SqrLength();
			const float t = len2 > 1e-4f ? std::clamp((p - a).Dot(ab) / len2, 0.0f, 1.0f) : 0.0f;
			if (a_t) {
				*a_t = t;
			}
			return (p - (a + ab * t)).Length();
		};

		auto& a = a_state.actors[a_index];
		const auto& cfg = a_state.settings;
		const bool active = cfg.armIK && cfg.followOwnLegs && !a_state.NoArms(a_index) && !a.creature && !REL::Module::IsVR();
		if (active) {
			// the arms as animated: take back last frame's edit where the animation didn't overwrite it
			ReleaseSpine(a.spine);
			for (auto& arm : a.arms) {
				if (arm.upper) {
					ReleaseArm(arm);
				}
			}
		}
		for (auto& arm : a.arms) {
			const auto was = arm.ownBone;
			arm.ownBone.reset();
			if (!active || !arm.upper || !arm.end || arm.unsafeSkin) {
				continue;
			}
			const auto p = arm.finger ? (arm.end->world.translate + arm.finger->world.translate) * 0.5f : arm.end->world.translate;
			float best = kReach * a.height * (was ? kRelease : 1.0f);
			RE::NiAVObject* bone = nullptr;
			for (const auto& leg : kLegs) {
				const auto thigh = a.root->GetObjectByName(leg.thigh);
				const auto calf = a.root->GetObjectByName(leg.calf);
				const auto foot = a.root->GetObjectByName(leg.foot);
				if (!thigh || !calf || !foot) {
					continue;
				}
				float t = 0.0f;
				if (const float d = distance(p, thigh->world.translate, calf->world.translate, &t); d < best && t > (was ? kHipPart - 0.1f : kHipPart)) {
					best = d;
					bone = thigh;
				}
				// (at the knee both are about as near: the thigh wins)
				if (const float d = distance(p, calf->world.translate, foot->world.translate); d < best - 0.5f) {
					best = d;
					bone = calf;
				}
			}
			if (!bone) {
				continue;
			}
			// a hand nearer to a partner's body is on the partner, even if no action says so
			const float partnerLimit = was ? best * 0.7f : best;
			bool onPartner = false;
			for (size_t j = 0; j < a_state.actors.size() && !onPartner; ++j) {
				const auto root = a_state.actors[j].root;
				if (j == a_index || !root) {
					continue;
				}
				auto nearer = [&](const RE::BSFixedString& a_from, const RE::BSFixedString& a_to) {
					const auto from = root->GetObjectByName(a_from);
					const auto to = root->GetObjectByName(a_to);
					return from && to && distance(p, from->world.translate, to->world.translate) < partnerLimit;
				};
				for (const auto& [from, to] : kPartnerParts) {
					onPartner = onPartner || nearer(from, to);
				}
				for (const auto& leg : kLegs) {
					onPartner = onPartner || nearer(leg.thigh, leg.calf) || nearer(leg.calf, leg.foot);
				}
			}
			const float scale = bone->world.scale;
			if (onPartner || !(scale > 0.0001f)) {
				continue;
			}
			const auto local = (bone->world.rotate.Transpose() * (p - bone->world.translate)) / scale;
			if (!LegIK::Finite(local)) {
				continue;
			}
			arm.ownBone.reset(bone);
			arm.ownLocal = local;
			if (!was && cfg.verbose) {
				logger::info("thread {} actor {:08X}: {} hand rests on its own leg ('{}', {:.1f} away), it follows the leg IK", a_state.threadID, a.formID,
					&arm == &a.arms[1] ? "right" : "left", bone->name.c_str(), best);
			}
		}
	}

	void Aligner::UpdateArms(ThreadState& a_state, float a_delta)
	{
		// contact point = middle of the palm (between the wrist and the middle-finger knuckle); the
		// wrist bone itself sits behind the palm, so aiming it would put the fingers past the target
		auto palm = [](const ArmState& a_arm) {
			return a_arm.finger ? (a_arm.end->world.translate + a_arm.finger->world.translate) * 0.5f : a_arm.end->world.translate;
		};

		const auto& cfg = a_state.settings;
		const bool active = cfg.enabled && cfg.armIK && !IsPaused() && !a_state.off;
		const size_t n = a_state.actors.size();

		// 1. undo last frame's edit where the animation didn't overwrite it, and remember the pose

		for (auto& a : a_state.actors) {
			if (a.FixedCreature()) {
				continue;  // fixed creature limbs are never bent
			}
			if (!a.spine.resolved) {
				a.spine.resolved = true;
				for (size_t b = 0; b < 2; ++b) {
					const auto& name = a.Bones().spine[b];
					if (name.empty())
						continue;
					if (auto n = a.root->GetObjectByName(name); n && n->parent) {
						a.spine.bones[b].reset(n);
					}
				}
			}
			ReleaseSpine(a.spine);
			for (size_t b = 0; b < 2; ++b) {
				if (a.spine.bones[b]) {
					a.spine.orig[b] = a.spine.bones[b]->local.rotate;
				}
			}
			for (size_t k = 0; k < 2; ++k) {
				auto& arm = a.arms[k];
				if (!arm.resolved) {
					arm.resolved = true;
					const auto& armNames = a.Bones().arms[k];
					if (armNames[0].empty() || armNames[1].empty() || armNames[2].empty())
						continue;
					auto u = a.root->GetObjectByName(armNames[0]);
					auto l = a.root->GetObjectByName(armNames[1]);
					auto e = a.root->GetObjectByName(armNames[2]);
					if (u && l && e && u->parent && l->parent && e->parent && LegIK::IsAncestorOf(u, l) && LegIK::IsAncestorOf(l, e)) {
						arm.upper.reset(u);
						arm.lower.reset(l);
						arm.end.reset(e);
						const auto& finger = a.Bones().fingers[k];
						auto f = finger.empty() ? nullptr : a.root->GetObjectByName(finger);
						if (f && LegIK::IsAncestorOf(e, f)) {
							arm.finger.reset(f);
						}
					}
				}
				if (!arm.upper) {
					continue;
				}
				ReleaseArm(arm);
				if (cfg.skipUnboundSkin) {
					// re-check now and then: outfits change during scenes (undressing)
					arm.skinCheckTimer -= a_delta;
					if (arm.skinCheckTimer <= 0.0f) {
						arm.skinCheckTimer = 1.0f;
						const auto mesh = SkinBlocksArm(a.root, arm.lower.get(), arm.end.get());
						if (!mesh.empty() != arm.unsafeSkin) {
							arm.unsafeSkin = !mesh.empty();
							if (arm.unsafeSkin) {
								logger::info("actor {:08X} {} arm: arm IK off, mesh '{}' skins the arm through bones arm IK can't move (bending it would stretch the skin)",
									a.formID, k ? "right" : "left", mesh);
							} else {
								logger::info("actor {:08X} {} arm: arm IK back on (no unmovable skin bones near the arm)", a.formID, k ? "right" : "left");
							}
						}
					}
				} else {
					arm.unsafeSkin = false;
				}
				arm.origU = arm.upper->local.rotate;
				arm.origL = arm.lower->local.rotate;
				arm.origE = arm.end->local.rotate;
			}
		}

		// world position the bone would have if its actor had reference height (and no offset of ours)
		auto ref = [](const ActorState& s, const RE::NiPoint3& p) {
			const auto rootP = s.base;
			return rootP + (p - s.offsetWorld - rootP - s.heelWorld) / s.RefRatio();
		};

		// 2. per hand: nearest target among this stage's hand rules (in reference space)
		struct Job
		{
			ArmState* arm;
			size_t owner;
			RE::NiPoint3 handPos, desired, pole;
			float weight;
			const std::string* target;
		};
		std::vector<Job> jobs;
		std::vector<HandRule> carryRules;
		if (a_state.carryCarrier >= 0 && a_state.carryCarried >= 0) {
			carryRules.push_back({ a_state.carryCarrier, a_state.carryCarried, "carryback", "carry" });
			carryRules.push_back({ a_state.carryCarrier, a_state.carryCarried, "carryleg", "carry" });
		}
		const float alpha = cfg.handSmoothSeconds <= 0.0f ? 1.0f : 1.0f - std::exp(-a_delta / cfg.handSmoothSeconds);
		for (size_t i = 0; i < n; ++i) {
			auto& A = a_state.actors[i];
			if (A.FixedCreature() || (A.vrPlayer && !cfg.vrMovePlayer)) {
				continue;
			}
			const bool report = cfg.verbose && A.rig && !a_state.sampleLogged && cfg.mode == Mode::kStage &&
				a_state.timer >= cfg.settleSeconds + cfg.sampleSeconds;
			const auto down = A.root->world.rotate * RE::NiPoint3{ 0.0f, 0.0f, -1.0f };
			for (size_t k = 0; k < 2; ++k) {
				auto& arm = A.arms[k];
				if (!arm.upper) {
					if (report)
						logger::info("biped {:08X} arm {}: missing chain", A.formID, k ? "R" : "L");
					continue;
				}
				const auto handPos = palm(arm);
				const auto handRef = ref(A, handPos);
				float best = 1e9f;
				RE::NiPoint3 desired = handPos;
				const std::string* target = nullptr;
				// arm IK turned off for this actor in "Running scenes": no target, so the hands
				// ease back to the animation (fSmoothSeconds) like a hand that let go
				if (active && !a_state.NoArms(i)) {
					// carry fallback: the carrier's arms are scaled with him, the carried body with
					// her, so no single body offset fits both the hand behind the back and the arm
					// under the knees; each hand reaches for the nearest of back / thighs instead
					// (carryRules lives outside the loops: arm state keeps a pointer to the rule's target)
					static const std::vector<HandRule> kNoRules;
					const std::array<const std::vector<HandRule>*, 2> ruleSets{ &a_state.handRules, a_state.carryCarrier == static_cast<int32_t>(i) ? &carryRules : &kNoRules };
					for (const auto* rs : ruleSets)
					for (const auto& hr : *rs) {
						if (hr.a != static_cast<int32_t>(i)) {
							continue;
						}
						auto& Bt = a_state.actors[hr.b];
						const auto& targets = HandTargets(Bt, hr.target);
						// moved apart/together by hand (alignment menu): the hand moved with its owner,
						// so measure and aim as if the actors still stood where the scene puts them;
						// beyond what the arm can make up, let go as before
						auto moved = A.manual - Bt.manual;
						if (moved.Length() > cfg.maxHandShift * A.height) {
							moved = {};
						}
						for (const auto& bone : targets) {
							const auto tp = bone->world.translate;
							const auto gap = handRef - ref(Bt, tp) - moved;
							const float d = gap.Length();
							if (d < best) {
								best = d;
								// the gap was measured on a reference-size body part; on the real one it
								// scales with the target's size (a smaller head = hand closer to the bone)
								desired = tp + gap * Bt.RefRatio();
								if (hr.target == "breast" && (cfg.breastUp != 0.0f || cfg.breastForward != 0.0f)) {
									// body presets with bigger/heavier breasts than the animation's
									// reference body put the surface somewhere else; user offset
									desired += (Bt.root->world.rotate * RE::NiPoint3{ 0.0f, cfg.breastForward, cfg.breastUp }) * Bt.height;
								}
								target = &hr.target;
								arm.gap = gap;
								arm.targetBone = bone;
							}
						}
					}
				}
				// resting on the actor's own leg, which the leg IK moved: stay on it (a declared touch
				// of a partner goes first)
				static const std::string kOwnLeg{ "ownleg" };
				if (active && !a_state.NoArms(i) && arm.ownBone) {
					const bool touching = target && best <= cfg.handReach * A.height * (arm.engaged && arm.target != kOwnLeg ? cfg.handRelease : 1.0f);
					if (!touching) {
						best = 0.0f;
						desired = arm.ownBone->world.translate + (arm.ownBone->world.rotate * arm.ownLocal) * arm.ownBone->world.scale;
						target = &kOwnLeg;
						arm.gap = {};
						arm.targetBone = arm.ownBone;
					}
				}
				// touching or not, with hysteresis: a distance-graded weight left the hand halfway when the
				// animation moved it off the target (a hand travelling cheek -> breast stopped at the neck)
				const float reach = cfg.handReach * A.height;
				// a carrying hand holds the body by construction (under the back / knees, measured
				// from bone origins inside the body): never let go by distance
				const bool carrying = target && (*target == "carryback" || *target == "carryleg");
				if (!target || arm.unsafeSkin || (!carrying && best > cfg.handRelease * reach)) {
					arm.engaged = false;
				} else if (carrying || best < reach) {
					arm.engaged = true;
				}
				if (report) {
					const bool rule = std::any_of(a_state.handRules.begin(), a_state.handRules.end(), [i](const auto& h) { return h.a == static_cast<int32_t>(i); });
					const char* reason = !active || a_state.NoArms(i) ? "disabled" : arm.unsafeSkin ? "skin blocked" :
						!target ? (rule ? "no target bone" : "no hand rule") : arm.engaged ? "engaged" : "out of reach";
					logger::info("biped {:08X} arm {}: {}, palm='{}', target='{}', gap={:.2f}, reach={:.2f}", A.formID,
						k ? "R" : "L", reason, arm.finger ? arm.finger->name.c_str() : "wrist", target ? *target : "-", target ? best : -1.0f, reach);
				}
				const float wanted = arm.engaged ? 1.0f : 0.0f;
				auto raw = desired - handPos;
				const float maxShift = cfg.maxHandShift * A.height;
				if (const float len = raw.Length(); len > maxShift && len > 0.0f) {
					raw *= maxShift / len;
				}
				if (wanted > 0.0f) {
					arm.delta += (raw - arm.delta) * alpha;
				}
				arm.weight += (wanted - arm.weight) * alpha;
				if (!LegIK::Finite(handPos) || !LegIK::Finite(arm.delta) || !std::isfinite(arm.weight)) {
					// a degenerate target bone (zero scale, NaN transform) must not reach the arm
					if (!A.nanLogged) {
						A.nanLogged = true;
						logger::warn("thread {} actor {:08X}: non-finite hand target '{}' dropped", a_state.threadID, A.formID, target ? *target : arm.target);
					}
					arm.delta = {};
					arm.weight = 0.0f;
					continue;
				}
				if (target) {
					arm.target = *target;
				}
				if (arm.weight > 0.01f) {
					jobs.push_back({ &arm, i, handPos, handPos + arm.delta * arm.weight, down, arm.weight, &arm.target });
				} else {
					arm.weight = 0.0f;
					arm.delta = {};
				}
			}
		}

		// carrying hands don't lean: the necks were aimed before the arms, so a leaning carrier took his
		// head away from a kiss (OARE Princess Carry Kiss). Nor do hands on the own legs: the shoulders
		// don't move with the knees.
		auto leans = [](const Job& j) { return *j.target != "carryback" && *j.target != "carryleg" && *j.target != "ownleg"; };

		// 3. lean: a person reaching down/forward bends the upper body instead of breaking the wrist.
		// Swing Spine1 then Spine2 so the reaching shoulders travel part of the hand correction.
		if (active && cfg.spineLean > 0.0f) {
			for (size_t i = 0; i < n; ++i) {
				auto& A = a_state.actors[i];
				if (!A.spine.bones[0] || !A.spine.bones[1] || A.lying) {
					continue;
				}
				RE::NiPoint3 shoulder{}, move{};
				float w = 0.0f;
				for (auto& j : jobs) {
					if (j.owner != i || !leans(j)) {
						continue;
					}
					shoulder += j.arm->upper->world.translate * j.weight;
					move += (j.desired - j.handPos) * j.weight;
					w += j.weight;
				}
				if (w <= 0.0f) {
					continue;
				}
				shoulder = shoulder / w;
				move = move / w;
				if (move.Length() < 2.0f) {
					continue;
				}
				const auto goal = shoulder + move * cfg.spineLean;
				const float maxA = cfg.maxSpineLean * 0.0174533f;
				float total = LegIK::SwingToward(A.spine.bones[0].get(), shoulder, goal, 0.5f, maxA * 0.5f);
				// shoulders moved with Spine1; recompute where they are now
				RE::NiPoint3 shoulder2{};
				for (auto& j : jobs) {
					if (j.owner == i && leans(j)) {
						shoulder2 += j.arm->upper->world.translate * j.weight;
					}
				}
				shoulder2 = shoulder2 / w;
				total += LegIK::SwingToward(A.spine.bones[1].get(), shoulder2, goal, 1.0f, maxA - total);
				for (size_t b = 0; b < 2; ++b) {
					A.spine.wrote[b] = A.spine.bones[b]->local.rotate;
				}
				A.spine.written = true;
				A.spine.angle = total;
			}
		}

		// 4. apply (after all targets were read, so hand-to-hand rules see the animated pose)
		for (auto& j : jobs) {
			auto& arm = *j.arm;
			j.handPos = palm(arm);  // the palm moved if the spine leaned
			// The hand keeps (mostly) its animated world orientation, so it meets the body part at the
			// angle the animator intended. To avoid a broken wrist, pick the elbow swivel that needs the
			// least wrist bend for that orientation; then iterate so the palm lands on the target.
			const auto oU = arm.upper->local.rotate, oL = arm.lower->local.rotate, oE = arm.end->local.rotate;
			auto resetPose = [&]() {
				arm.upper->local.rotate = oU;
				arm.lower->local.rotate = oL;
				arm.end->local.rotate = oE;
				RE::NiUpdateData ud{};
				arm.upper->Update(ud);
			};
			const float maxWrist = cfg.maxWristAngle * 0.0174533f;
			const auto wristStart = arm.end->world.translate + (j.desired - j.handPos);
			float bestSwivel = 0.0f, bestBend = 1e9f;
			const float range = cfg.elbowSwivel * 0.0174533f;
			constexpr int kSteps = 4;
			for (int si = -kSteps; si <= kSteps; ++si) {
				const float sw = range * static_cast<float>(si) / kSteps;
				float bend = 0.0f, twist = 0.0f;
				LegIK::Reach(arm.upper.get(), arm.lower.get(), arm.end.get(), wristStart, j.pole, cfg.wristFollow, maxWrist, sw, &bend, cfg.wristTwist, &twist);
				bend += twist + 0.15f * std::fabs(sw);  // prefer the animated elbow when it's about equal
				if (bend < bestBend) {
					bestBend = bend;
					bestSwivel = sw;
				}
				resetPose();
			}
			auto wristTarget = wristStart;
			for (int it = 0; it < 3; ++it) {
				if (it > 0) {
					resetPose();
				}
				LegIK::Reach(arm.upper.get(), arm.lower.get(), arm.end.get(), wristTarget, j.pole, cfg.wristFollow, maxWrist, bestSwivel, &arm.wristBend,
					cfg.wristTwist, &arm.wristTwist);
				const auto miss = j.desired - palm(arm);
				arm.lastError = miss.Length();
				if (arm.lastError < 0.3f) {
					break;
				}
				wristTarget += miss;
			}
			arm.swivel = bestSwivel;
			arm.wroteU = arm.upper->local.rotate;
			arm.wroteL = arm.lower->local.rotate;
			arm.wroteE = arm.end->local.rotate;
			arm.written = true;
			auto& owner = a_state.actors[j.owner];
			auto& logged = owner.rig ? owner.bipedArmLogged : _armLogged;
			if (!logged) {
				logged = true;
				logger::info("arm IK applied for the first time (actor {:08X}, target '{}', shift {:.1f}, remaining error {:.2f})", owner.formID, *j.target,
					(j.desired - j.handPos).Length(), arm.lastError);
			}
		}
	}

	RE::NiAVObject* Aligner::FindBone(ActorState& a_actor, const std::string& a_anchor, const Anchors& a_anchors)
	{
		if (auto it = a_actor.boneCache.find(a_anchor); it != a_actor.boneCache.end()) {
			return it->second.get();
		}
		RE::NiAVObject* found = nullptr;
		auto scan = [&](const std::unordered_map<std::string, std::vector<std::string>>& a_map, const std::string& a_key) {
			if (found || !a_actor.root) {
				return;
			}
			if (auto bit = a_map.find(a_key); bit != a_map.end()) {
				for (const auto& name : bit->second) {
					if (auto obj = BipedRig::Slot(a_actor.root, a_actor.rig.get(), name)) {
						found = obj;
						break;
					}
				}
			}
		};
		if (a_actor.creature) {
			scan(a_anchors.creatureBones, a_anchor);
		}
		if (!a_actor.creature && a_actor.root && a_anchor == "penis" && s_penisBase.load(std::memory_order_relaxed) && PPALoaded()) {
			// PPA bends Genitals01 and the bones after it toward the hole it picked; the base only
			// turns in place, so it still sits where the animation put it
			static const RE::BSFixedString kGenBase{ "NPC GenitalsBase [GenBase]" };
			found = a_actor.root->GetObjectByName(kGenBase);
		}
		scan(a_anchors.bones, a_anchor);
		if (a_actor.creature) {
			// creature skeletons: any bone near the part will do
			scan(a_anchors.creatureBones, "fallback"s);
		}
		a_actor.boneCache[a_anchor] = RE::NiPointer<RE::NiAVObject>(found);
		return found;
	}

	// [PPA] bFollowTargets: may this guessed rule be used? Only penis <-> hole rules are
	// checked, against the hole PPA has (or aims) that penis in with that partner. A rule for
	// another hole would pull the bodies toward it, PPA would switch holes in turn, and the
	// two keep pushing each other (penis between the holes, both holes' sounds).
	// A target set in PPA (tags, menu) always decides. A contact PPA merely detected only chooses
	// between our candidates: before the correction a tall actor's penis sits too high and PPA finds
	// the anus in a vaginal-only stage; dropping the only rule then kept it there (no correction, so
	// PPA never got to the right hole).
	bool Aligner::PPAAllows(const ThreadState& a_state, const Constraint& a_c, std::string& a_note)
	{
		const bool penisA = a_c.anchorA == "penis";
		const bool penisB = a_c.anchorB == "penis";
		if (penisA == penisB) {
			return true;
		}
		const auto& hole = penisA ? a_c.anchorB : a_c.anchorA;
		if (hole != "vagina" && hole != "anus" && hole != "mouth") {
			return true;
		}
		const int32_t performer = penisA ? a_c.a : a_c.b;
		const int32_t receiver = penisA ? a_c.b : a_c.a;
		bool tagged = false;
		const auto ppa = PPA::HoleOf(a_state.actors[performer].handle, a_state.actors[receiver].handle, &tagged);
		if (ppa.empty()) {
			return true;  // PPA says nothing yet: our own guess
		}
		if (ppa == "both"sv ? hole != "mouth" : ppa == hole) {
			return true;
		}
		// is there another candidate for this penis that PPA's contact speaks for?
		// ("none" = contact with someone else or a hand: any other candidate of this penis)
		const bool alternative = std::ranges::any_of(a_state.constraints, [&](const Constraint& c) {
			if (&c == &a_c || c.group < 0) {
				return false;
			}
			const bool pa = c.anchorA == "penis" && c.a == performer;
			const bool pb = c.anchorB == "penis" && c.b == performer;
			if (pa == pb) {
				return false;
			}
			if (ppa == "none"sv) {
				return true;
			}
			const auto& h = pa ? c.anchorB : c.anchorA;
			return (pa ? c.b : c.a) == receiver && (ppa == "both"sv ? h == "vagina" || h == "anus" : ppa == h);
		});
		const bool allowed = !tagged && !alternative;
		a_note += std::format(" {}[{}->{}] PPA {} '{}'{}", a_c.action, a_c.a, a_c.b, tagged ? "is set to" : "touches", ppa,
			allowed ? " (ignored, not a candidate here)" : ": dropped");
		return allowed;
	}

	bool Aligner::IsCreature(RE::Actor* a_actor, const Anchors& a_anchors, std::string& a_race)
	{
		const auto race = a_actor->GetRace();
		a_race = race && race->GetFormEditorID() ? race->GetFormEditorID() : "";
		std::string lower = a_race;
		std::ranges::transform(lower, lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		for (const auto& s : a_anchors.creatureRaces) {
			if (!s.empty() && lower.find(s) != std::string::npos) {
				return true;
			}
		}
		return race && !race->HasKeywordString("ActorTypeNPC");
	}

	void Aligner::Update(float a_delta)
	{
		struct UpdateGuard
		{
			std::atomic<bool>& active;
			explicit UpdateGuard(std::atomic<bool>& a_active) : active(a_active) { active.store(true); }
			~UpdateGuard() { active.store(false); }
		} guard{ _updateActive };
		if (_restoreRequested.exchange(false)) {
			RestoreAll();
		}
		if (_vrReadRequested.exchange(false))
			VRPlayerPlacement::LogCurrent("post-load");
		const float dt = std::clamp(a_delta, 0.0f, 0.1f);

		static bool firstCall = true;
		if (firstCall) {
			firstCall = false;
			logger::info("per-frame update is running (delta {:.4f})", a_delta);
		}
		static uint32_t frames = 0;
		static auto lastBeat = std::chrono::steady_clock::now();
		++frames;

		DrainEvents();  // before taking _lock: OnNodeChanged / OnThreadStop take it themselves

		std::scoped_lock lock(_lock);

		for (auto& a : _pendingRestore) {
			Restore(a);
		}
		_pendingRestore.clear();

		// diagnostic (verbose log): where each actor's skeleton is 1 s and 5 s after its scene ended
		for (auto it = _postStop.begin(); it != _postStop.end();) {
			it->wait -= dt;
			if (it->wait > 0.0f) {
				++it;
				continue;
			}
			const auto ref = it->handle.get();
			logger::info("thread {} actor {:08X}: {} s after the scene: {}", it->threadID, it->formID, it->step == 0 ? 1 : 5,
				ref ? SkeletonDiag(ref.get(), ref->Get3D(false)) : "(gone)"s);
			if (it->step == 0 && ref) {
				it->step = 1;
				it->wait = 4.0f;
				++it;
			} else {
				it = _postStop.erase(it);
			}
		}

		{
			const auto ui = RE::UI::GetSingleton();
			_gamePaused = ui && ui->GameIsPaused();
			if (_gamePaused && !_threads.empty()) {
				++_pausedFrames;
			}
		}

		if (const auto now = std::chrono::steady_clock::now(); now - lastBeat >= 5s) {
			if (const auto rejected = LegIK::TakeRejected(); rejected > 0) {
				logger::warn("{} non-finite bone edits were refused in the last {:.1f}s (animation pose kept)", rejected,
					std::chrono::duration<float>(now - lastBeat).count());
			}
			if (!_threads.empty()) {
				logger::info("heartbeat: {} frames in the last {:.1f}s, {} active thread(s), {} UpdateAnimation calls{}", frames,
					std::chrono::duration<float>(now - lastBeat).count(), _threads.size(), _animCalls.exchange(0),
					_pausedFrames ? std::format(", game paused for {} frames (stage clock stopped)", _pausedFrames) : ""s);
				_pausedFrames = 0;
			}
			if (REL::Module::IsVR()) {
				const auto calls = _postCalls.exchange(0);
				const auto applied = _postApplied.exchange(0);
				const auto failed = _postFailed.exchange(0);
				const auto overlap = _postOverlap.exchange(0);
				if (!_threads.empty() || calls || applied || failed || overlap)
					logger::info("VR post-animation: {} callbacks / {} applied / {} failed / {} overlap in the last {:.1f}s", calls, applied, failed, overlap,
						std::chrono::duration<float>(now - lastBeat).count());
			}
			frames = 0;
			lastBeat = now;
		}

		{
			// did last frame's leg IK survive until now, or did the animation overwrite it?
			std::scoped_lock ikLock(_ikLock);
			for (auto& [fid, e] : _ik) {
				if (e.applied && e.calf) {
					const auto& m = e.calf->local.rotate;
					bool same = true;
					for (int r = 0; r < 3 && same; ++r) {
						for (int c = 0; c < 3; ++c) {
							if (std::fabs(m.entry[r][c] - e.calfLocal.entry[r][c]) > 1e-4f) {
								same = false;
								break;
							}
						}
					}
					(same ? e.persisted : e.overwritten)++;
				}
			}
		}

		for (auto& [id, state] : _threads) {
			const int ok = UpdateThread(state, dt) ? 1 : 0;
			if (!ok) {
				for (auto& a : state.actors) {
					if (a.vrPlacement.Offset().SqrLength() > 0.0f) {
						a.vrPlacement.Release();
						a.currentWorld = {};
					}
				}
			}
			if (ok != state.lastOk) {
				state.lastOk = ok;
				if (!ok) {
					logger::warn("thread {} node '{}': skipped ({})", state.threadID, state.nodeID, state.failReason);
				} else {
					logger::info("thread {} node '{}': updating", state.threadID, state.nodeID);
				}
			}
		}
	}

	bool Aligner::UpdateStage(ThreadState& a_state)
	{
		auto& stage = a_state.stage;
		const auto n = a_state.actors.size();
		std::vector<RE::FormID> ids(n, 0);
		auto query = [&](std::string* a_why) {
			for (size_t i = 0; i < n; ++i) {
				const auto actor = a_state.actors[i].handle.get();
				ids[i] = actor ? actor->GetFormID() : 0;
			}
			if (!a_state.settings.nst) {
				stage.ready = false;
				stage.baseline.assign(n, RE::NiPoint3{});
				return NST::State::kOriginal;
			}
			return NST::Query(ids, stage, a_why);
		};
		auto wait = [&](const std::string& a_why) {
			if (a_why != a_state.stageWait) {
				a_state.stageWait = a_why;
				logger::info("thread {}: waiting for NSFW Scene Tilt's stage ({})", a_state.threadID, a_why);
			}
			a_state.failReason = "waiting for NSFW Scene Tilt's stage: " + a_why;
			return false;
		};

		std::string why;
		auto st = query(&why);
		if (st == NST::State::kWait) {
			// NST answers PENDING for an actor whose node another mod rewrote (OStim takes the heels
			// off through NiOverride in lying scenes) and takes it back only at the next OStim node
			// change: a whole stage went by without any correction. After a short wait, keep the last
			// stage: actors NST still holds get their share as before, the ones it let go of are
			// written directly (withdrawn through NST once it takes them back).
			constexpr auto kLostAfter = std::chrono::milliseconds(1000);
			const auto now = std::chrono::steady_clock::now();
			if (a_state.stageWaitSince == std::chrono::steady_clock::time_point{}) {
				a_state.stageWaitSince = now;
			}
			std::vector<bool> lost;
			if (a_state.stageWasReady && a_state.settings.nst && now - a_state.stageWaitSince >= kLostAfter && NST::KeptWithLost(ids, a_state.lastStage, lost)) {
				stage = a_state.lastStage;
				for (size_t i = 0; i < n; ++i) {
					auto& a = a_state.actors[i];
					if (lost[i] && !a.nstLost) {
						a.nstLost = true;
						a.staged = false;  // NST no longer applies the share it held
						a.appliedLocal = {};
						logger::info("thread {} actor {:08X}: NSFW Scene Tilt let go of its NPC node (another mod rewrote it) and takes it back at the next "
									 "scene change; aligned directly until then",
							a_state.threadID, ids[i]);
					} else if (!lost[i]) {
						a.nstLost = false;
					}
				}
				a_state.stageWait.clear();
				return true;
			}
			return wait(why);
		}
		a_state.stageWaitSince = {};
		if (st == NST::State::kReady) {
			// an offset we wrote into the node before NST took over goes back first
			bool withdrawn = false;
			for (size_t i = 0; i < n; ++i) {
				auto& a = a_state.actors[i];
				if (!a.written || !a.npcNode) {
					continue;
				}
				if ((a.writeNode && a.writeNode != a.npcNode) ||
					(a.nstLost && stage.epoch == a_state.lastStage.epoch && stage.revision == a_state.lastStage.revision)) {
					// in NPC Root, not in the node NST holds: nothing for NST to withdraw; or NST holds the
					// node again without having taken our direct offset into its baseline (same revision)
					RemoveDirectOffset(a);
					withdrawn = true;
					continue;
				}
				uint32_t code = 0;
				if (!NST::Withdraw(ids[i], stage, a.lastWritten, a.appliedLocal, &code)) {
					return wait(std::format("it refused to withdraw our earlier offset {} of {:08X} (code {})", Fmt(a.appliedLocal), ids[i], code));
				}
				logger::info("thread {} actor {:08X}: earlier offset {} withdrawn for NSFW Scene Tilt's stage (code {})", a_state.threadID, ids[i],
					Fmt(a.appliedLocal), code);
				a.written = false;
				a.appliedLocal = {};
				withdrawn = true;
			}
			if (withdrawn) {
				st = query(&why);
				if (st == NST::State::kWait) {
					return wait(why);
				}
			}
		}
		a_state.stageWait.clear();
		for (auto& a : a_state.actors) {
			a.nstLost = false;
		}

		const bool ready = st == NST::State::kReady;
		if (ready != a_state.stageWasReady || (ready && (stage.epoch != a_state.stageEpoch || stage.revision != a_state.stageRevision))) {
			// new, changed or ended stage: shares of the old one are gone and the bones moved, so the
			// stage's averaging starts over
			for (auto& a : a_state.actors) {
				if (a.staged) {
					a.staged = false;
					a.appliedLocal = {};
				}
				a.sampleSum = {};
			}
			a_state.timer = 0.0f;
			a_state.samples = 0;
			a_state.sampleLogged = false;
			if (ready) {
				logger::info("thread {}: on NSFW Scene Tilt's stage (NST thread {}, epoch {}, revision {}, tilt {:.1f} deg, pivot {}): solving in stage space", a_state.threadID,
					stage.thread, stage.epoch, stage.revision, std::acos(std::clamp(stage.rot.entry[2][2], -1.0f, 1.0f)) * 57.2958f, Fmt(stage.pivot));
			} else if (a_state.stageWasReady) {
				logger::info("thread {}: NSFW Scene Tilt's stage ended, own alignment again", a_state.threadID);
			}
			a_state.stageWasReady = ready;
			a_state.stageEpoch = stage.epoch;
			a_state.stageRevision = stage.revision;
		}
		if (ready) {
			a_state.lastStage = stage;
		}
		return true;
	}

	bool Aligner::UpdateThread(ThreadState& a_state, float a_delta)
	{
		const auto& cfg = a_state.settings;
		const bool on = cfg.enabled && !IsPaused() && !a_state.off;
		if (REL::Module::IsVR() && cfg.vrMovePlayer && a_state.threadID < 1000 && !Bridge::IsThreadRunning(a_state.threadID)) {
			a_state.failReason = "OStim thread ended";
			return false;
		}
		const auto n = a_state.actors.size();
		if (n == 0) {
			a_state.failReason = "no actors";
			return false;
		}
		// the scene's furniture as the probe names a hit on it ("<form id> furniture ...")
		std::string furnPrefix;
		if (const auto furn = a_state.furniture.get()) {
			furnPrefix = std::format("{:08X}", furn->GetFormID());
		}
		std::string remeasure;  // why this stage's measurement starts over (latched transition pose)

		// NSFW Scene Tilt: inside its tilted stage we solve in stage space and NST owns the NPC node
		// (our offset goes through its API). While it sets the stage up, nothing is written.
		NST::Scope nstScope;
		if (!UpdateStage(a_state)) {
			return false;
		}
		const auto& stage = a_state.stage;
		auto SP = [&](const RE::NiAVObject* a_bone) { return stage.ToStage(a_bone->world.translate); };

		// [LegIK] bKeepFeetOnFloor only makes up for an actor placed LOWER than its partners (OStim's
		// alignment menu, SexLab's position adjust): the frameworks put every actor of a scene at the
		// same base height, so the gap to the highest actor standing on the floor (last frame) is how
		// far it was lowered. Slopes and uneven ground (same base, floor higher under some feet) are
		// left as they were: raising the feet there squats a standing actor.
		// The mirror case: an actor placed HIGHER than the lowest one standing on the floor has its
		// feet in the air; when collision is found below them they reach down on tiptoe.
		float topBase = -std::numeric_limits<float>::max();
		float botBase = std::numeric_limits<float>::max();
		for (const auto& a : a_state.actors) {
			if (const auto ref = a.handle.get(); ref && a.grounded) {
				const float z = a.vrPlayer ? a.base.z : ref->GetPositionZ();
				topBase = std::max(topBase, z);
				botBase = std::min(botBase, z);
			}
		}

		// --- 1. resolve actors and skeleton nodes ---
		float hMin = 1e9f, hMax = -1e9f;
		bool anyCreature = false;
		bool anyBiped = false;
		for (size_t ai = 0; ai < n; ++ai) {
			auto& a = a_state.actors[ai];
			const auto actor = a.handle.get();
			if (!actor) {
				a_state.failReason = std::format("actor {} handle invalid", ai);
				return false;
			}
			if (cfg.vrMovePlayer && REL::Module::IsVR() && actor->IsPlayerRef() && actor->IsDead()) {
				a_state.failReason = "VR player died";
				return false;
			}
			const auto root = actor->Get3D(false);
			if (!root) {
				a_state.failReason = std::format("actor {} has no 3D", ai);
				return false;
			}
			const auto npc = FindNpcNode(root);
			if (!npc || !npc->parent) {
				a_state.failReason = std::format("actor {} has no 'NPC' node and no parent node above 'NPC Root [Root]' (root '{}')", ai, root->name.c_str());
				return false;
			}
			const bool fresh = npc != a.npcNode.get();
			if (fresh) {
				// 3D was (re)loaded: start from scratch on the new skeleton
				a.vrPlacement.Release();
				a.neck = NeckState{};
				a.npcNode.reset(npc);
				a.boneCache.clear();
				a.targetCache.clear();
				for (auto& arm : a.arms) {
					arm = ArmState{};
				}
				a.spine = SpineState{};
				a.written = false;
				a.staged = false;
				a.appliedLocal = {};
				a.writtenNodeLocal = {};
				a.writeNode.reset();
				a.currentWorld = {};
			}
			a.root = root;
			a.parent = npc->parent;
			a.isPlayer = actor->IsPlayerRef();
			a.formID = actor->GetFormID();
			if (a.name.empty()) {
				if (const auto nm = actor->GetDisplayFullName(); nm && *nm) {
					a.name = nm;
				}
			}
			const auto npcRoot = root->GetObjectByName(kNpcRootNode);
			{
				// direct offsets go into the NPC node, which keeps them between frames, so other mods that
				// read the skeleton after the animation (PPA, x-ray views) see the corrected pose. NPC Root
				// (rewritten by the animation every frame, so only bones read after our write see the
				// offset) for actors whose NPC node another mod keeps rewriting, or by [Debug] iWriteNode.
				// VR always uses the NPC node (its post-animation leg IK runs after the animation).
				const bool rootOK = !REL::Module::IsVR() && npcRoot && npcRoot->parent;
				const bool useRoot = rootOK && (cfg.writeNode == 2 || (cfg.writeNode == 0 && _rootFallback.contains(a.formID)));
				RE::NiAVObject* want = useRoot ? npcRoot : npc;
				if (a.writeNode.get() != want) {
					RemoveDirectOffset(a);
					a.writeNode.reset(want);
				}
			}
			// VR: the player's 3D root follows the headset (room-scale) while the body (VRIK) is
			// drawn where the skeleton root is, so that is the player's base.
			a.vrPlayer = a.isPlayer && REL::Module::IsVR();
			const bool wasPlacedVR = a.placeVR;
			if (a.vrPlayer && cfg.vrMovePlayer) {
				using Status = VRPlayerPlacement::Status;
				const auto status = cfg.moveMode == MoveMode::kNPCsOnly ? Status::kNPCsOnly : !npcRoot ? Status::kMissingRoot :
					stage.ready ? Status::kNSTStage : VRPlayerPlacement::Check();
				a.placeVR = status == Status::kReady;
				const auto bit = 1u << static_cast<unsigned>(status);
				if (!(a.vrStatusLogged & bit)) {
					a.vrStatusLogged |= bit;
					logger::info("thread {} VR player placement: {} (VRIK build {})", a_state.threadID, VRPlayerPlacement::Reason(status), VRPlayerPlacement::Build());
				}
			} else {
				a.placeVR = false;
			}
			a.vrPinned = a.vrPlayer && !a.placeVR;
			if (wasPlacedVR != a.placeVR) {
				a_state.timer = 0.0f;
				a_state.samples = 0;
				a_state.sampleLogged = false;
				for (auto& participant : a_state.actors)
					participant.sampleSum = {};
			}
			if (!a.placeVR && a.vrPlacement.Offset().SqrLength() > 0.0f) {
				a.vrPlacement.Release();
				a.currentWorld = {};
			}
			const auto vrOffset = a.vrPlacement.Offset();
			a.base = (a.vrPlayer && npcRoot) ? npcRoot->world.translate - vrOffset : root->world.translate;
			if (fresh && a.vrPlayer) {
				logger::info("thread {} actor {:08X}: VR player, measured from '{}' (3D root offset {})", a_state.threadID, a.formID,
					npcRoot ? "NPC Root [Root]" : "3D root", Fmt(a.base - root->world.translate));
			}
			a.height = npcRoot ? npcRoot->world.scale : npc->world.scale;
			if (!std::isfinite(a.height) || a.height <= 0.01f) {
				a.height = 1.0f;
			}
			a.measuredHeight = a.height;
			// diagnostic (Nexus report: actors sink into outdoor terrain and stay there): the "NPC" node
			// normally stays at the actor (heels move it a few units); log when it is far above/below the
			// 3D root, and again whenever it moves on by more than 20
			if (!a.vrPlayer) {
				const float dz = npc->world.translate.z - root->world.translate.z;
				if (std::fabs(dz) > 30.0f * a.height && (!a.skelWarned || std::fabs(dz - a.skelWarnedDz) > 20.0f)) {
					a.skelWarned = true;
					a.skelWarnedDz = dz;
					logger::warn("thread {} node '{}' actor {:08X}: skeleton {:.1f} {} the actor - {}; ours: written={} last={} share={} paused={}", a_state.threadID,
						a_state.nodeID, a.formID, std::fabs(dz), dz < 0.0f ? "below" : "above", SkeletonDiag(actor.get(), root), a.written, Fmt(a.lastWritten),
						Fmt(a.appliedLocal), IsPaused());
				} else if (a.skelWarned && std::fabs(dz) <= 30.0f * a.height) {
					a.skelWarned = false;
					logger::info("thread {} node '{}' actor {:08X}: skeleton back at the actor (dz {:.1f})", a_state.threadID, a_state.nodeID, a.formID, dz);
				}
			}
			if (!a_state.heightSkipTag.empty()) {
				a.sceneScale = a.height;  // reference height = own height: the animation already fits (overridden for creatures below)
			}
			if (fresh) {
				a.creature = IsCreature(actor.get(), _anchors, a.race);
				a.rig = a.creature && cfg.creatures && cfg.bipedIK && !a.isPlayer ? BipedRig::Resolve(root) : nullptr;
				a.unscaledLegLength = 0.0f;
				if (a.creature) {
					logger::info("thread {} actor {} ({:08X}) is a creature: race '{}', skeleton scale {:.3f}, root '{}'", a_state.threadID, ai, a.formID,
						a.race, a.measuredHeight, root->name.c_str());
				} else {
					LogActor(a_state, ai, actor.get(), root, a);
				}
			}
			if (a.creature) {
				anyCreature = true;
				anyBiped |= static_cast<bool>(a.rig);
				// Retry if the skeleton was not posed yet on scene entry.
				if (a.rig && a.unscaledLegLength == 0.0f)
					a.unscaledLegLength = a.rig->LegLength(root) / a.measuredHeight;
				a.sceneScale = 1.0f;  // creatures are animated at their reference size
				if (cfg.creatureHeight == 0) {
					a.height = 1.0f;
				}
			}
			// effect of what we wrote last frame (the bones we read were posed with it), in solve space
			// (a direct offset in NPC Root is gone once the animation rewrote the node this frame)
			const bool ownInPlace = a.staged || (a.written && a.writeNode && Near(a.writeNode->local.translate, a.lastWritten));
			a.prevWorld = stage.VecToStage((ownInPlace ? (a.parent->world.rotate * a.appliedLocal) * a.parent->world.scale : RE::NiPoint3{}) + vrOffset);
			if (a.FixedCreature()) {
				// the creature is the reference of the scene: never moved, no heels, no IK
				a.heelWorld = {};
				a.restoreLocal = 0.0f;
				a.restoreWorld = {};
				a.shoeHeel = 0.0f;
				a.supportHeight = 0.0f;
				a.grounded = true;
				a.groundedLatch = true;
				a.lying = a.lyingLatch = false;
				a.kneeling = a.kneelingLatch = false;
				a.kneelRiseMax = 0.0f;
				continue;
			}
			// heels: NiOverride lifts the whole skeleton through the same node. The animation was made
			// without that lift, so it is part of the error just like the scale (OStim's heel removal
			// cancels it, then this is ~0).
			a.heelWorld = {};
			RE::NiPoint3 baseLocal{};
			{
				// on NST's stage the node also carries its tilt; its baseline is the node's own offset
				const auto& t = npc->local.translate;
				baseLocal = stage.ready && !a.nstLost ? stage.baseline[ai] :
				            (a.written && a.writeNode == a.npcNode && Near(t, a.lastWritten)) ? a.lastWritten - a.writtenNodeLocal : t;
				if (baseLocal.SqrLength() < 0.0001f || baseLocal.Length() > 40.0f) {
					baseLocal = {};  // nothing, or not a heel offset
				}
			}
			if (cfg.heelAware && !a.creature && !a.vrPlayer) {  // the VR player's base (skeleton root) already carries the heel
				a.heelWorld = (a.parent->world.rotate * baseLocal) * a.parent->world.scale;
			}
			if (!a.creature && --a.shoeTimer <= 0) {
				a.shoeTimer = 30;
				a.shoeHeel = ShoeHeel(actor.get());
			}

			// standing/kneeling/lying on the floor = some lower-body bone is near the actor's base;
			// such an actor can't move vertically without sinking into or floating above the floor
			// if the leg IK kept the feet (and, when kneeling, the knees) planted, those bones are
			// already at their animated height
			bool planted = false, plantedKnees = false;
			{
				std::scoped_lock ikLock(_ikLock);
				if (auto it = _ik.find(a.formID); it != _ik.end()) {
					planted = it->second.applied;
					plantedKnees = planted && it->second.kneel;
				}
			}
			const float baseZ = a.base.z;
			// surface probe: the floor under a bone is the higher of the scene's base (OStim puts it
			// on the bed / table top) and the collision found below the bone (chair seats, which
			// OStim leaves at floor level, beds and tables of other sizes than the markers expect)
			const bool probeOn = on && !stage.ready && a_state.furniturePolicy.probe &&
			                     (cfg.surfaceProbe == 2 || (cfg.surfaceProbe == 1 && !a_state.furnitureTypes.empty()));
			if (probeOn) {
				const bool window = cfg.mode == Mode::kRealtime ? (a_state.probeFrame % 15 == 0) :
				                                                  a_state.timer < cfg.settleSeconds + cfg.sampleSeconds;
				if (window || !a.probed) {
					// a surface further above a bone than this can't be one it sank into: it is something
					// the actor is under (a table top over a bench whose collision reaches the bone)
					ProbeSurfaces(a, actor.get(), 0.75f * std::max(cfg.maxLift, 1.0f) * a.height,
						a_state.furniturePolicy.invisible ? a_state.furniture.get().get() : nullptr, !a_state.furnitureTypes.empty());
				}
			} else {
				a.probed = false;
			}
			auto surfaceAt = [&](size_t k) {
				return a.probed && !std::isnan(a.surface[k]) ? a.surface[k] : std::numeric_limits<float>::quiet_NaN();
			};
			auto floorAt = [&](size_t k) {
				const float s = surfaceAt(k);
				return std::isnan(s) ? baseZ : std::max(baseZ, s);
			};
			a.supportHeight = 1e9f;
			float kneeZ = 1e9f, kneeAbs = 1e9f, kneeFloor = baseZ;
			std::array<float, 4> legAbs;
			legAbs.fill(std::numeric_limits<float>::quiet_NaN());
			for (size_t bi = 0; bi < kProbePelvis; ++bi) {
				if (auto bone = root->GetObjectByName(a.Bones().Support(bi))) {
					const bool isFoot = bi < 2;
					// planted bones sit where the IK put them: animated pose + the lift share
					const float drop = (planted && isFoot) ? a.ikLift + a.footRaiseApplied : (plantedKnees && !isFoot) ? a.ikLift : a.prevWorld.z;
					legAbs[bi] = SP(bone).z - drop;
					const float z = legAbs[bi] - floorAt(bi);
					// A digitigrade foot can be planted even when its ankle is high.
					// Keep the ankle for the IK solver and use the toe only for contact.
					float support = z;
					if (isFoot && a.rig) {
						a.ankleZ[bi] = z;
						a.toeZ[bi] = std::numeric_limits<float>::quiet_NaN();
						const auto& name = a.rig->legs[bi].toe;
						if (!name.empty()) {
							if (auto toe = root->GetObjectByName(name)) {
								const float toeZ = SP(toe).z - drop - floorAt(bi);
								a.toeZ[bi] = toeZ;
								if (std::isfinite(toeZ))
									support = std::min(z, toeZ + 0.4f * cfg.groundedHeight * a.height);
							}
						}
					}
					a.supportHeight = std::min(a.supportHeight, support);
					if (!isFoot && z < kneeZ) {
						kneeZ = z;
						kneeAbs = legAbs[bi];
						kneeFloor = floorAt(bi);
					}
				}
			}
			// Right after a scene change the bones can still hold the previous stage's pose (e.g. both
			// standing before a lift), so only start latching "grounded" once the new pose has settled.
			const bool settled = a_state.timer >= cfg.settleSeconds;
			a.grounded = (settled && a.groundedLatch) || a.supportHeight < cfg.groundedHeight * a.height;
			if (settled) {
				a.groundedLatch = a.grounded;
			}

			// [LegIK] bKeepFeetOnFloor: the actor's position is where the scene put its floor, but the
			// real floor (collision) under the feet can be higher: OStim's alignment lowered the actor,
			// the scene stands on a slope or a step. Feet the animation has on the floor are then
			// raised onto it by the leg IK (knees bend) instead of sinking in.
			a.footRaiseTarget = 0.0f;
			// On NST's stage the slope is NST's business: no collision probes there. The stage is the
			// floor: OStim puts every actor at the scene center's height (+ its scene offset) and NST
			// only tilts the bodies around that center (its pivot), so the gap between the actor's
			// position and the pivot is exactly how far the alignment menu moved this actor. (A
			// partner's height can't stand in: when the partner is the one moved, this actor would
			// follow it.)
			const float ownZ = a.vrPlayer ? a.base.z : actor->GetPositionZ();
			const float stageFloor = stage.pivot.z + (a_state.layoutKnown ? a.layout[2] : 0.0f);
			a.lowered = stage.ready ? std::max(0.0f, stageFloor - ownZ) : topBase > -1e30f ? std::max(0.0f, topBase - (a.vrPlayer ? a.base.z : actor->GetPositionZ())) : 0.0f;
			if (a.lowered < 1.0f) {
				a.lowered = 0.0f;
				a.footFloor.fill(std::numeric_limits<float>::quiet_NaN());
			} else if (on && cfg.LegIKOn() && !a_state.NoLegs(ai) && cfg.keepFeetOnFloor) {
				const auto rootPos = a.base;
				if (--a.footProbeTimer <= 0 || (rootPos - a.footProbePos).Length() > 0.5f) {
					a.footProbeTimer = 30;
					a.footProbePos = rootPos;
					const auto cell = actor->GetParentCell();
					const auto world = cell ? cell->GetbhkWorld() : nullptr;
					// the floor the actor was lowered away from is about a.lowered above the base
					const float top = baseZ + std::min(a.lowered, cfg.maxLegDrop * a.height) + 3.0f;
					const float bottom = baseZ - 15.0f * a.height;
					for (size_t k = 0; k < 2; ++k) {
						a.footFloor[k] = std::numeric_limits<float>::quiet_NaN();
						const auto bone = root->GetObjectByName(a.Bones().Support(k));
						if (!world || !bone || std::isnan(legAbs[k])) {
							continue;
						}
						if (stage.ready) {
							a.footFloor[k] = stageFloor;
							continue;
						}
						const auto p = bone->world.translate - a.prevWorld;
						a.footFloor[k] = ProbeFloor(world, p.x, p.y, top, bottom);
					}
				}
				// both legs get the same raise, so take the foot that sank least: when the whole actor
				// was lowered (OStim's alignment) both sink alike, while on uneven ground (one foot on a
				// higher patch, a slope across the feet) raising both to the higher spot would squat
				// the actor with the other foot in the air
				float raise = std::numeric_limits<float>::max();
				for (size_t k = 0; k < 2; ++k) {
					// only feet the animation puts on the floor (not a leg lifted onto a partner)
					if (!std::isnan(legAbs[k]) && !std::isnan(a.footFloor[k]) && legAbs[k] - baseZ < cfg.groundedHeight * a.height) {
						raise = std::min(raise, a.footFloor[k] - baseZ);
					}
				}
				if (raise == std::numeric_limits<float>::max()) {
					raise = 0.0f;
				}
				// below this it is mesh noise or a gentle slope: leave the animation alone
				a.footRaiseTarget = raise < 1.0f ? 0.0f : std::min(raise, cfg.maxLegDrop * a.height);  // capped by a.lowered in step 5
			} else {
				a.footProbeTimer = 0;
			}

			// raised above the lowest grounded partner (OStim's alignment menu moved it up): find the
			// floor below the planted feet. A surface at the feet (a step, the furniture the scene
			// stands on) is found first and leaves the feet as they are; only open air down to the
			// floor makes them reach down (tiptoe in step 5)
			a.footDropTarget = 0.0f;
			a.raised = stage.ready ? std::max(0.0f, ownZ - stageFloor) : botBase < 1e30f ? std::max(0.0f, (a.vrPlayer ? a.base.z : actor->GetPositionZ()) - botBase) : 0.0f;
			if (a.raised < 1.0f) {
				a.raised = 0.0f;
				a.footBelow.fill(std::numeric_limits<float>::quiet_NaN());
			} else if (on && cfg.LegIKOn() && !a_state.NoLegs(ai) && cfg.keepFeetOnFloor && cfg.tiptoeMax > 0.0f && !a.creature && !a.kneeling && !a.lying) {
				const auto rootPos = a.base;
				if (--a.dropProbeTimer <= 0 || (rootPos - a.dropProbePos).Length() > 0.5f) {
					a.dropProbeTimer = 30;
					a.dropProbePos = rootPos;
					const auto cell = actor->GetParentCell();
					const auto world = cell ? cell->GetbhkWorld() : nullptr;
					const float top = baseZ + 3.0f;
					const float bottom = baseZ - std::min(a.raised, 30.0f * a.height) - 3.0f;
					for (size_t k = 0; k < 2; ++k) {
						a.footBelow[k] = std::numeric_limits<float>::quiet_NaN();
						const auto bone = root->GetObjectByName(a.Bones().Support(k));
						if (!world || !bone || std::isnan(legAbs[k])) {
							continue;
						}
						if (stage.ready) {
							a.footBelow[k] = stageFloor;
							continue;
						}
						const auto p = bone->world.translate - a.prevWorld;
						a.footBelow[k] = ProbeFloor(world, p.x, p.y, top, bottom);
					}
				}
				// both feet reach down alike: the foot with the floor closest below decides, so
				// neither goes through it (a foot with nothing below in the window doesn't count)
				float drop = std::numeric_limits<float>::max();
				for (size_t k = 0; k < 2; ++k) {
					if (!std::isnan(legAbs[k]) && !std::isnan(a.footBelow[k]) && legAbs[k] - baseZ < cfg.groundedHeight * a.height) {
						drop = std::min(drop, baseZ - a.footBelow[k]);
					}
				}
				if (drop == std::numeric_limits<float>::max()) {
					drop = 0.0f;
				}
				a.footDropTarget = drop < 1.0f ? 0.0f : std::min(drop, a.raised);
			} else {
				a.dropProbeTimer = 0;
			}

			// lying / sitting on the floor: pelvis or chest near the floor. Such an actor can neither
			// bend down nor rise, whatever the legs do (legs up on a partner's shoulders, etc.)
			float pelvisZ = 1e9f, chestZ = 1e9f, pelvisAbs = std::numeric_limits<float>::quiet_NaN(), chestAbs = pelvisAbs;
			if (const auto b = root->GetObjectByName(a.Bones().pelvis)) {
				pelvisAbs = SP(b).z - a.prevWorld.z;
				pelvisZ = pelvisAbs - baseZ;
			}
			if (const auto b = root->GetObjectByName(a.Bones().chest)) {
				chestAbs = SP(b).z - a.prevWorld.z;
				chestZ = chestAbs - baseZ;
			}
			// sitting / lying on a raised surface (chair seat, bench, table, a bed OStim didn't
			// raise the scene to): pelvis or chest resting on it counts as lying
			bool seatedNow = false;
			// an upright chest rests on nothing (a surface at chest height is a table the actor sits at)
			const bool chestUpright = !std::isnan(pelvisAbs) && !std::isnan(chestAbs) && chestAbs - pelvisAbs > cfg.kneelTorsoUp * a.height;
			// The seat has the same height for everyone, the bones don't: a short actor bouncing on a
			// partner's lap came within fRestHeight of the seat on every stroke and flipped between
			// sitting and standing. So the bones are compared at the animation's reference height.
			const float refRatio = a.RefRatio() > 0.01f ? a.RefRatio() : 1.0f;
			auto atRef = [&](float a_abs) { return baseZ + (a_abs - baseZ - a.heelWorld.z) / refRatio; };
			auto restsOn = [&](size_t k, float a_abs) {
				const float s = surfaceAt(k);
				return !std::isnan(s) && !std::isnan(a_abs) && s > baseZ + 5.0f && atRef(a_abs) - s < cfg.restHeight;
			};
			a.pelvisRests = restsOn(kProbePelvis, pelvisAbs);
			if (const auto b = root->GetObjectByName(a.Bones().pelvis)) {
				a.pelvisRef = SP(b) - a.prevWorld;
				a.pelvisRef.z = atRef(pelvisAbs);
			}
			seatedNow = a.pelvisRests || (!chestUpright && restsOn(kProbeChest, chestAbs));
			// straddling a partner who sits on the seat: the partner carries this actor, not the seat
			// (partners later in the list: their values are from the last frame)
			// (once settled the margins are wider, so a stroke near the limit doesn't flip it)
			const bool wasOnLap = settled && a.onLap;
			a.onLap = a.probed && std::ranges::any_of(a_state.actors, [&](const ActorState& o) {
				return &o != &a && !o.creature && o.probed && o.pelvisRests && a.pelvisRef.z - o.pelvisRef.z > (wasOnLap ? 3.0f : 5.0f) &&
				       std::hypot(a.pelvisRef.x - o.pelvisRef.x, a.pelvisRef.y - o.pelvisRef.y) < (wasOnLap ? 25.0f : 20.0f);
			});
			if (a.onLap) {
				seatedNow = false;
			}
			// thighs on a raised seat with the feet hanging down to the floor: sitting, not kneeling
			// (a kneeling actor's feet are on the same surface as the knees)
			if (!seatedNow && !a.onLap && kneeAbs < 1e8f && kneeFloor > baseZ + 5.0f) {
				const float footAbs = std::min(std::isnan(legAbs[0]) ? 1e9f : legAbs[0], std::isnan(legAbs[1]) ? 1e9f : legAbs[1]);
				if (footAbs < kneeFloor - 15.0f * a.height) {
					seatedNow = true;
				}
			}
			const bool lyingNow = std::min(pelvisZ, chestZ) < cfg.lyingHeight * a.height || seatedNow;
			a.lying = (settled && a.lyingLatch) || lyingNow;
			a.seated = a.lying && (seatedNow || (settled && a.seated));
			if (settled) {
				a.lyingLatch = a.lying;
			}
			if (a.lying) {
				a.grounded = true;
				if (settled) {
					a.groundedLatch = true;
				}
			}
			const bool torsoUpright = chestZ - pelvisZ > cfg.kneelTorsoUp * a.height;

			// kneeling / sitting on heels: knees on the floor, hips clearly above them, torso upright
			// (not lying, not on all fours)
			a.kneelRiseMax = 0.0f;
			bool kneelNow = false;
			if (const auto thighL = root->GetObjectByName(a.Bones().legs[0].thigh)) {
				const float hipAbs = SP(thighL).z - a.prevWorld.z;
				const float hipZ = hipAbs - kneeFloor;  // above the surface the knees are on
				kneelNow = a.grounded && !a.lying && torsoUpright && kneeZ < cfg.kneelHeight * a.height && hipZ > cfg.kneelMinHipHeight * a.height;
				if (const auto calfL = root->GetObjectByName(a.Bones().Support(2)); calfL && kneeAbs < 1e8f) {
					const float thighLen = (calfL->world.translate - thighL->world.translate).Length();
					a.kneelRiseMax = std::clamp(0.8f * thighLen - (hipAbs - kneeAbs), 0.0f, cfg.maxKneelRise * a.height);
				}
				// [LegIK] fKneelSink: the animated thigh (hip relative to the planted knee) and torso, to
				// sit the hips back toward the heels (where the feet are) and lean forward by as much
				a.kneelSinkMax = 0.0f;
				a.kneelThigh = 0.0f;
				if (cfg.kneelSink > 0.0f && !a.rig && !a.creature) {
					const auto calf = root->GetObjectByName(a.Bones().legs[0].calf);
					const auto foot = root->GetObjectByName(a.Bones().legs[0].foot);
					const auto spine0 = root->GetObjectByName(kSpine0Node);
					const auto head = root->GetObjectByName(a.Bones().head);
					if (calf && foot && spine0 && head) {
						// planted knees/feet sit at the animated spot (+ the lift); the hips moved with our offset
						const RE::NiPoint3 kept = plantedKnees ? RE::NiPoint3{ 0.0f, 0.0f, a.ikLift } : a.prevWorld;
						const auto K = SP(calf) - kept;
						const auto hk = SP(thighL) - a.prevWorld - K;
						auto dir = SP(foot) - kept - K;
						dir.z = 0.0f;
						const float dl = dir.Length();
						if (dl > 2.0f * a.height && LegIK::Finite(hk)) {
							dir = dir / dl;
							a.kneelDir = dir;
							a.kneelV0 = hk.z;
							a.kneelHz = hk.x * dir.x + hk.y * dir.y;
							a.kneelPerp = RE::NiPoint3{ hk.x - dir.x * a.kneelHz, hk.y - dir.y * a.kneelHz, 0.0f }.Length();
							a.kneelThigh = hk.Length();
							const auto torso = head->world.translate - spine0->world.translate;
							a.kneelTorso = torso.Length();
							a.kneelTorsoFwd = -(torso.x * dir.x + torso.y * dir.y);
							a.kneelTorsoUp = torso.z;
							const float capThigh = a.kneelV0 - a.kneelThigh * std::cos(kKneelSinkThigh);
							// where the hips have gone back as far as the upper body can lean forward (from
							// its animated lean, up to kKneelSinkLean further)
							float capLean = 1e9f;
							const float rho = std::sqrt(a.kneelTorsoFwd * a.kneelTorsoFwd + a.kneelTorsoUp * a.kneelTorsoUp);
							const float t0 = std::atan2(a.kneelTorsoFwd, a.kneelTorsoUp);
							const float reach = std::max(0.0f, rho * std::sin(std::min(t0 + kKneelSinkLean, 1.5708f)) - a.kneelTorsoFwd);
							const float hn = reach + std::fabs(a.kneelHz);
							if (const float v2 = a.kneelThigh * a.kneelThigh - a.kneelPerp * a.kneelPerp - hn * hn; v2 > 0.0f) {
								capLean = a.kneelV0 - std::sqrt(v2);
							}
							a.kneelSinkMax = std::clamp(std::min({ cfg.kneelSink * a.height, capThigh, capLean }), 0.0f, 100.0f);
						}
					}
				}
			}
			a.kneeling = a.grounded && !a.lying && ((settled && a.kneelingLatch) || kneelNow);
			if (settled) {
				a.kneelingLatch = a.kneeling;
			}
			// on all fours (knees down, torso not upright): no wider stance; a thrust that lifts the
			// knees a little must not switch it on and off (hysteresis)
			a.kneesDown = a.grounded && !a.lying && !a.kneeling && kneeZ < (cfg.kneelHeight + (a.kneesDown ? 4.0f : 0.0f)) * a.height;
			// manual override (menu "Running scenes"): the pose class is set by hand for this actor
			// instead of read from the bone heights, so it can't tip with the actor's height
			if (a.poseForced) {
				// back to auto: drop the hand-set classes so the next frames read the bones again
				// (a latched "lying" would otherwise force a resample and use a remeasure)
				a.lyingLatch = a.kneelingLatch = a.groundedLatch = false;
				a.grounded = a.supportHeight < cfg.groundedHeight * a.height || lyingNow;
				a.lying = lyingNow;
				a.seated = a.seated && a.lying;
				a.kneeling = a.grounded && !a.lying && kneelNow;
			}
			a.poseForced = false;
			if (const auto p = a_state.Pose(static_cast<size_t>(&a - a_state.actors.data())); p > Overrides::kPoseAuto && p < Overrides::kPoseCount) {
				a.poseForced = true;
				a.lying = p == Overrides::kPoseLying;
				a.seated = a.lying && (a.seated || seatedNow);
				a.kneeling = p == Overrides::kPoseKneeling;
				a.grounded = p != Overrides::kPoseLifted;
				a.lyingLatch = a.lying;
				a.kneelingLatch = a.kneeling;
				a.groundedLatch = a.grounded;
			}
			// The class latched right after fSettleSeconds can be the previous stage's pose still
			// blending out (OStim's transition from a lying stage into all fours took ~1 s): pelvis
			// and chest well above the surface while latched as lying, or the knees well off it while
			// latched as kneeling. Held for a while, the stage is measured again from scratch.
			{
				// (margins over the class thresholds keep a body near the threshold from flipping; on all
				// fours the player's pelvis was only 4.5 over fLyingHeight x scale)
				const bool wrongLying = a.lyingLatch && !lyingNow && !seatedNow && std::min(pelvisZ, chestZ) > (cfg.lyingHeight + 3.0f) * a.height;
				const bool wrongKneel = a.kneelingLatch && !kneelNow && kneeZ < 1e8f && kneeZ > (cfg.kneelHeight + 6.0f) * a.height;
				a.latchWrongFor = settled && !a.poseForced && (wrongLying || wrongKneel) ? a.latchWrongFor + a_delta : 0.0f;
				if (a.latchWrongFor > 0.3f && a_state.remeasured < 2 && a_state.timer < cfg.settleSeconds + cfg.sampleSeconds + 2.0f) {
					remeasure = std::format("actor {} latched as {} but pelvis{:+.1f} chest{:+.1f} knee{:+.1f} above the surface", &a - a_state.actors.data(),
						wrongLying ? "lying" : "kneeling", pelvisZ, chestZ, kneeZ);
				}
			}
			if (a.probed) {
				auto rel = [&](float v) { return std::isnan(v) || v > 1e8f ? "-"s : std::format("{:+.1f}", v - baseZ); };
				float hipRel = std::numeric_limits<float>::quiet_NaN();
				if (const auto t = root->GetObjectByName(a.Bones().legs[0].thigh)) {
					hipRel = SP(t).z - a.prevWorld.z;
				}
				a.heights = std::format("{}pelvis{} chest{} hip{} knee{} feet{}/{} kneeSurface{}", a.onLap ? "on a partner's lap, " : "", rel(pelvisAbs), rel(chestAbs), rel(hipRel), rel(kneeAbs),
					rel(legAbs[0]), rel(legAbs[1]), rel(kneeFloor));
			}
			// sunk into the surface (bed mattress higher than the marker, a larger body on a
			// seat, ...): how far up the body has to go so the resting bones clear it
			a.lift = 0.0f;
			a.liftShared = 0.0f;
			// feet or knees resting on the scene's furniture (not on the floor beside it): a partner
			// lifted out of the bed takes this actor along too ([Furniture] bLiftPartners)
			a.onFurniture = false;
			if (probeOn && !furnPrefix.empty()) {
				for (size_t k = 0; k < 4; ++k) {
					const float s = surfaceAt(k);
					if (!std::isnan(s) && !std::isnan(legAbs[k]) && legAbs[k] - s < cfg.groundedHeight * a.height && a.surfaceRef[k].starts_with(furnPrefix)) {
						a.onFurniture = true;
					}
				}
			}
			if (probeOn && cfg.maxLift > 0.0f) {
				float need = 0.0f;
				// (under an invisible marker the real surface counts: a low table under the vanilla lean
				// marker had bodies lifted out of the marker's box, floating ~13 over the table)
				auto check = [&](size_t k, float a_abs, float a_clearance) {
					const float s = a.probed && !std::isnan(a.surfaceBelow[k]) ? a.surfaceBelow[k] : surfaceAt(k);
					if (!std::isnan(s) && !std::isnan(a_abs)) {
						need = std::max(need, s + a_clearance * a.height - a_abs);
					}
				};
				if (a.lying) {
					check(kProbePelvis, pelvisAbs, cfg.bodyClearance);
					// (a surface under the chest well above the seat the pelvis is on is the back rest the
					// actor leans over: nothing to be lifted out of)
					const bool backRest = a.pelvisRests && surfaceAt(kProbeChest) > surfaceAt(kProbePelvis) + 8.0f * a.height;
					if (!chestUpright && !backRest) {
						check(kProbeChest, chestAbs, cfg.bodyClearance);
					}
				} else if (a.kneeling) {
					check(2, legAbs[2], cfg.kneeClearance);
					check(3, legAbs[3], cfg.kneeClearance);
				} else if (a.grounded && !furnPrefix.empty()) {
					// standing / crouching on the furniture (standing scenes on a bed): the animation has the
					// soles on the scene's base, so a furniture top above the base sinks the feet into it by
					// that much. Per planted foot the surface under it (or under the knee above it, when the
					// foot's own probe missed the furniture); it must be close above the ankle bone, else it is
					// furniture the actor stands beside. The lowest such top is the one both feet can reach.
					float top = std::numeric_limits<float>::max();
					for (size_t k = 0; k < 2; ++k) {
						if (std::isnan(legAbs[k]) || legAbs[k] - baseZ > cfg.groundedHeight * a.height) {
							continue;  // a foot the animation has in the air
						}
						// (the knee only stands in when the foot's probe found nothing or went through to a
						// floor below the scene's base; a foot on the floor beside the furniture finds that)
						const float sf = surfaceAt(k);
						float s = std::numeric_limits<float>::quiet_NaN();
						if (!std::isnan(a.surfaceBelow[k]) || !std::isnan(a.surfaceBelow[k + 2])) {
							continue;  // nobody stands on an invisible marker's box
						}
						if (!std::isnan(sf) && a.surfaceRef[k].starts_with(furnPrefix)) {
							s = sf;
						} else if ((std::isnan(sf) || sf < baseZ - 3.0f * a.height) && !std::isnan(surfaceAt(k + 2)) && a.surfaceRef[k + 2].starts_with(furnPrefix)) {
							s = surfaceAt(k + 2);
						}
						// a top far above the base is furniture the actor stands beside (a seat), not on
						// (the bone heights can't tell: a planted foot reads low while the knees bend)
						if (!std::isnan(s) && s - baseZ < cfg.maxLift * a.height) {
							top = std::min(top, s);
						}
					}
					if (top < std::numeric_limits<float>::max()) {
						need = top - baseZ;
					}
				}
				a.lift = need > 0.5f ? std::min(need, cfg.maxLift * a.height) : 0.0f;
				// [Furniture] bSeatDrop: the seat doesn't scale with the actor, the animation does. Sitting on
				// a table top at height s above the base, an actor taller than the animation's reference has
				// the pelvis s x (ratio - 1) too high (OStim table idle, 1.216 on a 1.03 scene: ~12 over
				// the top). Keep the pelvis' animated gap to the seat, scaled with the body, and come down
				// that much; never below fBodyClearance, and not while a foot rests on the floor (no leg IK
				// for seated actors: the soles would go into it)
				if (cfg.seatDrop && a.lift <= 0.0f && a.seated && a.pelvisRests && !a.onLap && !furnPrefix.empty() && refRatio > 1.01f && !std::isnan(pelvisAbs)) {
					const float s = !std::isnan(a.surfaceBelow[kProbePelvis]) ? a.surfaceBelow[kProbePelvis] :
					                a.surfaceRef[kProbePelvis].starts_with(furnPrefix) ? surfaceAt(kProbePelvis) :
					                                                                      std::numeric_limits<float>::quiet_NaN();
					if (!std::isnan(s) && s > baseZ + 5.0f) {
						float drop = (pelvisAbs - s) - (atRef(pelvisAbs) - s) * refRatio;
						drop = std::min(drop, pelvisAbs - s - cfg.bodyClearance * a.height);
						for (size_t k = 0; k < 2; ++k) {
							if (!std::isnan(legAbs[k])) {
								// (the ankle bone sits ~9 x scale over the sole)
								drop = std::min(drop, legAbs[k] - floorAt(k) - 9.0f * a.height);
							}
						}
						drop = std::min(drop, cfg.maxLift * a.height);
						if (drop > 0.5f) {
							a.lift = -drop;
							if (std::fabs(drop - a.seatDropLogged) > 2.0f) {
								a.seatDropLogged = drop;
								logger::info("thread {} actor {:08X}: sits {:.1f} lower onto the seat (taller than the animation: height {:.3f} / reference {:.3f}, seat {:+.1f}, pelvis {:+.1f})",
									a_state.threadID, a.formID, drop, a.height, a.sceneScale, s - baseZ, pelvisAbs - baseZ);
							}
						}
					}
				}
			}
			if (a.kneeling && a.kneelSinkOn) {
				a.lift = a.kneelLiftHeld;
			} else {
				a.kneelLiftHeld = a.lift;
			}
			// OStim removes the heel lift in scenes not flagged "feetOnGround" (many standing scenes of
			// some packs), which sinks the shoes into the floor. Give it back while the actor stands on
			// its feet; the alignment below then treats it like any other heel lift.
			float wantRestore = 0.0f;
			if (on && cfg.heelAware && cfg.restoreHeels && !a.vrPlayer && a.shoeHeel > 0.5f && a.grounded && !a.kneeling && !a.lying) {
				wantRestore = std::max(0.0f, a.shoeHeel - baseLocal.z);
				if (wantRestore < 0.5f) {
					wantRestore = 0.0f;
				}
			}
			{
				const float k = 1.0f - std::exp(-a_delta / 0.25f);
				a.restoreLocal += (wantRestore - a.restoreLocal) * k;
				if (wantRestore == 0.0f && a.restoreLocal < 0.05f) {
					a.restoreLocal = 0.0f;
				}
			}
			a.restoreWorld = (a.parent->world.rotate * RE::NiPoint3{ 0.0f, 0.0f, a.restoreLocal }) * a.parent->world.scale;
			if (cfg.heelAware) {
				a.heelWorld += a.restoreWorld;
			}
			hMin = std::min(hMin, a.height);
			hMax = std::max(hMax, a.height);
		}
		if (!remeasure.empty()) {
			++a_state.remeasured;
			logger::info("thread {} node '{}': {} (a transition pose), measuring the stage again ({}/2)", a_state.threadID, a_state.nodeID, remeasure, a_state.remeasured);
			a_state.timer = 0.0f;
			a_state.samples = 0;
			a_state.sampleLogged = false;
			for (auto& x : a_state.actors) {
				x.sampleSum = {};
				x.groundedLatch = x.kneelingLatch = x.lyingLatch = false;
				x.latchWrongFor = 0.0f;
				x.seated = false;
			}
		}
		{
			// cast heights (OStim alignment style): a remembered override for this height
			// combination wins over the one for the whole animation
			std::vector<float> hs;
			for (const auto& a : a_state.actors) {
				hs.push_back(a.measuredHeight);
			}
			if (auto hk = Overrides::HeightsOf(hs); hk != a_state.heightKey) {
				logger::info("thread {} '{}': cast heights {} (override key '{}')", a_state.threadID, a_state.nodeID, hk, a_state.overrideKey);
				a_state.heightKey = std::move(hk);
				ApplyRememberedOverride(a_state);
			}
		}
		if (anyCreature && !cfg.creatures) {
			for (auto& a : a_state.actors) {
				Restore(a);
				a.currentWorld = {};
			}
			a_state.failReason = "creature scene, creature support is off ([Creatures] bEnabled = 0)";
			return false;
		}
		if (!a_state.furnitureTypes.empty() && (!cfg.furniture || !a_state.furniturePolicy.enabled)) {
			for (auto& a : a_state.actors) {
				Restore(a);
				a.currentWorld = {};
			}
			a_state.failReason = !cfg.furniture ? "furniture scene, furniture support is off ([Furniture] bEnabled = 0)"s :
			                                      std::format("furniture '{}' is disabled in anchors.json", a_state.furnitureMatched);
			return false;
		}

		// --- 2. per-rule relation that would hold at the animation's reference height (1.0) ---
		// A bone at P with skeleton scale h sits at T + R*(h*l). At h=1 it would be at T + R*l,
		// so the error caused by the height is (P - T) * (1 - 1/h). We want, for every rule,
		// (offset_a - offset_b) = -(err_a - err_b).
		struct Rel
		{
			int32_t a, b;
			float w;
			RE::NiPoint3 r;
			bool tiptoe = false;  // mouth to mouth: the shorter standing actor may go up on tiptoe
			bool oral = false;    // mouth to groin: a standing actor may go up to a partner that can't come down
			bool onPenis = false; // mouth on a penis (blowjob ...): in a 69 this one wins over the other mouth
			bool sexTip = false;  // penis to vagina/anus: standing, the shorter one may go up on tiptoe too ([LegIK] bTiptoeSex)
			bool bodyTip = false; // chest to chest (embrace, hold fallback): standing, the shorter one may go up on tiptoe too ([LegIK] bTiptoeSex)
		};
		std::vector<Rel> rels;
		rels.reserve(a_state.constraints.size());
		// candidate rules (SexLab tags): a body part can only be in one place, so candidates are
		// matched greedily, nearest first (at reference height = where the animation really brings
		// the two parts together), each (actor, anchor) used at most once. Rules in use last frame
		// get a bonus so the choice doesn't flicker around the contact distance.
		struct Cand
		{
			size_t rel;
			size_t ci;
			float dist, referenceGap, sceneGap;
		};
		std::vector<Cand> cands;
		std::string notes;  // candidates not used and why (settled log)
		float nearest = std::numeric_limits<float>::max();  // smallest horizontal distance of any rule's two parts at reference height
		// error = actual position - where the bone would be at reference height without heels
		auto err = [&](const ActorState& s, const RE::NiPoint3& pos) {
			const bool scaled = std::fabs(s.RefRatio() - 1.0f) >= cfg.minHeightDiff;
			const bool heeled = s.heelWorld.SqrLength() > 0.0f;
			if (!scaled && !heeled) {
				return RE::NiPoint3{};
			}
			const float h = scaled ? s.RefRatio() : 1.0f;
			// prevWorld removed everything we wrote; the heel we restore is part of the pose again
			const auto rel = pos - s.prevWorld - s.base + s.restoreWorld;
			return rel - (rel - s.heelWorld) / h;
		};
		const bool logCandidates = anyBiped && cfg.verbose;
		if (logCandidates && a_state.candidateReason.size() != a_state.constraints.size())
			a_state.candidateReason.assign(a_state.constraints.size(), std::string_view{});
		if (anyBiped && a_state.beyondReach.size() != a_state.constraints.size())
			a_state.beyondReach.assign(a_state.constraints.size(), 0.0f);
		const bool periodic = logCandidates && !_gamePaused && a_delta > 0.0f &&
			(std::floor(a_state.timer + a_delta) > std::floor(a_state.timer) ||
			(a_state.timer < cfg.settleSeconds && a_state.timer + a_delta >= cfg.settleSeconds) ||
			(a_state.timer < cfg.settleSeconds + cfg.sampleSeconds && a_state.timer + a_delta >= cfg.settleSeconds + cfg.sampleSeconds));
		auto referenceScale = [&](const ActorState& s) {
			return std::fabs(s.RefRatio() - 1.0f) >= cfg.minHeightDiff ? s.RefRatio() : 1.0f;
		};
		auto refPos = [&](const ActorState& s, const RE::NiPoint3& pos) {
			const float h = referenceScale(s);
			const auto rel = pos - s.prevWorld - s.base + s.restoreWorld;
			return (rel - s.heelWorld) / h;
		};
		// Measure reach in the same space as the anchor gap. The cap limits oversized custom rigs.
		auto scaledReach = [&](const ActorState& a) {
			if (!a.rig) return 0.0f;
			const float length = a.unscaledLegLength * a.measuredHeight / referenceScale(a);
			return std::isfinite(length) ? std::min(55.0f, length * 0.4f) : 0.0f;
		};
		if (anyBiped && !_gamePaused && a_delta > 0.0f && a_state.timer == 0.0f) {
			for (const auto& a : a_state.actors)
				if (a.rig)
					logger::info("biped {:08X} '{}' legLength={:.2f} scale={:.3f} contact={:.2f}", a.formID, a.race,
						a.unscaledLegLength, a.measuredHeight, std::max(cfg.contactDistance, scaledReach(a)));
		}
		auto creaturePair = [&](size_t idx) {
			const auto& rule = a_state.constraints[idx];
			const auto& a = a_state.actors[rule.a];
			const auto& b = a_state.actors[rule.b];
			return (a.rig || b.rig) && !a.FixedCreature() && !b.FixedCreature();
		};
		auto baseLimit = [&](size_t idx) {
			if (!anyBiped || !creaturePair(idx))
				return cfg.contactDistance;
			const auto& rule = a_state.constraints[idx];
			return std::max({ cfg.contactDistance, scaledReach(a_state.actors[rule.a]), scaledReach(a_state.actors[rule.b]) });
		};
		auto reportCandidate = [&](size_t idx, std::string_view reason, float refGap, float sceneGap, float limit) {
			if (!logCandidates) return;
			auto& last = a_state.candidateReason[idx];
			if (last == reason && !periodic) return;
			const auto& rule = a_state.constraints[idx];
			logger::info("biped candidate thread={} node='{}' t={:.3f} samples={} ci={} {} [{}:{}->{}:{}] {}->{} prevPicked={} refGap={:.3f} sceneGap={:.3f} baseLimit={:.3f} limit={:.3f} ppaFollow={}",
				a_state.threadID, a_state.nodeID, a_state.timer, a_state.samples, idx, rule.action, rule.a, rule.anchorA, rule.b, rule.anchorB,
				last.empty() ? std::string_view{"start"} : last, reason, static_cast<bool>(a_state.pickedLast[idx]), refGap, sceneGap, baseLimit(idx), limit, cfg.ppaFollow);
			last = reason;
		};
		if (a_state.pickedLast.size() != a_state.constraints.size()) {
			a_state.pickedLast.assign(a_state.constraints.size(), false);
		}
		for (size_t ci = 0; ci < a_state.constraints.size(); ++ci) {
			const auto& c = a_state.constraints[ci];
			auto& A = a_state.actors[c.a];
			auto& B = a_state.actors[c.b];
			const auto boneA = FindBone(A, c.anchorA, _anchors);
			const auto boneB = FindBone(B, c.anchorB, _anchors);
			if (!boneA || !boneB) {
				if (c.group >= 0)
					reportCandidate(ci, !boneA && !boneB ? "missing-both" : !boneA ? "missing-A" : "missing-B", -1, -1, -1);
				continue;
			}
			const auto posA = SP(boneA), posB = SP(boneB);
			rels.push_back({ c.a, c.b, c.weight, -(err(A, posA) - err(B, posB)), c.anchorA == "mouth" && c.anchorB == "mouth",
				c.anchorA == "mouth" && (c.anchorB == "penis" || c.anchorB == "vagina" || c.anchorB == "anus"),
				c.anchorA == "mouth" && c.anchorB == "penis",
				(c.anchorA == "penis" && (c.anchorB == "vagina" || c.anchorB == "anus")) || (c.anchorB == "penis" && (c.anchorA == "vagina" || c.anchorA == "anus")),
				c.anchorA == "chest" && c.anchorB == "chest" });
			const auto gap = (refPos(A, posA) + A.base) - (refPos(B, posB) + B.base);
			nearest = std::min(nearest, std::hypot(gap.x, gap.y));
			if (c.group >= 0) {
				// PPA has this penis in another hole: listed so it's dropped, but never near enough
				const bool vetoed = cfg.ppaFollow && !PPAAllows(a_state, c, notes);
				const float distance = gap.Length();
				cands.push_back({ rels.size() - 1, ci, vetoed ? std::numeric_limits<float>::max() : distance, distance,
					logCandidates ? (posA - posB).Length() : 0.0f });
			}
		}
		if (!cands.empty()) {
			constexpr float kKeepBonus = 0.75f;   // sorting: rules in use count as this much nearer
			constexpr float kKeepReach = 1.3f;    // ... and stay in use up to this x contact distance
			auto effective = [&](const Cand& c) { return a_state.pickedLast[c.ci] ? c.dist * kKeepBonus : c.dist; };
			std::ranges::sort(cands, {}, effective);
			std::set<std::pair<int32_t, std::string>> used;
			std::vector<bool> keep(rels.size(), true);
			std::vector<bool> nowPicked(a_state.constraints.size(), false);
			for (const auto& cd : cands) {
				keep[cd.rel] = false;
			}
			std::string names, detail;
			for (const auto& cd : cands) {
				const auto& c = a_state.constraints[cd.ci];
				const bool retained = a_state.pickedLast[cd.ci];
				const bool biped = retained && anyBiped && creaturePair(cd.ci);
				const float reach = baseLimit(cd.ci) * (retained ? kKeepReach : 1.0f);
				if (cd.dist == std::numeric_limits<float>::max()) {
					reportCandidate(cd.ci, "PPA-veto", cd.referenceGap, cd.sceneGap, reach);
					if (cfg.verbose)
						detail += std::format(" {}[{}->{} PPA: other hole]", c.action, c.a, c.b);
					continue;
				}
				// Count active time only. The stage sampling clock can restart on pose changes.
				bool grace = false;
				if (biped && cd.dist > reach && cd.dist <= std::min(75.0f, reach * 1.5f)) {
					auto& elapsed = a_state.beyondReach[cd.ci];
					if (!_gamePaused)
						elapsed += std::max(0.0f, a_delta);
					grace = elapsed <= 0.6f;
				} else if (anyBiped) {
					a_state.beyondReach[cd.ci] = 0.0f;
				}
				if ((cd.dist > reach && !grace) || used.contains({ c.a, c.anchorA }) || used.contains({ c.b, c.anchorB })) {
					reportCandidate(cd.ci, cd.dist > reach && !grace ? "distance" : "anchor-busy", cd.referenceGap, cd.sceneGap, reach);
					if (cd.dist > reach && !grace && notes.size() < 300) {
						notes += std::format(" {}[{}->{}] {:.1f} apart (limit {:.0f})", c.action, c.a, c.b, cd.dist, reach);
					}
					continue;
				}
				reportCandidate(cd.ci, grace ? "distance-grace" : "selected", cd.referenceGap, cd.sceneGap, reach);
				used.emplace(c.a, c.anchorA);
				used.emplace(c.b, c.anchorB);
				keep[cd.rel] = true;
				nowPicked[cd.ci] = true;
				names += std::format(" {}[{}->{}]", c.action, c.a, c.b);
				if (cfg.verbose)
					detail += std::format(" {}[{}->{} d={:.1f}]", c.action, c.a, c.b, cd.dist);
			}
			// Compact in place, preserving rule order.
			size_t count = 0;
			for (size_t k = 0; k < rels.size(); ++k) {
				if (keep[k]) {
					if (count != k)
						rels[count] = rels[k];
					++count;
				}
			}
			rels.resize(count);
			a_state.pickedLast = std::move(nowPicked);
			if (cfg.verbose && names != a_state.picked) {
				logger::info("thread {} candidates in use:{}", a_state.threadID, detail.empty() ? " (none near enough)"s : detail);
			}
			a_state.picked = std::move(names);
			a_state.pickNotes = std::move(notes);
		} else if (anyBiped) {
			for (size_t i = 0; i < a_state.pickedLast.size(); ++i)
				if (creaturePair(i))
					a_state.pickedLast[i] = false;
		}
		if (anyBiped) {
			for (size_t i = 0; i < a_state.beyondReach.size(); ++i)
				if (!a_state.pickedLast[i])
					a_state.beyondReach[i] = 0.0f;
		}

		// [General] bCarryFallback: one actor held off the floor by a standing partner (princess carry).
		//  - A stage that declares no contact at all (OARE Princess Carry Embrace / HandOnFace have
		//    no actions) got no correction, so OStim's scaling left a taller carried actor floating
		//    above a shorter carrier's arms: tie the carried body to the carrier's forearms and hands
		//    (each to the nearest carried bone, as at reference height).
		//  - A stage whose rules are all head contacts (kiss, neck kiss) pulled the carried actor
		//    down to the shorter carrier's mouth, which sits relatively lower than his arms, so the
		//    arms went into her body: the carried actor keeps the arms' height (carryZ) and only
		//    the horizontal follows the rules; the neck IK closes what is left of the kiss.
		int32_t carried = -1, carrier = -1;
		bool carryPin = false;
		float carryZ = 0.0f;
		{
			const bool headOnly = !a_state.constraints.empty() && std::ranges::all_of(a_state.constraints, [](const Constraint& c) {
				auto head = [](const std::string& s) { return s == "mouth" || s == "head" || s == "neck"; };
				return head(c.anchorA) || head(c.anchorB);
			});
			// (not in furniture scenes: someone sitting on a table edge whose seat the probe missed is
			// "lifted" next to a standing partner, and was lifted ~18 as if carried, floating over it)
			if (cfg.carryFallback && (rels.empty() || headOnly) && n == 2 && !anyCreature && !a_state.furniture.get()) {
				for (int32_t i = 0; i < 2; ++i) {
					const auto& c = a_state.actors[i];
					const auto& g = a_state.actors[1 - i];
					if (!c.grounded && !c.lying && g.grounded && !g.lying && !g.kneeling) {
						carried = i;
						carrier = 1 - i;
					}
				}
			}
			if (carried >= 0) {
				auto& C = a_state.actors[carried];
				auto& G = a_state.actors[carrier];
				// the carrier's arms hold the body where they touch it: each forearm and hand of the
				// carrier keeps the relation it has at reference height with the nearest bone of the
				// carried body (thigh / calf under the knees, spine behind the back). A guessed point
				// between chest and pelvis put the carried actor too low and the arms went into her.
				static constexpr std::array<const char*, 4> kArmBones{ "NPC L Forearm [LLar]", "NPC L Hand [LHnd]", "NPC R Forearm [RLar]", "NPC R Hand [RHnd]" };
				static constexpr std::array<const char*, 9> kHeldBones{ "NPC L Thigh [LThg]", "NPC R Thigh [RThg]", "NPC L Calf [LClf]", "NPC R Calf [RClf]",
					"NPC Pelvis [Pelv]", "NPC Spine [Spn0]", "NPC Spine1 [Spn1]", "NPC Spine2 [Spn2]", "NPC Neck [Neck]" };
				std::vector<Rel> support;
				std::string pairs;
				if (C.root && G.root) {
					for (const auto armName : kArmBones) {
						const auto arm = G.root->GetObjectByName(armName);
						if (!arm) {
							continue;
						}
						RE::NiAVObject* best = nullptr;
						float bestD = std::numeric_limits<float>::max();
						for (const auto heldName : kHeldBones) {
							if (const auto held = C.root->GetObjectByName(heldName)) {
								// current pose without our offsets
								const float d = ((SP(held) - C.prevWorld) - (SP(arm) - G.prevWorld)).Length();
								if (d < bestD) {
									bestD = d;
									best = held;
								}
							}
						}
						if (best) {
							support.push_back({ carried, carrier, 0.1f, -(err(C, SP(best)) - err(G, SP(arm))) });
							pairs += std::format(" {}->{}", armName, best->name.c_str());
						}
					}
				}
				a_state.carryPairs = pairs;
				if (support.empty()) {
					carried = carrier = -1;
				} else if (rels.empty()) {
					rels = std::move(support);
				} else {
					carryPin = true;
					for (const auto& s : support) {
						carryZ += s.r.z / static_cast<float>(support.size());
					}
				}
			}
			a_state.carryCarrier = carrier;
			a_state.carryCarried = carried;
			const int32_t carryNow = carried >= 0 ? carried * 8 + carrier + (carryPin ? 100 : 0) : -1;
			if (a_state.timer >= cfg.settleSeconds && carryNow != a_state.carryLogged) {
				if (carryNow >= 0 && !carryPin) {
					logger::info("thread {} node '{}' no contact rules: actor {} is carried by actor {}, carry fallback keeps the arms' hold:{}", a_state.threadID,
						a_state.nodeID, carried, carrier, a_state.carryPairs);
				} else if (carryNow >= 0) {
					logger::info("thread {} node '{}' head contact only: actor {} is carried by actor {}, keeps the arms' height ({:+.1f} from the carrier), rules move it sideways only; arms:{}",
						a_state.threadID, a_state.nodeID, carried, carrier, carryZ, a_state.carryPairs);
				} else if (a_state.carryLogged >= 0) {
					logger::info("thread {} node '{}' carry fallback off", a_state.threadID, a_state.nodeID);
				}
				a_state.carryLogged = carryNow;
			}
		}

		// [General] bHoldFallback: two standing actors that only hold each other (OStim Standing
		// Holding / Holding From Behind declare holdingbody hand actions and no body contact; also hands on
		// the hips, breasts or butt; fingering / handjob / a hand on the thigh while standing) got no
		// correction, so a taller actor stood upright over a shorter partner and only the arms
		// reached down. Keep the chests at their reference-height relation, as for an embrace
		// (hugging / cuddling: chest -> chest w0.4), so the taller one bends down (leg IK).
		{
			int32_t holder = -1, held = -1;
			if (cfg.holdFallback && rels.empty() && carried < 0 && n == 2 && !anyCreature) {
				auto standing = [](const ActorState& s) { return s.grounded && !s.lying && !s.kneeling; };
				if (standing(a_state.actors[0]) && standing(a_state.actors[1])) {
					for (const auto& hr : a_state.handRules) {
						const auto& t = hr.target;
						if (t == "body" || t == "hip" || t == "breast" || t == "butt" || t == "vulva" || t == "anus" || t == "penis" || t == "testicles" || t == "thigh" || t == "leg") {
							holder = hr.a;
							held = hr.b;
							break;
						}
					}
				}
			}
			if (holder >= 0) {
				auto& A = a_state.actors[holder];
				auto& B = a_state.actors[held];
				const auto chestA = FindBone(A, "chest", _anchors);
				const auto chestB = FindBone(B, "chest", _anchors);
				if (chestA && chestB) {
					rels.push_back({ holder, held, 0.4f, -(err(A, SP(chestA)) - err(B, SP(chestB))), false, false, false, false, true });
				} else {
					holder = held = -1;
				}
			}
			const int32_t holdNow = holder >= 0 ? holder * 8 + held : -1;
			if (a_state.timer >= cfg.settleSeconds && holdNow != a_state.holdLogged) {
				if (holdNow >= 0) {
					logger::info("thread {} node '{}' no body contact rules: actor {} holds actor {} standing, hold fallback keeps the chests together (chest->chest w0.4)",
						a_state.threadID, a_state.nodeID, holder, held);
				} else if (a_state.holdLogged >= 0) {
					logger::info("thread {} node '{}' hold fallback off", a_state.threadID, a_state.nodeID);
				}
				a_state.holdLogged = holdNow;
			}
		}

		// [General] bGroupFallback: with 3+ actors the scene file may declare nothing between one actor
		// and the others (OA3PP Standing Rear Sex F2 Hold F1: actor 1 leans on actor 2, whose only
		// actions have no target), so no rule reached that actor and a taller one stood upright.
		// Such an actor keeps its nearest body contact with another actor at the reference-height
		// relation (w0.4, like an embrace). Torso/head pairs come first; a hand on a body counts
		// 10 units further away (arms swing). Chosen while the stage is measured, then kept.
		{
			auto& links = a_state.groupLinks;
			const bool choose = a_state.timer < cfg.settleSeconds + cfg.sampleSeconds || links.empty();
			if (!cfg.groupFallback || n < 3 || anyCreature) {
				links.clear();
			} else if (rels.empty()) {
				// no rule this frame (pair still apart, candidate dropped): add nothing, but keep the chosen
				// pairs, or the next frame starts a fresh choice and an equal-distance tie flips the pair
			} else if (choose) {
				const auto prev = links;  // hysteresis: keep the pair in use unless another is clearly closer
				links.clear();
				const auto ni = static_cast<int32_t>(n);
				std::vector<bool> linked(n, false);
				for (const auto& r : rels) {
					linked[r.a] = linked[r.b] = true;
				}
				static constexpr std::array<const char*, 6> kTorso{ "NPC Head [Head]", "NPC Spine2 [Spn2]", "NPC Spine1 [Spn1]", "NPC Pelvis [Pelv]",
					"NPC L Thigh [LThg]", "NPC R Thigh [RThg]" };
				static constexpr std::array<const char*, 2> kHands{ "NPC L Hand [LHnd]", "NPC R Hand [RHnd]" };
				constexpr float kReach = 20.0f;        // at reference height
				constexpr float kHandPenalty = 10.0f;  // a hand on a body ranks this much further away
				for (int32_t u = 0; u < ni; ++u) {
					const auto& U = a_state.actors[u];
					if (linked[u] || !U.root) {
						continue;
					}
					ThreadState::GroupLink best;
					float bestScore = std::numeric_limits<float>::max();
					const ThreadState::GroupLink* kept = nullptr;
					float keptScore = std::numeric_limits<float>::max();
					float keptDist = 0.0f;
					for (const auto& l : prev) {
						if (l.u == u) {
							kept = &l;
						}
					}
					auto consider = [&](int32_t p, const char* bu, const char* bp, bool hand) {
						const auto& P = a_state.actors[p];
						const auto ou = U.root->GetObjectByName(bu);
						const auto op = P.root->GetObjectByName(bp);
						if (!ou || !op) {
							return;
						}
						const float d = ((refPos(U, SP(ou)) + U.base) - (refPos(P, SP(op)) + P.base)).Length();
						const float score = d + (hand ? kHandPenalty : 0.0f);
						if (kept && kept->p == p && kept->boneU == bu && kept->boneP == bp && d <= kReach) {
							keptScore = score;
							keptDist = d;
						}
						if (d <= kReach && score < bestScore) {
							bestScore = score;
							best = { u, p, bu, bp, d };
						}
					};
					for (int32_t p = 0; p < ni; ++p) {
						if (p == u || !a_state.actors[p].root) {
							continue;
						}
						for (const auto bu : kTorso) {
							for (const auto bp : kTorso) consider(p, bu, bp, false);
							for (const auto bp : kHands) consider(p, bu, bp, true);
						}
						for (const auto bu : kHands)
							for (const auto bp : kTorso) consider(p, bu, bp, true);
					}
					constexpr float kSwitchMargin = 3.0f;
					if (kept && keptScore < std::numeric_limits<float>::max() && !(bestScore < keptScore - kSwitchMargin)) {
						auto k = *kept;
						k.dist = keptDist;
						links.push_back(k);
					} else if (best.u >= 0) {
						links.push_back(best);
					}
				}
			}
			std::string desc, key;  // key: pairs only (the distance changes every frame while measuring)
			const bool groupActive = !rels.empty();  // the fallback only adds to existing rules
			for (const auto& l : groupActive ? links : std::vector<ThreadState::GroupLink>{}) {
				auto& U = a_state.actors[l.u];
				auto& P = a_state.actors[l.p];
				const auto ou = U.root ? U.root->GetObjectByName(l.boneU) : nullptr;
				const auto op = P.root ? P.root->GetObjectByName(l.boneP) : nullptr;
				if (!ou || !op) {
					continue;
				}
				rels.push_back({ l.u, l.p, 0.4f, -(err(U, SP(ou)) - err(P, SP(op))) });
				desc += std::format(" actor {} {} -> actor {} {} ({:.1f} apart)", l.u, l.boneU, l.p, l.boneP, l.dist);
				key += std::format("{}:{}>{}:{};", l.u, l.boneU, l.p, l.boneP);
			}
			if (groupActive && a_state.timer >= cfg.settleSeconds && key != a_state.groupLogged) {
				if (!desc.empty()) {
					logger::info("thread {} node '{}' no rule reaches an actor: group fallback keeps the nearest body contact (w0.4):{}", a_state.threadID,
						a_state.nodeID, desc);
				} else {
					logger::info("thread {} node '{}' group fallback off", a_state.threadID, a_state.nodeID);
				}
				a_state.groupLogged = key;
			}
		}

		// [General] fApartDistance: the framework can announce a stage while its animation isn't playing
		// (OStim: play request dropped right after a menu hub, the actors keep standing apart until the
		// next request). Measured then, the idle pose's offset stayed for the whole stage. While every
		// rule's parts are far apart there is nothing to align: no rules, and the stage is measured once
		// they have come together. Horizontal only: chest-penis (handjob) is far apart vertically.
		// A stage that has been measured is left alone. Creature anchors can be far off: skipped.
		if (!_gamePaused && (cfg.mode == Mode::kRealtime || a_state.timer < cfg.settleSeconds + cfg.sampleSeconds)) {
			constexpr float kApartRelease = 0.85f;  // hysteresis: together again below this share of the distance
			constexpr float kLateSettle = 0.6f;     // extra settle time while the bodies are still moving in
			const bool known = cfg.apartDistance > 0.0f && !anyCreature && nearest < std::numeric_limits<float>::max();
			const bool apart = known && nearest > cfg.apartDistance * (a_state.apart ? kApartRelease : 1.0f);
			if (apart != a_state.apart) {
				logger::info("thread {} node '{}': {} (nearest contact {:.1f} apart, limit {:.1f})", a_state.threadID, a_state.nodeID,
					apart ? "actors are apart, animation not playing yet: no correction until they come together" : "actors came together, measuring the stage now",
					nearest, cfg.apartDistance);
				a_state.apart = apart;
				a_state.RestartSampling();
				a_state.timer = -kLateSettle;
				for (auto& a : a_state.actors) {
					a.groundedLatch = a.kneelingLatch = a.lyingLatch = false;
					a.latchWrongFor = 0.0f;
				}
			}
		}
		if (a_state.apart) {
			rels.clear();
		}

		// [Furniture] bLiftPartners: a body lifted out of the bed takes the partners it touches along
		// (the actor on top, a partner kneeling behind). Their own bones may not touch the surface at
		// all, so their own lift was 0: only the bottom actor went up and the bodies went into each
		// other. Partners lying, kneeling or held off the surface share the largest lift of the actors
		// they are tied to by a rule (everyone on the furniture when no rule is in use); an actor
		// standing on the floor beside the furniture follows through the vertical rules below.
		if (cfg.liftPartners && n > 1) {
			auto shares = [&](size_t i) {
				const auto& a = a_state.actors[i];
				return !a.FixedCreature() && !a.vrPinned && a.probed && (a.lying || a.kneeling || !a.grounded || a.onFurniture);
			};
			std::vector<float> lifts(n);
			bool anyLift = false;
			for (size_t i = 0; i < n; ++i) {
				lifts[i] = a_state.actors[i].lift;
				anyLift |= lifts[i] > 0.0f;
			}
			if (anyLift) {
				std::vector<std::pair<size_t, size_t>> ties;
				if (!rels.empty()) {
					for (const auto& r : rels) {
						ties.emplace_back(static_cast<size_t>(r.a), static_cast<size_t>(r.b));
					}
				} else {
					for (size_t i = 0; i < n; ++i) {
						for (size_t j = i + 1; j < n; ++j) {
							ties.emplace_back(i, j);
						}
					}
				}
				for (size_t pass = 0; pass < n; ++pass) {
					bool changed = false;
					for (const auto [i, j] : ties) {
						for (const auto [to, from] : { std::pair{ i, j }, std::pair{ j, i } }) {
							if (lifts[from] > std::max(lifts[to], 0.0f) + 0.01f && shares(to)) {  // (a seat drop is never passed on)
								lifts[to] = lifts[from];
								changed = true;
							}
						}
					}
					if (!changed) {
						break;
					}
				}
				for (size_t i = 0; i < n; ++i) {
					auto& a = a_state.actors[i];
					a.liftShared = lifts[i] - a.lift;
					a.lift = lifts[i];
				}
			}
		}

		// --- 3. weighted least squares for one offset per actor (Gauss-Seidel, per axis) ---
		// mobility 0 = pinned on that axis; horizontal and vertical are handled separately so a
		// grounded actor can still slide on the floor.
		std::vector<float> mobH(n, 1.0f), mobBase(n, 1.0f), mobZ(n, 1.0f);
		constexpr float kPinned = 0.02f;
		const auto participants = std::ranges::count_if(a_state.actors, [](const ActorState& s) { return !s.FixedCreature(); });
		for (size_t i = 0; i < n; ++i) {
			const auto& a = a_state.actors[i];
			if (a.FixedCreature() || a.vrPinned) {
				mobH[i] = mobBase[i] = mobZ[i] = 0.0f;
				continue;
			}
			float m = 1.0f;
			switch (cfg.moveMode) {
			case MoveMode::kShorter:
				m = (hMax - hMin > 0.001f && a.height >= hMax - 0.001f) ? kPinned : 1.0f;
				break;
			case MoveMode::kTaller:
				m = (hMax - hMin > 0.001f && a.height <= hMin + 0.001f) ? kPinned : 1.0f;
				break;
			case MoveMode::kNPCsOnly:
				m = (a.isPlayer && participants > 1) ? kPinned : 1.0f;
				break;
			default:
				break;
			}
			mobH[i] = m;
			mobBase[i] = m;
		}
		// manual override (menu "Running scenes"): an actor set to "stays" is never moved; one set to
		// "takes all" moves for everyone, freed from the floor rules below, while the rest stay
		bool anyTake = false;
		for (size_t i = 0; i < n; ++i) {
			const auto& a = a_state.actors[i];
			anyTake |= !a.FixedCreature() && !a.vrPinned && a_state.Role(i) == Overrides::kTake;
		}
		auto takes = [&](size_t i) {
			const auto& a = a_state.actors[i];
			return !a.FixedCreature() && !a.vrPinned && a_state.Role(i) == Overrides::kTake;
		};
		auto held = [&](size_t i) {
			const auto& a = a_state.actors[i];
			return !a.FixedCreature() && !a.vrPinned && (a_state.Role(i) == Overrides::kStay || (anyTake && !takes(i)));
		};
		for (size_t i = 0; i < n; ++i) {
			if (held(i)) {
				mobH[i] = mobBase[i] = mobZ[i] = 0.0f;
			} else if (takes(i)) {
				mobH[i] = mobBase[i] = mobZ[i] = 1.0f;
			}
		}

		std::vector<RE::NiPoint3> solved(n);
		std::vector<float> zFix(n, std::numeric_limits<float>::quiet_NaN());
		// a standing actor lifted onto the furniture top (standing scenes on a bed) moves around that
		// height instead of the scene's base: the regulariser pulls it there and the floor rules
		// (tiptoe / leg drop limits) are measured from it
		// 69 between actors of different sizes: the two mouths can't both be where the animation puts
		// them (her mouth-to-vulva is shorter than his), and splitting the difference pushed the
		// penis down her throat (BillyyLay692, 0.82 on 1.03). The mouth on the penis keeps its place;
		// the other mouth is left to the neck IK, which can lift or turn the head to the vulva
		for (const auto& p : rels) {
			if (!p.onPenis || p.w <= 0.0f) {
				continue;
			}
			for (auto& o : rels) {
				if (&o != &p && o.oral && !o.onPenis && o.w > 0.0f && o.a == p.b && o.b == p.a) {
					o.w = std::min(o.w, 0.25f * p.w);
				}
			}
		}
		std::vector<float> zPrior(n, 0.0f);
		for (size_t i = 0; i < n; ++i) {
			const auto& a = a_state.actors[i];
			if (a.grounded && !a.lying && !a.kneeling && !a.FixedCreature() && !a.vrPinned) {
				zPrior[i] = a.lift;
			}
		}
		// [LegIK] fLyingMeet: a lying actor whose every rule is with another lying actor (oral while
		// both lie, 69) may leave its height by up to this much, so the two meet halfway instead of
		// leaving the whole height difference between mouth and part (FG cunnilingus, 0.82 vs 1.03:
		// mouth 7 above the vulva, more than the neck could turn)
		std::vector<float> meet(n, 0.0f);
		if (cfg.LegIKOn() && cfg.lyingMeet > 0.0f) {
			for (size_t i = 0; i < n; ++i) {
				const auto& a = a_state.actors[i];
				if (!a.lying || a.seated || a.FixedCreature() || a.vrPinned || a_state.NoLegs(i)) {
					continue;
				}
				bool any = false, other = false;
				for (const auto& r : rels) {
					if (r.a != static_cast<int32_t>(i) && r.b != static_cast<int32_t>(i)) {
						continue;
					}
					const auto& p = a_state.actors[static_cast<size_t>(r.a == static_cast<int32_t>(i) ? r.b : r.a)];
					(p.lying && !p.seated && !p.FixedCreature() ? any : other) = true;
				}
				if (any && !other) {
					meet[i] = cfg.lyingMeet * a.height;
				}
			}
		}
		// [LegIK] fKneelSink: kneelers only go up, so a taller kneeler kissing a shorter kneeler stayed
		// upright (OA3PP 3P Back And Kissing, 1.216 vs 0.95: heads ~20 apart). One whose only rules are
		// its mouth on the partner may go down too, up to kneelSinkMax: hips back toward the heels
		// (knees planted), upper body leaning forward (UpdateNecks)
		std::vector<float> sinkCap(n, 0.0f);
		if (cfg.LegIKOn() && cfg.kneelLift && cfg.kneelSink > 0.0f) {
			for (size_t i = 0; i < n; ++i) {
				const auto& a = a_state.actors[i];
				if (!a.kneeling || a.lying || a.rig || a.creature || a.vrPinned || a.vrPlayer || a_state.NoLegs(i) || held(i) || takes(i) || a.kneelSinkMax <= 0.3f) {
					continue;
				}
				const auto ii = static_cast<int32_t>(i);
				bool any = false, other = false;
				for (const auto& r : rels) {
					if (r.a != ii && r.b != ii) {
						continue;
					}
					(r.tiptoe || (r.oral && r.a == ii) ? any : other) = true;
				}
				if (any && !other) {
					sinkCap[i] = a.kneelSinkMax;
				}
			}
		}
		auto solve = [&]() {
			std::ranges::fill(solved, RE::NiPoint3{});
			for (size_t i = 0; i < n; ++i) {
				if (!std::isnan(zFix[i])) {
					solved[i].z = zFix[i];
				}
			}
			float wSum = 0.0f;
			for (auto& r : rels) {
				wSum += r.w;
			}
			const float lambda = 0.01f * wSum;
			for (int iter = 0; iter < 60; ++iter) {
				for (size_t i = 0; i < n; ++i) {
					RE::NiPoint3 num{};
					float w = 0.0f;
					for (auto& r : rels) {
						if (r.a == static_cast<int32_t>(i)) {
							num += (solved[r.b] + r.r) * r.w;
							w += r.w;
						} else if (r.b == static_cast<int32_t>(i)) {
							num += (solved[r.a] - r.r) * r.w;
							w += r.w;
						}
					}
					// with a tiny regulariser the split between actors follows the mobility ratio
					auto axis = [&](float a_num, float a_mob) {
						return a_mob <= 0.0001f ? 0.0f : a_num / (lambda / a_mob + w);
					};
					const float z = !std::isnan(zFix[i])      ? zFix[i] :
					                mobZ[i] <= 0.0001f       ? zPrior[i] :
					                                           (num.z + lambda / mobZ[i] * zPrior[i]) / (lambda / mobZ[i] + w);
					solved[i] = { axis(num.x, mobH[i]), axis(num.y, mobH[i]), z };
				}
			}
		};

		if (!rels.empty()) {
			// Vertical rules with leg IK:
			//  - lifted actors move freely;
			//  - a standing actor may go DOWN (knees bend, feet planted), never up, except on tiptoe
			//    for a kiss (fTiptoeMax, the shorter one takes fTiptoeShare of the gap);
			//  - a kneeling actor may go UP (thighs swing up, knees planted) up to kneelRiseMax, never down;
			//  - a grounded actor tied to a lifted one keeps its height (the lifted one takes it all).
			// Where both a standing and a kneeling actor could move, fKneelRiseShare decides who does more.
			// leg IK can be off for single actors ("Running scenes"): those are solved as with leg IK off
			auto legOn = [&](size_t i) { return cfg.LegIKOn() && !a_state.NoLegs(i); };
			const bool kneelLift = cfg.LegIKOn() && cfg.kneelLift;
			auto isKneeler = [&](size_t i) { return kneelLift && legOn(i) && a_state.actors[i].kneeling; };
			// actors resting on something keep their height, plus the lift out of a surface they sank into
			auto rest = [&](size_t i) { return a_state.actors[i].FixedCreature() || a_state.actors[i].vrPinned ? 0.0f : a_state.actors[i].lift; };
			for (size_t i = 0; i < n; ++i) {
				// (an actor standing / crouching on the bed moves around its lift: zPrior)
				const auto& ai = a_state.actors[i];
				if ((ai.lying && meet[i] <= 0.0f) || (ai.rig && ai.grounded && !legOn(i)) || ai.FixedCreature() || ai.vrPinned) {
					zFix[i] = rest(i);
				}
			}
			for (auto& r : rels) {
				const bool ga = a_state.actors[r.a].grounded, gb = a_state.actors[r.b].grounded;
				// A pinned VR player leaves the vertical correction to the grounded partner.
				if (legOn(r.a) && ga && !gb && !a_state.actors[r.b].vrPinned) {
					zFix[r.a] = rest(r.a);
				} else if (legOn(r.b) && gb && !ga && !a_state.actors[r.a].vrPinned) {
					zFix[r.b] = rest(r.b);
				}
			}
			if (carryPin) {
				const float base = std::isnan(zFix[carrier]) ? 0.0f : zFix[carrier];
				zFix[carried] = base + carryZ;
			}
			for (size_t i = 0; i < n; ++i) {
				if (held(i)) {
					zFix[i] = 0.0f;
				} else if (takes(i)) {
					zFix[i] = std::numeric_limits<float>::quiet_NaN();
				}
			}
			for (size_t i = 0; i < n; ++i) {
				const auto& a = a_state.actors[i];
				if (!a.grounded || takes(i)) {
					mobZ[i] = mobBase[i];
				} else if (!legOn(i)) {
					mobZ[i] = cfg.groundedZMobility * mobBase[i];
				} else if (isKneeler(i)) {
					mobZ[i] = cfg.kneelRiseShare * mobBase[i];
				} else {
					mobZ[i] = (1.0f - cfg.kneelRiseShare) * mobBase[i];
				}
			}
			const auto zFix0 = zFix;
			std::vector<float> tipMax(n, 0.0f);  // how far a standing actor may go up (tiptoe)
			auto passes = [&]() {
				for (size_t pass = 0; pass <= 2 * n; ++pass) {
					solve();
					if (!cfg.LegIKOn()) {
						break;
					}
					bool changed = false;
					for (size_t i = 0; i < n; ++i) {
						const auto& a = a_state.actors[i];
						if (!a.grounded || !std::isnan(zFix[i]) || takes(i) || !legOn(i)) {
							continue;
						}
						const float z = solved[i].z;
						float fix = std::numeric_limits<float>::quiet_NaN();
						if (meet[i] > 0.0f) {
							if (z < rest(i) - meet[i] - 0.01f) {
								fix = rest(i) - meet[i];
							} else if (z > rest(i) + meet[i] + 0.01f) {
								fix = rest(i) + meet[i];
							}
						} else if (isKneeler(i)) {
							if (z < a.lift - sinkCap[i] - 0.01f) {
								fix = a.lift - sinkCap[i];
							} else if (z > a.lift + a.kneelRiseMax) {
								fix = a.lift + a.kneelRiseMax;
							}
						} else if (z > zPrior[i] + tipMax[i] + 0.01f) {
							fix = zPrior[i] + tipMax[i];
						}
						if (!std::isnan(fix)) {
							zFix[i] = fix;
							changed = true;
						}
					}
					if (!changed) {
						break;
					}
				}
			};
			// a standing (or squatting) actor tied to a partner that can't move vertically (lying,
			// creature, VR player) is the only one that can close the gap upward: let it go up by
			// straightening the knees, feet kept flat where the animation puts them (cowgirl squats
			// over a lying partner sank into the hips when the squatting actor was the shorter one).
			// Oral: a taller partner sitting or kneeling at the groin can't come down either (a kneeling
			// one only goes up), and standing legs are nearly straight, so the rest goes on tiptoe.
			for (auto& a : a_state.actors) {
				a.kneeRise = a.oralTip = false;
			}
			if (cfg.LegIKOn() && cfg.standRiseMax > 0.0f) {
				for (const auto& r : rels) {
					const size_t ia = static_cast<size_t>(r.a), ib = static_cast<size_t>(r.b);
					for (const auto [s, p] : { std::pair{ ia, ib }, std::pair{ ib, ia } }) {
						auto& as = a_state.actors[s];
						if (as.kneeRise || !legOn(s) || !as.grounded || as.lying || as.kneeling || as.FixedCreature() || (as.vrPlayer && !cfg.vrMovePlayer) || !std::isnan(zFix0[s])) {
							continue;
						}
						const bool oralTip = !as.creature && r.oral && cfg.tiptoeMax > 0.0f && as.shoeHeel <= 0.5f && zPrior[s] <= 0.0f;
						if (std::isnan(zFix0[p]) && !(oralTip && isKneeler(p) && !takes(p))) {
							continue;
						}
						std::string legInfo;
						const float legCap = LegIK::LegExtendCapacity(as.root, kTipLegReach, cfg.verbose ? &legInfo : nullptr, as.rig ? &as.rig->legs : nullptr);
						float cap = std::min(cfg.standRiseMax * as.height, legCap);
						const float footCap = oralTip ? LegIK::TiptoeCapacity(as.root, as.prevWorld.z, as.base.z, 4.0f * as.height, kTipMinPitch, kTipFootLift * as.height) : 0.0f;
						if (as.onLap) {
							cap = cfg.maxOffset;  // the legs go up with the body (step 5): no knee limit
						}
						as.legRiseCap = cap;
						if (footCap > 0.0f && !as.onLap) {
							cap = std::max(cap, std::min(cfg.tiptoeMax * as.height, cap + footCap));
							as.oralTip = true;
						}
						if (cfg.verbose && std::fabs(cap - as.riseCapLogged) > 1.0f) {
							as.riseCapLogged = cap;
							logger::info("thread {} actor {:08X}: partner {:08X} can't come down, this actor can rise {:.1f} = knees {:.1f} (limit {:.1f}) + ankles {:.1f};{}", a_state.threadID, as.formID,
								a_state.actors[p].formID, cap, as.legRiseCap, cfg.standRiseMax * as.height, cap - as.legRiseCap, legInfo);
						}
						if (cap > 0.3f) {
							tipMax[s] = cap;
							as.kneeRise = true;
						}
					}
				}
			}
			passes();
			// tiptoe: a kiss (or, with bTiptoeSex, sex or an embrace/hold) between two standing actors where the taller one bends down and the
			// shorter one was held at the floor: solve again with the shorter one allowed up a bit,
			// splitting the gap by fTiptoeShare
			if (cfg.LegIKOn() && cfg.tiptoeMax > 0.0f) {
				auto standing = [&](size_t i) {
					const auto& a = a_state.actors[i];
					return legOn(i) && a.grounded && !a.lying && !a.kneeling && !a.creature && (!a.vrPlayer || cfg.vrMovePlayer) && std::isnan(zFix0[i]) && !takes(i) && zPrior[i] <= 0.0f;
				};
				bool any = false;
				for (const auto& r : rels) {
					if (!r.tiptoe && !((r.sexTip || r.bodyTip) && cfg.tiptoeSex)) {
						continue;
					}
					const size_t ia = static_cast<size_t>(r.a), ib = static_cast<size_t>(r.b);
					if (!standing(ia) || !standing(ib)) {
						continue;
					}
					// the shorter one is the one held at the floor while the other goes down
					size_t s = ia, t = ib;
					if (solved[ib].z > solved[ia].z) {
						std::swap(s, t);
					}
					if (solved[s].z < -0.01f || solved[t].z > -0.5f || a_state.actors[s].shoeHeel > 0.5f) {
						continue;
					}
					// no higher than the feet can carry (ankle -> ball at most kTipMinPitch steep)
					const auto& as = a_state.actors[s];
					// straightened knees first, then the ankles
					const float footCap = LegIK::TiptoeCapacity(as.root, as.prevWorld.z, as.base.z, 4.0f * as.height, kTipMinPitch, kTipFootLift * as.height);
					if (footCap < 0.0f) {
						continue;  // no foot on the floor
					}
					std::string legInfo;
					const float legCap = LegIK::LegExtendCapacity(as.root, kTipLegReach, cfg.verbose ? &legInfo : nullptr);
					const float cap = footCap + legCap;
					if (cfg.verbose && std::fabs(cap - a_state.actors[s].tiptoeCapLogged) > 0.5f) {
						a_state.actors[s].tiptoeCapLogged = cap;
						logger::info("thread {} actor {:08X}: tiptoe can rise {:.1f} = knees {:.1f} + ankles {:.1f};{}", a_state.threadID, as.formID, cap, legCap, footCap, legInfo);
					}
					if (cap <= 0.3f) {
						continue;
					}
					tipMax[s] = std::min(cfg.tiptoeMax * as.height, cap);
					mobZ[s] = cfg.tiptoeShare * mobBase[s];
					mobZ[t] = (1.0f - cfg.tiptoeShare) * mobBase[t];
					any = true;
				}
				if (any) {
					zFix = zFix0;
					passes();
				}
			}
			if (cfg.LegIKOn()) {
				for (size_t i = 0; i < n; ++i) {
					if (a_state.actors[i].grounded && legOn(i) && !isKneeler(i) && !takes(i)) {
						solved[i].z = std::max(solved[i].z, zPrior[i] - cfg.maxLegDrop * a_state.actors[i].height);
					}
				}
			}
		}
		// the lift out of a surface also applies without any rule (nothing else moves the actor)
		for (size_t i = 0; i < n; ++i) {
			const auto& a = a_state.actors[i];
			// (a seated actor lowered onto the seat has a negative lift: [Furniture] bSeatDrop)
			if (a.FixedCreature() || a.vrPinned || (a.lift <= 0.0f && !(a.lift < 0.0f && a.seated))) {
				continue;
			}
			if (takes(i)) {
				solved[i].z = std::max(solved[i].z, a.lift);
			} else if (a.lying) {
				solved[i].z = meet[i] > 0.0f ? std::clamp(solved[i].z, a.lift - meet[i], a.lift + meet[i]) : a.lift;
			} else if (a.kneeling) {
				solved[i].z = std::max(solved[i].z, a.lift - sinkCap[i]);
			} else if (rels.empty() || (a.grounded && (!cfg.LegIKOn() || a_state.NoLegs(i)))) {
				// standing on the furniture, or along with a lifted partner (bLiftPartners); with rules
				// and leg IK a standing actor already moves around its lift (zPrior)
				solved[i].z = std::max(solved[i].z, a.lift);
			}
		}
		for (size_t i = 0; i < n; ++i) {
			if (held(i)) {
				solved[i] = {};
			}
		}
		// fKneelSink: the drop asked for becomes the hips sat back toward the heels (the planted knees
		// keep the thigh length) plus a forward lean that brings the head back over the partner and
		// lowers it too: drop + lean drop = what the solve asked for
		for (size_t i = 0; i < n; ++i) {
			auto& a = a_state.actors[i];
			const float want = a.lift - solved[i].z;
			if (sinkCap[i] <= 0.0f || want <= 0.05f || held(i)) {
				continue;
			}
			// hips drop d + the lean's head drop for KneelBack(d) = want; both grow with d: bisection
			float lo = 0.0f, hi = want;
			for (int it = 0; it < 24; ++it) {
				const float mid = 0.5f * (lo + hi);
				if (mid + a.KneelLeanDrop(a.KneelBack(mid), kKneelSinkLean) < want) {
					lo = mid;
				} else {
					hi = mid;
				}
			}
			const float d = 0.5f * (lo + hi);
			const float back = a.KneelBack(d);
			solved[i].z = a.lift - d;
			solved[i].x += a.kneelDir.x * back;
			solved[i].y += a.kneelDir.y * back;
		}

		// --- 4. choose the target (realtime or stage average) ---
		// the stage clock stops while the game is paused (menus): the animation doesn't advance
		// then, so samples would measure the previous animation's pose (e.g. a scene picked from a
		// pausing menu: standing actors measured in the old missionary pose as lying/kneeling)
		if (!_gamePaused && !a_state.apart) {
			a_state.timer += a_delta;
		}
		++a_state.probeFrame;
		const bool sampling = cfg.mode == Mode::kStage && !_gamePaused && a_state.timer >= cfg.settleSeconds &&
		                      a_state.timer < cfg.settleSeconds + cfg.sampleSeconds;
		if (sampling) {
			// an actor whose pose class changes, or whose lift out of the furniture appears or goes,
			// during the sampling window was measured in a transition pose / before the surface was
			// known (the stage average then held a lifted partner half sunk): sample again
			std::string resample;
			for (size_t i = 0; i < n; ++i) {
				auto& a = a_state.actors[i];
				const int8_t cls = a.lying ? 1 : a.kneeling ? 2 : a.grounded ? 3 : 4;
				const bool liftFlip = (a.sampleLift > 0.5f) != (a.lift > 0.5f) && std::fabs(a.lift - a.sampleLift) > 1.0f;
				if (a_state.samples > 0 && (cls != a.sampleCls || liftFlip) && resample.empty()) {
					resample = cls != a.sampleCls ? std::format("actor {} changed pose class {} -> {}", i, a.sampleCls, cls) :
					                                std::format("actor {} lift {:.1f} -> {:.1f}", i, a.sampleLift, a.lift);
				}
				a.sampleCls = cls;
				a.sampleLift = a.lift;
			}
			if (!resample.empty() && a_state.resampled < 3) {
				++a_state.resampled;
				logger::info("thread {} node '{}': {} while sampling, sampling again ({}/3)", a_state.threadID, a_state.nodeID, resample, a_state.resampled);
				for (auto& x : a_state.actors) {
					x.sampleSum = {};
				}
				a_state.samples = 0;
				a_state.timer = cfg.settleSeconds;
			}
			bool finite = true;
			for (size_t i = 0; i < n; ++i) {
				if (!LegIK::Finite(solved[i])) {
					finite = false;
					if (auto& a = a_state.actors[i]; !a.nanLogged) {
						a.nanLogged = true;
						logger::warn("thread {} actor {:08X}: non-finite solved offset dropped (height {}, heel {})", a_state.threadID, a.formID,
							a.height, a.heelWorld.z);
					}
				}
			}
			if (finite) {  // a NaN sample would poison the whole stage average
				for (size_t i = 0; i < n; ++i) {
					a_state.actors[i].sampleSum += solved[i];
				}
				++a_state.samples;
			}
		}

		// One synchronized sample per second plus the end of stage sampling.
		const bool trace = anyBiped && cfg.verbose && !_gamePaused && a_delta > 0.0f &&
			(a_state.timer <= a_delta || std::floor(a_state.timer) > std::floor(a_state.timer - a_delta) ||
			(cfg.mode == Mode::kStage && !a_state.sampleLogged && a_state.timer >= cfg.settleSeconds + cfg.sampleSeconds));
		if (trace) {
			logger::info("biped thread={} node='{}' t={:.2f} mode={} samples={} rules={}", a_state.threadID, a_state.nodeID,
				a_state.timer, cfg.mode == Mode::kStage ? "stage" : "live", a_state.samples, rels.size());
			for (const auto& rel : rels)
				logger::info("biped rule [{}]-[{}] requestedZ={:.2f} weight={:.2f}", rel.a, rel.b, rel.r.z, rel.w);
		}
		const float alpha = cfg.smoothSeconds <= 0.0f ? 1.0f : 1.0f - std::exp(-a_delta / cfg.smoothSeconds);


		for (size_t i = 0; i < n; ++i) {
			auto& a = a_state.actors[i];

			RE::NiPoint3 target{};
			if (on) {
				const bool fromMemo = cfg.mode == Mode::kStage && !a_state.apart && a_state.memo && !a_state.sampleLogged && i < a_state.memo->offsets.size();
				if (fromMemo) {
					target = a_state.memo->offsets[i];  // (already scaled and capped when it was stored)
				} else if (cfg.mode == Mode::kRealtime || a_state.apart) {
					target = solved[i];  // (apart: no rules, only a lift out of the furniture)
				} else if (a_state.samples > 0) {
					target = a.sampleSum / static_cast<float>(a_state.samples);
				} else {
					target = a.currentWorld;  // keep the previous stage's offset until we have samples
				}
				if (!fromMemo && (cfg.mode == Mode::kRealtime || a_state.apart || a_state.samples > 0)) {
					target.x *= cfg.horizontalScale * cfg.strength;
					target.y *= cfg.horizontalScale * cfg.strength;
					target.z *= cfg.verticalScale * cfg.strength;
					const float len = target.Length();
					if (cfg.maxOffset > 0.0f && len > cfg.maxOffset) {
						target *= cfg.maxOffset / len;
					}
				}
			}

			a.currentWorld += (target - a.currentWorld) * alpha;
			if (a.vrPinned)
				a.currentWorld = {};
			if (!LegIK::Finite(a.currentWorld) || !std::isfinite(a.restoreLocal)) {
				// never write NaN/inf into the skeleton: it makes the whole body vanish
				if (!a.nanLogged) {
					a.nanLogged = true;
					logger::warn("thread {} actor {:08X}: non-finite offset dropped (target {}, heel restore {})", a_state.threadID, a.formID,
						Fmt(target), a.restoreLocal);
				}
				a.currentWorld = {};
				a.sampleSum = {};
				a.restoreLocal = 0.0f;
			}

			// --- 5. write into the "NPC" node (local space of its parent) ---
			// currentWorld is in solve space: on NST's stage, turn it into a world displacement first
			a.offsetWorld = stage.VecToWorld(a.currentWorld);
			const float ps = a.parent->world.scale > 0.0001f ? a.parent->world.scale : 1.0f;
			const auto toLocal = [&](const RE::NiPoint3& a_solve) { return (a.parent->world.rotate.Transpose() * stage.VecToWorld(a_solve)) / ps; };
			const auto local = toLocal(a.currentWorld);
			// what gets written also lifts the heels back; the leg IK only gets the alignment part, so
			// the feet end up on the floor at heel height instead of being planted where OStim sank them
			// (on NST's stage "up" is the stage's up)
			const auto restoreLocal = stage.ready ? toLocal((a.parent->world.rotate * RE::NiPoint3{ 0.0f, 0.0f, a.restoreLocal }) * ps) :
			                                        RE::NiPoint3{ 0.0f, 0.0f, a.restoreLocal };
			const auto writeLocal = local + restoreLocal;

			// Leave the skeleton completely alone when there is nothing to apply, so other skeleton
			// editors (Fabulous Poser etc.) aren't overwritten every frame. Remove our offset once
			// when it has faded out.
			const bool nothing = a.currentWorld.SqrLength() < 1e-4f && a.restoreLocal == 0.0f;
			if (a.currentWorld.SqrLength() < 1e-4f) {
				a.currentWorld = {};
			}
			if (a.placeVR) {
				if (a.written)
					Restore(a);
				if (!a.vrPlacement.Apply(nothing ? RE::NiPoint3{} : a.offsetWorld, a_state.threadID))
					a.currentWorld = {};
			} else if (stage.ready && !a.nstLost) {
				// NST owns the node: hand it our absolute share (zero releases it); never write it ourselves
				const RE::NiPoint3 share = nothing ? RE::NiPoint3{} : writeLocal;
				if (!LegIK::Finite(share)) {
					if (!a.nanLogged) {
						a.nanLogged = true;
						logger::warn("thread {} actor {:08X}: non-finite stage share not submitted", a_state.threadID, a.formID);
					}
				} else if ((!nothing || a.staged) && (!a.staged || !Near(share, a.appliedLocal, 0.0005f))) {
					uint32_t code = 0;
					const bool ok = nothing ? NST::Release(a.formID, stage.epoch, stage.revision, &code) : NST::Submit(a.formID, stage, share, &code);
					if (ok) {
						if (!a.staged && !nothing && cfg.verbose) {
							logger::info("thread {} actor {:08X}: offset handed to NSFW Scene Tilt's stage (code {})", a_state.threadID, a.formID, code);
						}
						a.staged = !nothing;
						a.stageEpoch = stage.epoch;
						a.stageRevision = stage.revision;
						a.appliedLocal = nothing ? RE::NiPoint3{} : share;
						a.stageRejectLogged = false;
						RE::NiUpdateData ud{};
						a.npcNode->Update(ud);
					} else if (!a.stageRejectLogged) {
						a.stageRejectLogged = true;
						logger::warn("thread {} actor {:08X}: NSFW Scene Tilt refused our offset {} (code {}); the actor keeps NST's placement", a_state.threadID,
							a.formID, Fmt(share), code);
					}
				}
			} else if (!nothing || a.written) {
				const auto node = a.writeNode ? a.writeNode.get() : a.npcNode.get();
				auto& t = node->local.translate;
				if (node == a.npcNode.get() && !a.vrPlayer) {
					if (!a.written) {
						a.npcBefore = t;
						a.foreignFrames = 0;
					} else if (!Near(t, a.lastWritten)) {
						++a.foreignFrames;
					} else {
						a.foreignFrames = 0;
					}
					const bool rootOK = !REL::Module::IsVR() && a.root && a.root->GetObjectByName(kNpcRootNode);
					if (cfg.writeNode == 0 && rootOK && a.foreignFrames >= kForeignFramesToSwitch) {
						// another mod rewrites the node every frame: put back the value it had before our
						// first write (drops whatever was baked in meanwhile) and use NPC Root from now on
						logger::warn("thread {} actor {:08X}: another mod rewrites the NPC node every frame (now {}, we wrote {}); NPC node put back to {} and "
						             "the offset goes into NPC Root for this actor from now on (mods reading the skeleton right after the animation, e.g. PPA, "
						             "may see it without the offset)",
							a_state.threadID, a.formID, Fmt(t), Fmt(a.lastWritten), Fmt(a.npcBefore));
						t = a.npcBefore;
						a.written = false;
						a.appliedLocal = {};
						a.writtenNodeLocal = {};
						a.foreignFrames = 0;
						_rootFallback.insert(a.formID);
						RE::NiUpdateData ud{};
						a.npcNode->Update(ud);
						continue;  // next frame picks NPC Root
					}
				}
				const RE::NiPoint3 base = (a.written && Near(t, a.lastWritten)) ? a.lastWritten - a.writtenNodeLocal : t;
				// writeLocal is in the NPC node's parent space; NPC Root sits below the NPC node
				RE::NiPoint3 nodeLocal = writeLocal;
				if (node != a.npcNode.get() && node->parent) {
					const float ns = node->parent->world.scale > 0.0001f ? node->parent->world.scale : 1.0f;
					nodeLocal = (node->parent->world.rotate.Transpose() * ((a.parent->world.rotate * writeLocal) * ps)) / ns;
				}
				if (nothing) {
					t = base;
					a.written = false;
					a.appliedLocal = {};
					a.writtenNodeLocal = {};
				} else if (!LegIK::Finite(base + nodeLocal)) {
					if (LegIK::Finite(base)) {
						t = base;
					}
					a.written = false;
					a.appliedLocal = {};
					a.writtenNodeLocal = {};
					if (!a.nanLogged) {
						a.nanLogged = true;
						logger::warn("thread {} actor {:08X}: non-finite NPC node translation not written", a_state.threadID, a.formID);
					}
				} else {
					t = base + nodeLocal;
					a.lastWritten = t;
					a.appliedLocal = writeLocal;
					a.writtenNodeLocal = nodeLocal;
					a.written = true;
				}
				RE::NiUpdateData ud{};
				a.npcNode->Update(ud);
			}

			// a kneeling actor lifted out of a surface takes the knees along: only the rise above the
			// lift bends the thighs (knees planted at the animated spot + lift)
			// a standing actor lifted onto the furniture top takes the feet along the same way: only the
			// offset below / above that height bends or straightens the knees
			const bool standing = !a.kneeling && !a.lying;
			const float standGoal = standing && a.grounded && !a.FixedCreature() && !a.vrPinned ? a.lift : 0.0f;
			a.standLift += (standGoal - a.standLift) * alpha;
			if (a.standLift < 0.05f) {
				a.standLift = 0.0f;
			}
			// [LegIK] fKneelSink: a kneeler below its lift sits back toward the heels, knees planted
			const bool kneelSinking = on && cfg.kneelLift && cfg.kneelSink > 0.0f && a.kneeling && !a.rig && a.kneelThigh > 0.0f && a.currentWorld.z < a.lift - 0.3f;
			a.kneelSinkOn = kneelSinking;
			const float liftPart = kneelSinking ? a.lift : a.kneeling ? std::clamp(a.currentWorld.z, 0.0f, a.lift) : standing ? a.standLift : 0.0f;
			const bool kneelIK = cfg.kneelLift && a.kneeling && (a.currentWorld.z - liftPart > 0.3f || kneelSinking);
			a.leanBackWorld = {};
			if (kneelSinking) {
				const float drop = a.lift - a.currentWorld.z;
				const float back = a.KneelBack(drop);
				a.leanBackWorld = stage.VecToWorld(a.kneelDir * back);
				if (std::fabs(drop - a.kneelSinkLogged) > 2.0f) {
					a.kneelSinkLogged = drop;
					logger::info("thread {} actor {:08X}: kneels {:.1f} lower for a mouth contact: hips {:.1f} back toward the heels (thighs {:.0f} deg from upright, limit {:.1f}), upper body leans forward",
						a_state.threadID, a.formID, drop, back, std::acos(std::clamp((a.kneelV0 - drop) / a.kneelThigh, -1.0f, 1.0f)) * 57.3f, a.kneelSinkMax);
				}
			} else if (a.kneelSinkLogged != 0.0f && std::fabs(a.currentWorld.z - a.lift) < 0.3f) {
				a.kneelSinkLogged = 0.0f;
			}
			const float zRel = a.currentWorld.z - (standing ? liftPart : 0.0f);
			const float raiseGoal = standing ? std::min(a.footRaiseTarget, a.lowered) : 0.0f;
			a.footRaise += (raiseGoal - a.footRaise) * alpha;
			if (a.footRaise < 0.05f) {
				a.footRaise = 0.0f;
			}
			// the feet go up by footRaise on top of what our own lowering asks for
			const float raise = standing ? std::min(a.footRaise, std::max(0.0f, cfg.maxLegDrop * a.height + std::min(zRel, 0.0f))) : 0.0f;
			// raised by the framework with air below the feet: they reach down by footDrop. Our own
			// lowering takes the feet down first (the knees bend less); the rest goes on tiptoe,
			// no further than fTiptoeMax all told
			const float dropGoal = standing && a.grounded && !a.creature && a.shoeHeel <= 0.5f ? a.footDropTarget : 0.0f;
			a.footDrop += (dropGoal - a.footDrop) * alpha;
			if (a.footDrop < 0.05f) {
				a.footDrop = 0.0f;
			}
			const float dropBend = zRel < 0.0f ? std::min(a.footDrop, -zRel) : 0.0f;
			const float dropTip = std::min(a.footDrop - dropBend, std::max(0.0f, cfg.tiptoeMax * a.height - std::max(a.currentWorld.z - a.standLift, 0.0f)));
			if (cfg.verbose && std::fabs(a.footDrop - a.footDropLogged) > 1.0f) {
				a.footDropLogged = a.footDrop;
				logger::info("thread {} actor {:08X}: feet reach down {:.1f} to the floor = knees bend less {:.1f} + tiptoe {:.1f} (floor under feet {:.1f}/{:.1f} below the actor's base, base {:.1f} above {})",
					a_state.threadID, a.formID, dropBend + dropTip, dropBend, dropTip, a.base.z - a.footBelow[0], a.base.z - a.footBelow[1], a.raised, stage.ready ? "the tilted stage's center" : "the lowest partner's");
			}
			// raised by straightening the knees (partner can't move): same leg IK, feet stay planted
			// (oral: beyond what the knees reach, the tiptoe step below does knees and ankles together)
			const bool kneesThenToes = a.kneeRise && a.oralTip && zRel > a.legRiseCap + 0.05f;
			// on a partner's lap the legs lie over the partner's: raised, they go along with the body.
			// Feet kept at their animated height stretched the knees and pushed the thighs into the
			// partner's (leg bones 3 apart instead of the animation's 11)
			const bool lapRise = standing && a.onLap && zRel > 0.0f;
			const bool kneeRiseIK = standing && a.kneeRise && !kneesThenToes && !lapRise && zRel > 0.3f;
			const bool standIK = standing && (zRel + dropBend < -0.3f || raise > 0.3f || kneeRiseIK);
			const float ikUp = liftPart + raise - dropBend;  // feet / knees go up by this with the body
			const auto ikLocal = ikUp != 0.0f ? toLocal(a.currentWorld - RE::NiPoint3{ 0.0f, 0.0f, ikUp }) : local;
			a.ikLift = kneelIK || standIK ? liftPart : 0.0f;
			bool legsMoved = false;  // the leg IK ran: hands on the own legs follow them (UpdateArms)
			a.footRaiseApplied = 0.0f;
			if (cfg.verbose && std::fabs(raise - a.footRaiseLogged) > 1.0f) {
				a.footRaiseLogged = raise;
				logger::info("thread {} actor {:08X}: feet raised {:.1f} onto the floor (floor under feet {:.1f}/{:.1f} above the actor's base, base {:.1f} below {})",
					a_state.threadID, a.formID, raise, a.footFloor[0] - a.base.z, a.footFloor[1] - a.base.z, a.lowered, stage.ready ? "the tilted stage's center" : "the highest partner's");
			}
			if (trace) {
				const char* reason = !on ? "inactive" : a.FixedCreature() ? "fixed-creature" :
					!cfg.LegIKOn() ? "IK-off" : a_state.NoLegs(i) ? "legs-disabled" :
					!a.grounded ? "lifted" : (a.vrPlayer && !cfg.vrMovePlayer) ? "VR-fixed" :
					kneelIK ? "kneel" : standIK ? "stand" : a.lying ? "lying" : "no-leg-correction";
				logger::info("biped [{}] {:08X} '{}' rig={} grounded={} kneeling={} lying={} support={:.2f} threshold={:.2f} held={} takes={} lift={:.2f} solvedZ={:.2f} targetZ={:.2f} bodyZ={:.2f} legZ={:.2f} legIK={}",
					i, a.formID, a.race, !!a.rig, a.grounded, a.kneeling, a.lying, a.supportHeight, cfg.groundedHeight * a.height,
					held(i), takes(i), a.lift, solved[i].z, target.z, a.currentWorld.z, a.currentWorld.z - ikUp, reason);
				if (a.rig)
					logger::info("biped {:08X} ankleZ={:.2f}/{:.2f} toeZ={:.2f}/{:.2f}", a.formID, a.ankleZ[0], a.ankleZ[1], a.toeZ[0], a.toeZ[1]);
			}
			if (on && cfg.LegIKOn() && !a_state.NoLegs(i) && a.grounded && (!a.vrPlayer || cfg.vrMovePlayer) && (kneelIK || standIK)) {
				a.footRaiseApplied = kneelIK ? 0.0f : raise - dropBend;
				if (!REL::Module::IsVR())
					SetIK(a.formID, ikLocal, kneelIK, a.rig);
				// apply right here too: this runs after the animation pose was written and before
				// rendering (the NPC translation written here is visible), so bending now shows up
				// if the animation didn't re-pose the legs since last frame (paused anim), our bend is
				// still there and must not be applied on top of itself
				bool stillBent = false;
				{
					std::scoped_lock ikLock(_ikLock);
					if (auto it = _ik.find(a.formID); it != _ik.end() && it->second.applied && it->second.calf) {
						const auto& m = it->second.calf->local.rotate;
						stillBent = true;
						for (int r = 0; r < 3 && stillBent; ++r) {
							for (int c = 0; c < 3; ++c) {
								if (std::fabs(m.entry[r][c] - it->second.calfLocal.entry[r][c]) > 1e-5f) {
									stillBent = false;
									break;
								}
							}
						}
					}
				}
				if (stillBent && !REL::Module::IsVR()) {
					if (trace) logger::info("biped {:08X} previous bend retained", a.formID);
					continue;  // (the hands' places on the own legs are kept too)
				}
				CaptureOwnLegTouch(a_state, i);
				legsMoved = true;
				std::string failInfo;
				// wider stance: only while lowered (not when the knees straighten to go up)
				LegIK::Spread spread;
				if (!kneelIK && !kneeRiseIK && !a.creature && !a.kneesDown && cfg.spreadShare > 0.0f) {
					spread.share = cfg.spreadShare;
					spread.maxAngle = cfg.spreadMaxAngle * 0.0174533f;
					spread.minDrop = cfg.spreadMinDrop * a.height;
					spread.footLevel = 8.0f * a.height;
					spread.clearance = 10.0f * a.height;
					spread.obstacleHeight = 15.0f * a.height;
					spread.prev = a.legSpread;
					spread.follow = std::clamp(alpha, 0.0f, 1.0f);
					static const std::array<RE::BSFixedString, 4> kLegBones{ "NPC L Foot [Lft ]", "NPC R Foot [Rft ]", "NPC L Calf [LClf]", "NPC R Calf [RClf]" };
					for (const auto& b : a_state.actors) {
						if (&b == &a || !b.root) {
							continue;
						}
						for (const auto& boneName : kLegBones) {
							if (const auto o = b.root->GetObjectByName(boneName); o && LegIK::Finite(o->world.translate)) {
								spread.obstacles.push_back(o->world.translate);
							}
						}
					}
				}
				if (REL::Module::IsVR()) {
					SetIK(a.formID, ikLocal, kneelIK, a.rig, &spread);
					std::scoped_lock ikLock(_ikLock);
					a.legSpread = _ik.at(a.formID).spread;
				} else {
					const auto r = LegIK::Apply(a.root, ikLocal, kneelIK ? LegIK::Mode::kKneel : LegIK::Mode::kStand, a.ikFailLogged ? nullptr : &failInfo,
						spread.share > 0.0f ? &spread : nullptr, a.rig ? &a.rig->legs : nullptr);
					a.legSpread = r.applied ? r.spread : 0.0f;
					if (cfg.verbose && std::fabs(a.legSpread - a.legSpreadLogged) > 1.0f) {
						a.legSpreadLogged = a.legSpread;
						static constexpr const char* kLimit[]{ "-", "stance angle", "partner's leg", "feet at different heights" };
						logger::info("thread {} actor {:08X}: feet spread {:.1f} outward each (wanted {:.1f}, limited by {}), lowered {:.1f}", a_state.threadID, a.formID,
							a.legSpread, r.spreadWanted, kLimit[std::clamp(r.spreadLimit, 0, 3)], -a.currentWorld.z);
					}
					std::scoped_lock ikLock(_ikLock);
					if (auto it = _ik.find(a.formID); it != _ik.end()) {
						it->second.applied = r.applied;
						it->second.footError = r.footError;
						it->second.spread = a.legSpread;
						it->second.calf.reset(r.calf);
						it->second.calfLocal = r.calfLocal;
					}
					if (r.applied && !_ikLogged) {
						_ikLogged = true;
						logger::info("leg IK applied for the first time (actor {:08X}, foot error {:.2f})", a.formID, r.footError);
					}
					if (!r.applied && !a.ikFailLogged) {
						a.ikFailLogged = true;
						logger::warn("leg IK could not use the leg bones of actor {:08X}: {}", a.formID, failInfo.empty() ? "too short / degenerate"s : failInfo);
					}
				}
			} else {
				ClearIK(a.formID);
				a.legSpread = 0.0f;
			}

			// tiptoe: a standing actor raised by the solve (kiss, or oral beyond the knees' reach), or by the
			// framework above the floor (dropTip), pitches its feet so the balls of the feet go back
			// onto the floor and the heels come up
			a.tiptoe = 0.0f;
			// (standing on the furniture: the lift onto its top is not a rise, the balls of the feet go onto
			// the top, not the floor below it - feet pitched 8 down into a modded bed's mattress)
			const float tipFloor = a.base.z + a.standLift;
			const float tipRise = std::max(a.currentWorld.z - a.standLift, 0.0f) + dropTip;
			if (on && cfg.LegIKOn() && !a_state.NoLegs(i) && cfg.tiptoeMax > 0.0f && standing && a.grounded && (!a.vrPlayer || cfg.vrMovePlayer) && !a.creature && !standIK && !lapRise &&
				tipRise > 0.3f) {
				bool still = a.tipWritten;
				for (size_t k = 0; k < 2 && still; ++k) {
					if (a.tipFoot[k]) {
						const auto& m = a.tipFoot[k]->local.rotate;
						for (int r = 0; r < 3 && still; ++r) {
							for (int c = 0; c < 3; ++c) {
								if (std::fabs(m.entry[r][c] - a.tipLocal[k].entry[r][c]) > 1e-5f) {
									still = false;
									break;
								}
							}
						}
					}
				}
				a.tiptoe = tipRise;
				legsMoved = still;  // paused animation: the pose and the hands' places from before
				if (!still) {
					// the knees straighten for what the ankles can't carry: the ankles end up
					// footPart above where the animation put them, then the feet pitch by footPart
					const float rise = tipRise;
					const float footCap = std::max(0.0f, LegIK::TiptoeCapacity(a.root, rise, tipFloor, 4.0f * a.height, kTipMinPitch, kTipFootLift * a.height));
					// oral: knees first, so the feet stay flat until the knees are straight (no jump
					// when the rise crosses what the knees alone can do)
					const float footPart = std::min(kneesThenToes ? std::max(0.0f, rise - a.legRiseCap) : rise, footCap);
					const float legPart = rise - footPart;
					float legErr = 0.0f;
					if (legPart > 0.05f) {
						CaptureOwnLegTouch(a_state, i);
						legsMoved = true;
						const auto r = LegIK::Apply(a.root, toLocal(RE::NiPoint3{ 0.0f, 0.0f, legPart }), LegIK::Mode::kStand);
						legErr = r.footError;
					}
					// ball of the foot on the floor = within 4 units (x scale) of the base
					const auto t = LegIK::Tiptoe(a.root, footPart, 50.0f * 0.0174533f, tipFloor, 4.0f * a.height, kTipMinPitch);
					a.tipWritten = t.angle > 0.0f;
					for (size_t k = 0; k < 2; ++k) {
						a.tipFoot[k].reset(t.foot[k]);
						a.tipLocal[k] = t.footLocal[k];
					}
					if (cfg.verbose && std::fabs(tipRise - a.tiptoeLogged) > 1.0f) {
						a.tiptoeLogged = tipRise;
						logger::info("thread {} actor {:08X}: on tiptoe {:.1f} = knees {:.1f} (foot error {:.2f}) + ankles {:.1f}, feet pitched L {:.0f} / R {:.0f} deg (animated ankle->ball {:.0f} / {:.0f} deg, ball above floor {:.1f} / {:.1f})",
							a_state.threadID, a.formID, rise, legPart, legErr, footPart, t.applied[0], t.applied[1], t.pitch0[0], t.pitch0[1], t.ball[0], t.ball[1]);
					}
				}
			} else {
				a.tipWritten = false;
				a.tiptoeLogged = 0.0f;
			}
			if (!legsMoved) {
				for (auto& arm : a.arms) {
					arm.ownBone.reset();
				}
			}
		}

		// neck before arms: hands that touch the partner's head then follow the turned head
		UpdateManualMoves(a_state);  // (before the necks: they use the manual moves too)
		UpdateNecks(a_state, a_delta);
		UpdateArms(a_state, a_delta);

		if (!a_state.vrPlacementLogged && a_state.timer >= cfg.settleSeconds + cfg.sampleSeconds) {
			a_state.vrPlacementLogged = true;
			for (const auto& a : a_state.actors) {
				if (a.placeVR) {
					a.vrPlacement.Log("settled");
					const auto actor = a.handle.get();
					logger::info("thread {} node '{}': VRIK world correction={} actorHeading(rad)={:.3f} skeletonBase={}",
						a_state.threadID, a_state.nodeID, Fmt(a.offsetWorld), actor ? actor->GetAngleZ() : 0.0f, Fmt(a.base));
				}
			}
		}

		if (cfg.mode == Mode::kStage && !a_state.sampleLogged && a_state.timer >= cfg.settleSeconds + cfg.sampleSeconds) {
			a_state.sampleLogged = true;
			// remember the stage's result for the next time it is entered (StageMemo)
			if (a_state.samples > 0 && !a_state.apart) {
				ThreadState::StageMemo m;
				for (const auto& a : a_state.actors) {
					auto t = a.sampleSum / static_cast<float>(a_state.samples);
					t.x *= cfg.horizontalScale * cfg.strength;
					t.y *= cfg.horizontalScale * cfg.strength;
					t.z *= cfg.verticalScale * cfg.strength;
					if (const float len = t.Length(); cfg.maxOffset > 0.0f && len > cfg.maxOffset) {
						t *= cfg.maxOffset / len;
					}
					m.ids.push_back(a.formID);
					m.offsets.push_back(LegIK::Finite(t) ? t : RE::NiPoint3{});
				}
				a_state.memo = nullptr;
				a_state.stageMemo[a_state.nodeID] = std::move(m);
			}
			std::string s;
			for (size_t i = 0; i < n; ++i) {
				const auto& a = a_state.actors[i];
				const auto avg = a_state.samples ? a.sampleSum / static_cast<float>(a_state.samples) : RE::NiPoint3{};
				if (a.FixedCreature()) {
					s += std::format(" [{}] creature '{}' scale={:.3f} h={:.3f} (reference, not moved)", i, a.race, a.measuredHeight, a.height);
					continue;
				}
				if (a.rig)
					s += std::format(" biped '{}' ankle={:.1f}/{:.1f} toe={:.1f}/{:.1f} support={:.1f} threshold={:.1f}", a.race,
						a.ankleZ[0], a.ankleZ[1], a.toeZ[0], a.toeZ[1], a.supportHeight, cfg.groundedHeight * a.height);
				if (std::fabs(a.sceneScale - 1.0f) > 0.001f) {
					s += std::format(" [{}] scene scale={:.3f}", i, a.sceneScale);
				}
				s += std::format(" [{}] h={:.3f} heel={:.1f} shoes={:.1f} restored={:.1f}{} offset={}", i, a.height, a.heelWorld.z, a.shoeHeel, a.restoreLocal, a.seated ? " seated" : a.lying ? " lying" : a.grounded ? (a.kneeling ? " kneeling" : " grounded") : " lifted", Fmt(avg));
				if (a.poseForced) {
					s += " (pose set by hand)";
				}
				if (a.tiptoe > 0.05f) {
					s += std::format(" tiptoe {:.1f}", a.tiptoe);
				}
				if (a.leanBackWorld.SqrLength() > 0.09f) {
					s += std::format(" kneels back {:.1f} lean {:.0f} deg", a.leanBackWorld.Length(), a.lean.angle * 57.3f);
				}
				if (a.footRaise > 0.05f) {
					s += std::format(" feet raised onto the floor {:.1f}", a.footRaise);
				}
				if (a.footDrop > 0.05f) {
					s += std::format(" feet reach down to the floor {:.1f}", a.footDrop);
				}
				if (a.probed) {
					s += std::format(" lift={:.1f}{} ({})", a.lift, a.liftShared > 0.05f ? std::format(" (from partner {:+.1f})", a.liftShared) : ""s, a.heights);
				}
			}
			logger::info("thread {} node '{}' settled ({} samples, {} rules):{}{}", a_state.threadID, a_state.nodeID, a_state.samples, rels.size(), s,
				a_state.off ? " [no correction in this scene (manual override): measured only, not applied]" : "");
			if (stage.ready) {
				// is "stage space = the untilted scene" true? feet should sit near the actor's base there
				std::string g;
				for (size_t i = 0; i < n; ++i) {
					const auto& a = a_state.actors[i];
					const auto lf = a.root ? a.root->GetObjectByName(a.Bones().Support(0)) : nullptr;
					const auto rf = a.root ? a.root->GetObjectByName(a.Bones().Support(1)) : nullptr;
					const float base = a.root ? a.base.z : 0.0f;
					g += std::format(" [{}] base={:.1f} feet(stage-base)={:+.1f}/{:+.1f} feet(world-base)={:+.1f}/{:+.1f} baseline={} share={}", i, base,
						lf ? SP(lf).z - base : 0.0f, rf ? SP(rf).z - base : 0.0f, lf ? lf->world.translate.z - base : 0.0f, rf ? rf->world.translate.z - base : 0.0f,
						i < stage.baseline.size() ? Fmt(stage.baseline[i]) : "-"s, a.staged ? Fmt(a.appliedLocal) : "-"s);
				}
				logger::info("thread {} on NSFW Scene Tilt's stage (epoch {}, revision {}, tilt {:.1f} deg, pivot {}):{}", a_state.threadID, stage.epoch,
					stage.revision, std::acos(std::clamp(stage.rot.entry[2][2], -1.0f, 1.0f)) * 57.2958f, Fmt(stage.pivot), g);
			}
			if (std::ranges::any_of(a_state.actors, [](const ActorState& a) { return a.probed; })) {
				// surface under each probed bone, relative to the scene base (root), and what was hit
				static constexpr std::array<const char*, 6> kNames{ "Lfoot", "Rfoot", "Lknee", "Rknee", "pelvis", "chest" };
				std::string ps;
				for (size_t i = 0; i < n; ++i) {
					const auto& a = a_state.actors[i];
					if (!a.probed) {
						continue;
					}
					ps += std::format(" [{}]", i);
					const float base = a.base.z;
					for (size_t k = 0; k < a.surface.size(); ++k) {
						ps += std::isnan(a.surface[k]) ? std::format(" {}=-", kNames[k]) : std::format(" {}={:+.1f}({})", kNames[k], a.surface[k] - base, a.surfaceRef[k]);
						if (!std::isnan(a.surfaceBelow[k])) {
							ps += std::format("->below {:+.1f}({})", a.surfaceBelow[k] - base, a.surfaceBelowRef[k]);
						}
					}
				}
				logger::info("thread {} node '{}' surfaces:{}", a_state.threadID, a_state.nodeID, ps);
			}
			if (!a_state.picked.empty() || std::ranges::any_of(a_state.constraints, [](const Constraint& c) { return c.group >= 0; })) {
				logger::info("thread {} node '{}' candidates in use:{}{}{}", a_state.threadID, a_state.nodeID, a_state.picked.empty() ? " (none)"s : a_state.picked,
					a_state.pickNotes.empty() ? "" : "; not used / notes:", a_state.pickNotes);
			}
			if (anyCreature) {
				// which bones the rules used, and where creature bones sit in the creature's own frame
				// (to tune creature bone lists and the measured-height mode)
				auto where = [](const ActorState& st, RE::NiAVObject* b) -> std::string {
					if (!b) {
						return "-";
					}
					if (!st.creature) {
						return std::format("'{}'", b->name.c_str());
					}
					const float sc = st.root->world.scale > 0.0001f ? st.root->world.scale : 1.0f;
					const auto p = (st.root->world.rotate.Transpose() * (b->world.translate - st.root->world.translate)) / sc;
					return std::format("'{}'{}", b->name.c_str(), Fmt(p));
				};
				std::string rs;
				for (const auto& c : a_state.constraints) {
					auto& A = a_state.actors[c.a];
					auto& B = a_state.actors[c.b];
					rs += std::format(" {}[{}:{}={} -> {}:{}={}]", c.action, c.a, c.anchorA, where(A, FindBone(A, c.anchorA, _anchors)), c.b, c.anchorB,
						where(B, FindBone(B, c.anchorB, _anchors)));
				}
				for (size_t i = 0; i < n; ++i) {
					const auto& a = a_state.actors[i];
					for (size_t k = 0; k < 2; ++k) {
						if (a.arms[k].weight > 0.0f && a.arms[k].targetBone) {
							rs += std::format(" {}{}hand->{}('{}', err={:.1f})", i, k ? "R" : "L", a.arms[k].target, a.arms[k].targetBone->name.c_str(), a.arms[k].lastError);
						}
					}
				}
				logger::info("thread {} node '{}' creature scene bones:{}", a_state.threadID, a_state.nodeID, rs.empty() ? " (no rules)"s : rs);
			}
		}

		// diagnostic: does the (PPA-bent) shaft run through the partner's canal in the pose we leave
		// for rendering? distance from VaginaDeep1 to the Genitals01..06 polyline, plus PPA's own view
		if (cfg.verbose && PPA::Loaded()) {
			a_state.ppaProbeTimer += a_delta;
			if (a_state.ppaProbeTimer >= 1.0f) {
				a_state.ppaProbeTimer = 0.0f;
				static const RE::BSFixedString kGen[] = { "NPC Genitals01 [Gen01]", "NPC Genitals02 [Gen02]", "NPC Genitals03 [Gen03]", "NPC Genitals04 [Gen04]",
					"NPC Genitals05 [Gen05]", "NPC Genitals06 [Gen06]" };
				static const RE::BSFixedString kCanal{ "VaginaDeep1" };
				std::string s;
				for (size_t i = 0; i < n; ++i) {
					const auto& P = a_state.actors[i];
					if (!P.root) {
						continue;
					}
					std::vector<RE::NiPoint3> shaft;
					for (const auto& nm : kGen) {
						if (const auto b = P.root->GetObjectByName(nm)) {
							shaft.push_back(b->world.translate);
						}
					}
					if (shaft.size() < 2) {
						continue;
					}
					for (size_t j = 0; j < n; ++j) {
						const auto& R2 = a_state.actors[j];
						const auto canal = (j != i && R2.root) ? R2.root->GetObjectByName(kCanal) : nullptr;
						if (!canal) {
							continue;
						}
						const auto c = canal->world.translate;
						float best = 1e9f;
						for (size_t k = 0; k + 1 < shaft.size(); ++k) {
							const auto ab = shaft[k + 1] - shaft[k];
							const float len2 = ab.SqrLength();
							const float t = len2 > 1e-6f ? std::clamp((c - shaft[k]).Dot(ab) / len2, 0.0f, 1.0f) : 0.0f;
							best = std::min(best, (shaft[k] + ab * t - c).Length());
						}
						std::string site = "-";
						float depth = 0.0f;
						const bool ppa = PPA::ContactOf(P.handle, &site, &depth);
						s += std::format(" [{}->{}] shaft-to-canal={:.1f} tip-to-canal={:.1f} PPA={}{}", i, j, best, (shaft.back() - c).Length(), site,
							ppa ? std::format(" depth={:.1f}", depth) : ""s);
					}
				}
				// oral: where the shaft meets the partner's face, in the head's local space relative to
				// the mouth (magic node): "chin" / "throat" reports need the side the shaft passes on
				for (size_t i = 0; i < n; ++i) {
					const auto& P = a_state.actors[i];
					std::vector<RE::NiPoint3> shaft;
					for (const auto& nm : kGen) {
						if (const auto b = P.root ? P.root->GetObjectByName(nm) : nullptr) {
							shaft.push_back(b->world.translate);
						}
					}
					if (shaft.size() < 2) {
						continue;
					}
					for (size_t j = 0; j < n; ++j) {
						const auto& H = a_state.actors[j];
						const auto head = (j != i && H.root) ? H.root->GetObjectByName("NPC Head [Head]") : nullptr;
						const auto mag = (j != i && H.root) ? H.root->GetObjectByName("NPC Head MagicNode [Hmag]") : nullptr;
						if (!head || !mag) {
							continue;
						}
						const auto m = mag->world.translate;
						float best = 1e9f;
						RE::NiPoint3 closest = shaft[0];
						for (size_t k = 0; k + 1 < shaft.size(); ++k) {
							const auto ab = shaft[k + 1] - shaft[k];
							const float len2 = ab.SqrLength();
							const float t = len2 > 1e-6f ? std::clamp((m - shaft[k]).Dot(ab) / len2, 0.0f, 1.0f) : 0.0f;
							const auto q = shaft[k] + ab * t;
							if ((q - m).Length() < best) {
								best = (q - m).Length();
								closest = q;
							}
						}
						if (best > 25.0f) {
							continue;
						}
						const float hs = head->world.scale > 0.0001f ? head->world.scale : 1.0f;
						auto local = [&](const RE::NiPoint3& p) { return (head->world.rotate.Transpose() * (p - head->world.translate)) / hs; };
						s += std::format(" [{}->{} mouth] shaft-to-mouth={:.1f} head-local: mouth={} nearest={} tip={} base={}", i, j, best,
							Fmt(local(m)), Fmt(local(closest)), Fmt(local(shaft.back())), Fmt(local(shaft.front())));
					}
				}
				// her canal bones in her pelvis' local space: physics (CBPC/softbody) pushing them away
				// from the rest pose shows as a jump that stays

				static const std::pair<RE::BSFixedString, const char*> kCanalBones[] = { { "VaginaB1", "B1" }, { "VaginaDeep1", "Deep1" }, { "VaginaDeep2", "Deep2" },
					{ "VaginaDF03", "DF03" }, { "VaginaDB03", "DB03" } };
				for (size_t j = 0; j < n; ++j) {
					const auto& R2 = a_state.actors[j];
					const auto pel = R2.root ? R2.root->GetObjectByName(R2.Bones().pelvis) : nullptr;
					if (!pel || !R2.root->GetObjectByName(kCanal)) {
						continue;
					}
					const float ws = pel->world.scale > 0.0001f ? pel->world.scale : 1.0f;
					s += std::format(" canal[{}] (pelvis-local):", j);
					for (const auto& [nm, label] : kCanalBones) {
						if (const auto b = R2.root->GetObjectByName(nm)) {
							const auto l = (pel->world.rotate.Transpose() * (b->world.translate - pel->world.translate)) / ws;
							s += std::format(" {}={}", label, Fmt(l));
						}
					}
				}
				if (!s.empty()) {
					const auto* w = a_state.actors.empty() ? nullptr : a_state.actors[0].writeNode.get();
					logger::info("thread {} node '{}' contact (writeNode={}):{}", a_state.threadID, a_state.nodeID,
						w ? w->name.c_str() : "-", s);
				}
			}
		}

		if (cfg.verbose) {
			a_state.verboseTimer += a_delta;
			if (a_state.verboseTimer >= 1.0f) {
				a_state.verboseTimer = 0.0f;
				std::string s;
				for (size_t i = 0; i < n; ++i) {
					const auto& a = a_state.actors[i];
					s += std::format(" [{}] h={:.3f} support={:.1f}{} lift={:.1f} solved={} applied={}", i, a.height, a.supportHeight, a.seated ? " seated"s : a.lying ? " lying"s : a.grounded ? (a.kneeling ? std::format(" kneeling(rise<={:.1f})", a.kneelRiseMax) : a.kneeRise ? (a.onLap ? " on lap(legs along)"s : " grounded(knee rise)"s) : " grounded"s) : " lifted"s, a.lift, Fmt(solved[i]), Fmt(a.currentWorld));
					for (size_t k = 0; k < 2; ++k) {
						if (a.arms[k].weight > 0.0f) {
							s += std::format(" {}hand->{}(w={:.2f} shift={} gap={} err={:.1f})", k ? "R" : "L", a.arms[k].target, a.arms[k].weight,
								Fmt(a.arms[k].delta), Fmt(a.arms[k].gap), a.arms[k].lastError);
							s += std::format("[swivel={:.0f} wrist={:.0f} twist={:.0f} lean={:.0f}]", a.arms[k].swivel * 57.3f, a.arms[k].wristBend * 57.3f,
								a.arms[k].wristTwist * 57.3f, a.spine.angle * 57.3f);
						}
					}
					if (a.lying && !std::isnan(a.neck.torsoRise)) {
						s += std::format(" torso={:.1f} face={:+.2f} head={:.1f}", a.neck.torsoRise, a.neck.faceZ, a.neck.headHeight);
					}
					if (a.neck.weight > 0.0f) {
						s += std::format(" neck->{}(w={:.2f} shift={} gap={} turn={:.0f} err={:.1f})", a.neck.target, a.neck.weight, Fmt(a.neck.delta),
							Fmt(a.neck.gap), a.neck.angle * 57.3f, a.neck.lastError);
					}
					{
						std::scoped_lock ikLock(_ikLock);
						if (auto it = _ik.find(a.formID); it != _ik.end()) {
							s += std::format(" IK(applied={} footErr={:.2f} survived={}/{})", it->second.applied, it->second.footError,
								it->second.persisted, it->second.persisted + it->second.overwritten);
						}
					}
					if (const auto ref = a.handle.get()) {
						s += std::format(" skel[{}; ours: written={} last={} share={}]", SkeletonDiag(ref.get(), a.root), a.written, Fmt(a.lastWritten), Fmt(a.appliedLocal));
					}
				}
				logger::info("thread {} t={:.1f}s rules={}:{}", a_state.threadID, a_state.timer, rels.size(), s);
			}
		}
		return true;
	}
}
