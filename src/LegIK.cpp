#include "LegIK.h"
#include "Skeleton.h"

namespace OAA::LegIK
{
	namespace
	{
		std::atomic<uint32_t> g_rejected{ 0 };
	}

	bool Finite(const RE::NiPoint3& a_v)
	{
		return std::isfinite(a_v.x) && std::isfinite(a_v.y) && std::isfinite(a_v.z);
	}

	bool Finite(const RE::NiMatrix3& a_m)
	{
		for (int r = 0; r < 3; ++r) {
			for (int c = 0; c < 3; ++c) {
				if (!std::isfinite(a_m.entry[r][c])) {
					return false;
				}
			}
		}
		return true;
	}

	uint32_t TakeRejected()
	{
		return g_rejected.exchange(0, std::memory_order_relaxed);
	}

	namespace
	{

		const std::array<LegNames, 2> kLegs{ LegNames{ "NPC L Thigh [LThg]", "NPC L Calf [LClf]", "NPC L Foot [Lft ]", "NPC L Toe0 [LToe]" },
			LegNames{ "NPC R Thigh [RThg]", "NPC R Calf [RClf]", "NPC R Foot [Rft ]", "NPC R Toe0 [RToe]" } };

		float Len(const RE::NiPoint3& v) { return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z); }

		RE::NiPoint3 Norm(const RE::NiPoint3& v)
		{
			const float l = Len(v);
			return l > 1e-6f ? v / l : RE::NiPoint3{};
		}

		// rotation that turns direction a_from into direction a_to (Rodrigues)
		RE::NiMatrix3 RotBetween(const RE::NiPoint3& a_from, const RE::NiPoint3& a_to)
		{
			const auto f = Norm(a_from);
			const auto t = Norm(a_to);
			auto axis = f.Cross(t);
			const float s = Len(axis);
			const float c = std::clamp(f.Dot(t), -1.0f, 1.0f);
			RE::NiMatrix3 r;  // identity
			if (s < 1e-6f) {
				return r;
			}
			axis = axis / s;
			const float k[3]{ axis.x, axis.y, axis.z };
			const float K[3][3]{ { 0, -k[2], k[1] }, { k[2], 0, -k[0] }, { -k[1], k[0], 0 } };
			for (int i = 0; i < 3; ++i) {
				for (int j = 0; j < 3; ++j) {
					r.entry[i][j] = (i == j ? c : 0.0f) + (1.0f - c) * k[i] * k[j] + s * K[i][j];
				}
			}
			return r;
		}

		bool IsAncestor(RE::NiAVObject* a_ancestor, RE::NiAVObject* a_node)
		{
			for (RE::NiAVObject* n = a_node ? a_node->parent : nullptr; n; n = n->parent) {
				if (n == a_ancestor) {
					return true;
				}
			}
			return false;
		}

		// give a_node the world rotation a_worldRot (keeping its position), then refresh its subtree
		void SetWorldRotation(RE::NiAVObject* a_node, const RE::NiMatrix3& a_worldRot)
		{
			const auto local = a_node->parent->world.rotate.Transpose() * a_worldRot;
			if (!Finite(local)) {
				g_rejected.fetch_add(1, std::memory_order_relaxed);  // keep the animated rotation
				return;
			}
			a_node->local.rotate = local;
			RE::NiUpdateData ud{};
			a_node->Update(ud);
		}

		struct Quat
		{
			float w, x, y, z;
		};

		Quat QuatFrom(const RE::NiMatrix3& m)
		{
			const auto& e = m.entry;
			const float tr = e[0][0] + e[1][1] + e[2][2];
			Quat q{};
			if (tr > 0.0f) {
				const float s = std::sqrt(tr + 1.0f) * 2.0f;
				q = { 0.25f * s, (e[2][1] - e[1][2]) / s, (e[0][2] - e[2][0]) / s, (e[1][0] - e[0][1]) / s };
			} else if (e[0][0] > e[1][1] && e[0][0] > e[2][2]) {
				const float s = std::sqrt(1.0f + e[0][0] - e[1][1] - e[2][2]) * 2.0f;
				q = { (e[2][1] - e[1][2]) / s, 0.25f * s, (e[0][1] + e[1][0]) / s, (e[0][2] + e[2][0]) / s };
			} else if (e[1][1] > e[2][2]) {
				const float s = std::sqrt(1.0f + e[1][1] - e[0][0] - e[2][2]) * 2.0f;
				q = { (e[0][2] - e[2][0]) / s, (e[0][1] + e[1][0]) / s, 0.25f * s, (e[1][2] + e[2][1]) / s };
			} else {
				const float s = std::sqrt(1.0f + e[2][2] - e[0][0] - e[1][1]) * 2.0f;
				q = { (e[1][0] - e[0][1]) / s, (e[0][2] + e[2][0]) / s, (e[1][2] + e[2][1]) / s, 0.25f * s };
			}
			if (q.w < 0.0f) {
				q = { -q.w, -q.x, -q.y, -q.z };
			}
			return q;
		}

		Quat Conj(const Quat& a) { return { a.w, -a.x, -a.y, -a.z }; }

		Quat Mul(const Quat& a, const Quat& b)
		{
			return { a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z, a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
				a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x, a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w };
		}

		float AngleOf(const Quat& a) { return 2.0f * std::acos(std::clamp(std::fabs(a.w), 0.0f, 1.0f)); }

		RE::NiMatrix3 ScaledRotation(const Quat& a, float a_angle)
		{
			RE::NiMatrix3 r;
			r.entry[0][0] = r.entry[1][1] = r.entry[2][2] = 1.0f;
			r.entry[0][1] = r.entry[0][2] = r.entry[1][0] = r.entry[1][2] = r.entry[2][0] = r.entry[2][1] = 0.0f;
			const float s = std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z);
			if (s < 1e-6f || !std::isfinite(a_angle) || std::fabs(a_angle) < 1e-5f) {
				return r;
			}
			const float sign = a.w < 0.0f ? -1.0f : 1.0f;
			const float k[3]{ sign * a.x / s, sign * a.y / s, sign * a.z / s };
			const float c = std::cos(a_angle), sn = std::sin(a_angle);
			const float K[3][3]{ { 0, -k[2], k[1] }, { k[2], 0, -k[0] }, { -k[1], k[0], 0 } };
			for (int i = 0; i < 3; ++i) {
				for (int j = 0; j < 3; ++j) {
					r.entry[i][j] = (i == j ? c : 0.0f) + (1.0f - c) * k[i] * k[j] + sn * K[i][j];
				}
			}
			return r;
		}

		std::string Chain(RE::NiAVObject* a_node)
		{
			std::string s;
			int i = 0;
			for (RE::NiAVObject* n = a_node; n && i < 6; n = n->parent, ++i) {
				s += std::format("{}'{}'", i ? " <- " : "", n->name.c_str());
			}
			return s;
		}
	}

	namespace
	{
		RE::NiPoint3 Flat(const RE::NiPoint3& v) { return { v.x, v.y, 0.0f }; }

		// common outward foot shift for both legs (see Spread); a_side[leg] receives the outward direction
		float SolveSpread(const LegPair& legs, RE::NiAVObject* a_root, const RE::NiPoint3& a_offsetWorld, const Spread& a_cfg, std::array<RE::NiPoint3, 2>& a_side, Result& a_result)
		{
			std::array<RE::NiPoint3, 2> H{}, F{};
			std::array<float, 2> L{};
			for (size_t leg = 0; leg < legs.size(); ++leg) {
				const auto thigh = a_root->GetObjectByName(legs[leg].thigh);
				const auto calf = a_root->GetObjectByName(legs[leg].calf);
				const auto foot = a_root->GetObjectByName(legs[leg].foot);
				if (!thigh || !calf || !foot || !IsAncestor(thigh, calf) || !IsAncestor(calf, foot)) {
					return 0.0f;
				}
				H[leg] = thigh->world.translate;
				F[leg] = foot->world.translate;
				L[leg] = Len(calf->world.translate - H[leg]) + Len(F[leg] - calf->world.translate);
			}
			const auto across = Flat(H[0] - H[1]);  // right hip -> left hip
			if (Len(across) < 1.0f) {
				return 0.0f;
			}
			a_side[0] = Norm(across);
			a_side[1] = a_side[0] * -1.0f;
			if (a_cfg.follow <= 0.0f) {
				return std::max(0.0f, a_cfg.prev);  // re-bend with last frame's value
			}


			float wanted = 1e9f, s = 1e9f;
			int limit = 0;
			if (std::fabs(F[0].z - F[1].z) > a_cfg.footLevel) {
				wanted = s = 0.0f;
				limit = 3;
			} else {
				const float tanMax = std::tan(std::clamp(a_cfg.maxAngle, 0.0f, 1.2f));
				for (size_t leg = 0; leg < 2; ++leg) {
					const auto T = F[leg] - a_offsetWorld;
					const auto HT = T - H[leg];
					const float d0 = Len(HT);
					const float dA = Len(F[leg] - H[leg]);
					const float vertical = H[leg].z - T.z;
					const float shorten = dA - d0 - a_cfg.minDrop;  // what the knees would bend beyond minDrop
					if (shorten <= 0.0f || vertical < 0.25f * L[leg]) {
						wanted = s = 0.0f;
						break;
					}
					// target hip -> foot length: the knees keep (1 - share) of the shortening
					const float d1 = std::min(d0 + a_cfg.share * shorten, L[leg] - 0.01f);
					const float c = HT.Dot(a_side[leg]);  // the foot's outward position seen from the hip
					const float need = -c + std::sqrt(std::max(0.0f, c * c + d1 * d1 - d0 * d0));
					const float cap = std::max(0.0f, tanMax * vertical - c);
					wanted = std::min(wanted, need);
					if (cap < need && cap < s) {
						limit = 1;
					}
					s = std::min(s, std::min(need, cap));
				}
			}
			if (!(s < 1e8f) || !std::isfinite(s)) {
				s = wanted = 0.0f;
			}
			// partners' legs: never move a foot onto them
			for (int i = 0; i < 10 && s > 0.3f; ++i) {
				bool blocked = false;
				for (size_t leg = 0; leg < 2 && !blocked; ++leg) {
					const auto T = F[leg] - a_offsetWorld;
					const auto T1 = T + a_side[leg] * s;
					for (const auto& o : a_cfg.obstacles) {
						if (o.z - T.z > a_cfg.obstacleHeight) {
							continue;  // above the feet (a carried partner's legs)
						}
						const float d1 = Len(Flat(T1 - o));
						if (d1 < a_cfg.clearance && d1 < Len(Flat(T - o)) - 0.01f) {
							blocked = true;
							break;
						}
					}
				}
				if (!blocked) {
					break;
				}
				s *= 0.7f;
				limit = 2;
				if (i == 9) {
					s = 0.0f;
				}
			}
			if (s <= 0.3f) {
				s = 0.0f;
			}
			const float prev = std::max(0.0f, a_cfg.prev);
			// shrinking follows 3x faster: a spread lagging behind a shrinking lowering stretches the
			// legs (an instant per-frame cap instead kept the spread near 0 in game)
			s = prev + (s - prev) * std::clamp(a_cfg.follow * (s < prev ? 3.0f : 1.0f), 0.0f, 1.0f);
			a_result.spreadWanted = wanted;
			a_result.spreadLimit = limit;
			return s < 0.05f ? 0.0f : s;
		}
	}

	const LegPair& DefaultLegs() { return kLegs; }

	Result Apply(RE::NiAVObject* a_root, const RE::NiPoint3& a_offsetLocal, Mode a_mode, std::string* a_failInfo, const Spread* a_spread, const LegPair* a_legs)
	{
		const auto& legs = a_legs ? *a_legs : kLegs;
		Result result;
		if (!a_root) {
			return result;
		}
		const auto npc = FindNpcNode(a_root);
		if (!npc || !npc->parent) {
			return result;
		}
		// world transforms are current: the caller refreshed the NPC subtree after moving it
		const auto& parentW = npc->parent->world;
		const auto offsetWorld = (parentW.rotate * a_offsetLocal) * parentW.scale;
		if (!Finite(offsetWorld)) {
			g_rejected.fetch_add(1, std::memory_order_relaxed);
			return result;
		}
		const auto forward = a_root->world.rotate * RE::NiPoint3{ 0.0f, 1.0f, 0.0f };

		std::array<RE::NiPoint3, 2> side{};
		float spread = 0.0f;
		if (a_spread && a_mode == Mode::kStand && a_spread->share > 0.0f) {
			spread = SolveSpread(legs, a_root, offsetWorld, *a_spread, side, result);
			if (!std::isfinite(spread)) {
				spread = 0.0f;
			}
		}
		result.spread = spread;

		for (size_t leg = 0; leg < legs.size(); ++leg) {
			const auto thigh = a_root->GetObjectByName(legs[leg].thigh);
			const auto calf = a_root->GetObjectByName(legs[leg].calf);
			const auto foot = a_root->GetObjectByName(legs[leg].foot);
			if (!thigh || !calf || !foot || !thigh->parent || !calf->parent || !foot->parent || !IsAncestor(thigh, calf) || !IsAncestor(calf, foot)) {
				if (a_failInfo && a_failInfo->empty()) {
					*a_failInfo = std::format("thigh={} calf={} foot={}; foot chain: {}", thigh != nullptr, calf != nullptr, foot != nullptr,
						foot ? Chain(foot) : "-"s);
				}
				continue;
			}

			const auto H = thigh->world.translate;
			const auto K = calf->world.translate;
			const auto F = foot->world.translate;
			const auto footRot = foot->world.rotate;
			// where the animation had the foot before we moved the body (+ the wider stance)
			const auto T = F - offsetWorld + side[leg] * spread;

			const float a = Len(K - H);
			const float b = Len(F - K);
			if (a < 1.0f || b < 1.0f) {
				continue;
			}

			if (a_mode == Mode::kKneel) {
				const auto K0 = K - offsetWorld;  // knee stays on the floor
				SetWorldRotation(thigh, RotBetween(K - H, K0 - H) * thigh->world.rotate);
				const auto K2 = calf->world.translate;
				SetWorldRotation(calf, RotBetween(foot->world.translate - K2, T - K2) * calf->world.rotate);
				SetWorldRotation(foot, footRot);
				if (leg == 0) {
					result.footError = Len(calf->world.translate - K0);  // how far the knee left the floor spot
					result.calf = calf;
					result.calfLocal = calf->local.rotate;
				}
				result.applied = true;
				continue;
			}
			const auto HT = T - H;
			const float dRaw = Len(HT);
			if (dRaw < 1e-3f) {
				continue;
			}
			const float d = std::clamp(dRaw, std::fabs(a - b) + 0.01f, a + b - 0.01f);
			const auto u = HT / dRaw;

			// bend plane: keep the knee pointing where the animation points it. Measure the animated
			// bend against the animated hip->foot line (not the new target line), and only trust it
			// as far as the leg is clearly bent: a nearly straight leg (standing up / starting to
			// squat) has an unreliable bend side, and taking it as is let the knee flip backward for
			// a moment. A knee never points against the foot, so the toe direction (else the actor's
			// forward) is the hint the animated bend is blended with and checked against.
			const auto u0 = Norm(F - H);
			const auto bendAnim = (K - H) - u0 * (K - H).Dot(u0);
			RE::NiPoint3 hint = forward;
			bool toeHint = false;  // the actor root's facing is only a guess (OStim can turn the skeleton away from it)
			if (const auto toe = legs[leg].toe.empty() ? nullptr : a_root->GetObjectByName(legs[leg].toe); toe && IsAncestor(foot, toe)) {
				if (const auto t = toe->world.translate - F; Len(t) > 0.5f) {
					hint = Norm(t);
					toeHint = true;
				}
			}
			auto hintP = hint - u * hint.Dot(u);
			if (Len(hintP) < 0.05f) {
				hintP = forward - u * forward.Dot(u);
			}
			hintP = Norm(hintP);
			auto animP = bendAnim - u * bendAnim.Dot(u);
			const float bent = Len(animP) / (0.15f * a);
			float trust = std::clamp(bent, 0.0f, 1.0f);
			animP = Norm(animP);
			// "bent against the foot" means noise only around a nearly straight leg. A clearly bent
			// leg is the animation's choice: in deep / reverse squats the knees spread outward while
			// the feet point forward or down (on tiptoe the toe hint is close to the leg line and
			// unreliable), and rejecting the bend there turned the knees inward.
			if (toeHint && bent < 1.0f && animP.Dot(hintP) < 0.0f) {
				trust = 0.0f;
			}
			auto p = Norm(animP * trust + hintP * (1.0f - trust));
			if (Len(p) < 0.5f) {
				p = hintP;
			}

			const float cosA = std::clamp((a * a + d * d - b * b) / (2.0f * a * d), -1.0f, 1.0f);
			const float sinA = std::sqrt(std::max(0.0f, 1.0f - cosA * cosA));
			const auto newK = H + (u * cosA + p * sinA) * a;

			// thigh: swing the hip->knee direction onto the new knee
			SetWorldRotation(thigh, RotBetween(K - H, newK - H) * thigh->world.rotate);

			// calf: swing the knee->foot direction onto the planted foot target
			const auto K2 = calf->world.translate;
			SetWorldRotation(calf, RotBetween(foot->world.translate - K2, T - K2) * calf->world.rotate);

			// foot keeps its animated world orientation (flat on the floor)
			SetWorldRotation(foot, footRot);

			if (leg == 0) {
				result.footError = Len(foot->world.translate - T);
				result.calf = calf;
				result.calfLocal = calf->local.rotate;
			}
			result.applied = true;
		}
		return result;
	}

	bool IsAncestorOf(RE::NiAVObject* a_ancestor, RE::NiAVObject* a_node)
	{
		return IsAncestor(a_ancestor, a_node);
	}

	float Reach(RE::NiAVObject* a_upper, RE::NiAVObject* a_lower, RE::NiAVObject* a_end, const RE::NiPoint3& a_target,
		const RE::NiPoint3& a_fallbackPole, float a_endFollow, float a_maxEndAngle, float a_swivel, float* a_wristAngle,
		float a_twistKeep, float* a_twistAngle)
	{
		const auto endLocal = a_end->local.rotate;  // animated wrist relative to the forearm
		const auto S = a_upper->world.translate;
		const auto E = a_lower->world.translate;
		const auto W = a_end->world.translate;
		const auto endRot = a_end->world.rotate;

		if (!Finite(a_target) || !Finite(a_fallbackPole)) {
			g_rejected.fetch_add(1, std::memory_order_relaxed);
			return 0.0f;
		}
		const float a = Len(E - S);
		const float b = Len(W - E);
		const auto ST = a_target - S;
		const float dRaw = Len(ST);
		if (a < 0.5f || b < 0.5f || dRaw < 1e-3f) {
			return Len(W - a_target);
		}
		const float d = std::clamp(dRaw, std::fabs(a - b) + 0.01f, a + b - 0.01f);
		const auto u = ST / dRaw;

		auto p = (E - S) - u * (E - S).Dot(u);
		if (Len(p) < 0.05f * a) {
			p = a_fallbackPole - u * a_fallbackPole.Dot(u);
		}
		p = Norm(p);
		if (a_swivel != 0.0f) {
			// swing the elbow around the shoulder->target axis
			p = p * std::cos(a_swivel) + u.Cross(p) * std::sin(a_swivel);
		}

		const float cosA = std::clamp((a * a + d * d - b * b) / (2.0f * a * d), -1.0f, 1.0f);
		const float sinA = std::sqrt(std::max(0.0f, 1.0f - cosA * cosA));
		const auto newE = S + (u * cosA + p * sinA) * a;

		SetWorldRotation(a_upper, RotBetween(E - S, newE - S) * a_upper->world.rotate);
		const auto E2 = a_lower->world.translate;
		SetWorldRotation(a_lower, RotBetween(a_end->world.translate - E2, a_target - E2) * a_lower->world.rotate);

		// end orientation: start from "follows the lower bone" (animated wrist bend), turn toward
		// "keeps the animated world orientation" by (1 - follow), but never more than a_maxEndAngle.
		// The turn is split into twist around the forearm and bend (swing); only a_twistKeep of the
		// twist is kept.
		const auto follow = a_lower->world.rotate * endLocal;
		const auto Rw = endRot * follow.Transpose();
		const auto axisF = Norm(a_end->world.translate - a_lower->world.translate);
		const auto q = QuatFrom(Rw);
		const float proj = q.x * axisF.x + q.y * axisF.y + q.z * axisF.z;
		Quat twist{ q.w, axisF.x * proj, axisF.y * proj, axisF.z * proj };
		if (const float tl = std::sqrt(twist.w * twist.w + proj * proj); tl > 1e-6f) {
			twist = { twist.w / tl, twist.x / tl, twist.y / tl, twist.z / tl };
		} else {
			twist = { 1.0f, 0.0f, 0.0f, 0.0f };
		}
		const Quat swing = Mul(q, Conj(twist));
		const float follow01 = 1.0f - std::clamp(a_endFollow, 0.0f, 1.0f);
		const float swingAngle = AngleOf(swing);
		const float twistAngle = AngleOf(twist);
		if (a_wristAngle) {
			*a_wristAngle = swingAngle;
		}
		if (a_twistAngle) {
			*a_twistAngle = twistAngle;
		}
		const float swingApplied = std::min(follow01 * swingAngle, a_maxEndAngle);
		const float twistApplied = std::min(follow01 * std::clamp(a_twistKeep, 0.0f, 1.0f) * twistAngle, a_maxEndAngle);
		SetWorldRotation(a_end, ScaledRotation(swing, swingApplied) * ScaledRotation(twist, twistApplied) * follow);
		return Len(a_end->world.translate - a_target);
	}

	TiptoeResult Tiptoe(RE::NiAVObject* a_root, float a_drop, float a_maxAngle, float a_floorZ, float a_plantMax, float a_minPitch)
	{
		TiptoeResult out;
		if (!a_root || !std::isfinite(a_drop) || a_drop <= 0.0f) {
			return out;
		}
		for (size_t k = 0; k < 2; ++k) {
			const auto foot = a_root->GetObjectByName(kLegs[k].foot);
			const auto toe = a_root->GetObjectByName(kLegs[k].toe);
			if (!foot || !toe || !foot->parent || !toe->parent || !IsAncestor(foot, toe)) {
				continue;
			}
			const auto v = toe->world.translate - foot->world.translate;
			const float len = Len(v);
			const RE::NiPoint3 flat{ v.x, v.y, 0.0f };
			const float hl = Len(flat);
			if (!Finite(v) || len < 1.0f || hl < 0.3f * len) {
				continue;  // degenerate, or the foot already points steeply down (pointed toes)
			}
			const float pitch0 = std::atan2(v.z, hl);
			out.pitch0[k] = pitch0 * 57.2958f;
			out.ball[k] = toe->world.translate.z - a_drop - a_floorZ;
			if (out.ball[k] > a_plantMax) {
				continue;  // the animation lifts this foot: it just goes up with the body
			}
			float pitch = std::asin(std::clamp((v.z - a_drop) / len, -0.95f, 0.95f));
			pitch = std::max({ pitch, pitch0 - a_maxAngle, std::min(pitch0, a_minPitch) });
			if (pitch0 - pitch < 0.002f) {
				continue;
			}
			const auto dir = Norm(flat) * std::cos(pitch) + RE::NiPoint3{ 0.0f, 0.0f, std::sin(pitch) };
			const auto toeWorld = toe->world.rotate;
			SetWorldRotation(foot, RotBetween(v, dir) * foot->world.rotate);
			SetWorldRotation(toe, toeWorld);
			out.angle = std::max(out.angle, pitch0 - pitch);
			out.applied[k] = (pitch0 - pitch) * 57.2958f;
			out.foot[k] = foot;
			out.footLocal[k] = foot->local.rotate;
		}
		return out;
	}

	float TiptoeCapacity(RE::NiAVObject* a_root, float a_raised, float a_floorZ, float a_plantMax, float a_minPitch, float a_liftMax)
	{
		float cap = -1.0f;
		float lo = std::numeric_limits<float>::max();
		if (!a_root) {
			return cap;
		}
		for (const auto& leg : kLegs) {
			const auto foot = a_root->GetObjectByName(leg.foot);
			const auto toe = a_root->GetObjectByName(leg.toe);
			if (!foot || !toe || !IsAncestor(foot, toe)) {
				continue;
			}
			const auto v = toe->world.translate - foot->world.translate;
			const float len = Len(v);
			if (!Finite(v) || len < 1.0f || toe->world.translate.z - a_raised - a_floorZ > a_plantMax) {
				continue;
			}
			// the ball stays, the ankle swings up around it: rise = len * (sin(pitch0) - sin(min))
			const float c = std::max(0.0f, v.z - len * std::sin(a_minPitch));
			lo = std::min(lo, c);
			cap = std::max(cap, c);
		}
		// the foot that can carry more decides; the other one (already pointing down in the
		// animation) may come off the floor by at most a_liftMax, like a foot taken off the weight
		return cap < 0.0f ? cap : std::min(cap, lo + a_liftMax);
	}

	float LegExtendCapacity(RE::NiAVObject* a_root, float a_reach, std::string* a_info, const LegPair* a_legs)
	{
		const auto& legs = a_legs ? *a_legs : kLegs;
		float cap = -1.0f;
		if (!a_root) {
			return 0.0f;
		}
		for (const auto& leg : legs) {
			const auto thigh = a_root->GetObjectByName(leg.thigh);
			const auto calf = a_root->GetObjectByName(leg.calf);
			const auto foot = a_root->GetObjectByName(leg.foot);
			if (!thigh || !calf || !foot) {
				return 0.0f;
			}
			const auto H = thigh->world.translate, K = calf->world.translate, A = foot->world.translate;
			const float L = (Len(K - H) + Len(A - K)) * a_reach;
			const auto w = H - A;  // hip above the ankle
			const float flat2 = w.x * w.x + w.y * w.y;
			if (!Finite(w) || L * L <= flat2) {
				return 0.0f;
			}
			// hips up by e: (w.z + e)^2 + flat^2 = L^2
			const float e = std::max(0.0f, std::sqrt(L * L - flat2) - w.z);
			if (a_info) {
				const auto u = Norm(H - K), l = Norm(A - K);
				*a_info += std::format(" {}: knee {:.0f} deg, hip-ankle {:.1f} of {:.1f} (rise {:.1f})", &leg == &legs[0] ? "L" : "R",
					std::acos(std::clamp(u.Dot(l), -1.0f, 1.0f)) * 57.2958f, Len(w), L / a_reach, e);
			}
			cap = cap < 0.0f ? e : std::min(cap, e);
		}
		return std::max(cap, 0.0f);
	}

	float SwingToward(RE::NiAVObject* a_node, const RE::NiPoint3& a_from, const RE::NiPoint3& a_to, float a_fraction, float a_maxAngle)
	{
		if (!Finite(a_from) || !Finite(a_to) || !std::isfinite(a_maxAngle)) {
			g_rejected.fetch_add(1, std::memory_order_relaxed);
			return 0.0f;
		}
		const auto P = a_node->world.translate;
		const auto f = Norm(a_from - P);
		const auto t = Norm(a_to - P);
		auto axis = f.Cross(t);
		const float s = Len(axis);
		if (s < 1e-5f) {
			return 0.0f;
		}
		axis = axis / s;
		const float full = std::atan2(s, f.Dot(t));
		const float ang = std::min(full * std::clamp(a_fraction, 0.0f, 1.0f), a_maxAngle);
		const float c = std::cos(ang), sn = std::sin(ang);
		const float k[3]{ axis.x, axis.y, axis.z };
		const float K[3][3]{ { 0, -k[2], k[1] }, { k[2], 0, -k[0] }, { -k[1], k[0], 0 } };
		RE::NiMatrix3 r;
		for (int i = 0; i < 3; ++i) {
			for (int j = 0; j < 3; ++j) {
				r.entry[i][j] = (i == j ? c : 0.0f) + (1.0f - c) * k[i] * k[j] + sn * K[i][j];
			}
		}
		SetWorldRotation(a_node, r * a_node->world.rotate);
		return ang;
	}
}
