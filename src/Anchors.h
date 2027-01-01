#pragma once

namespace OAA
{
	// One alignment rule: "for this OStim action, keep <actor anchor> and <target anchor>
	// in the same relation they would have if both actors had the animation's reference height".
	struct ActionRule
	{
		std::string actorAnchor;   // anchor name, see Anchors::bones
		std::string targetAnchor;  //
		float weight = 1.0f;
	};

	struct Anchors
	{
		// anchor name -> bone names, first one found on the skeleton wins
		std::unordered_map<std::string, std::vector<std::string>> bones;
		// lower-case OStim action id -> rule
		std::unordered_map<std::string, ActionRule> actions;

		// hand target name -> bone groups; the first group with any existing bone is used, and every
		// existing bone of that group is a candidate (the hand goes to the nearest one)
		std::unordered_map<std::string, std::vector<std::vector<std::string>>> handTargets;
		// lower-case OStim action id -> hand target name (the action actor's hand reaches the target's part)
		std::unordered_map<std::string, std::string> handActions;

		// Creatures (OCreatures etc.) have their own skeletons. For a creature actor these lists are
		// tried first, then the normal ones; creatureBones["fallback"] is the last resort for any anchor.
		std::unordered_map<std::string, std::vector<std::string>> creatureBones;
		std::unordered_map<std::string, std::vector<std::vector<std::string>>> creatureHandTargets;
		// lower-case substrings of race editor IDs that count as creatures even though the race has
		// the ActorTypeNPC keyword (werewolves, vampire lords)
		std::vector<std::string> creatureRaces;

		// SexLab: lower-case animation tag -> action ids (from "actions" / "handActions") it may
		// stand for. SexLab has no per-stage actions or roles, so every fitting pair of positions
		// gets these as candidates and the nearest one (at reference height) is used.
		std::unordered_map<std::string, std::vector<std::string>> sexlabTags;

		// SexLab P+: per-stage position tags give roles ("aVaginal" = this position's penis
		// penetrates, "pVaginal" = this position is penetrated). A position with actorTag is the
		// actor of the actions, a position with targetTag the target; an empty tag means any
		// other position. Candidates of one rule and actor position form a group (nearest wins).
		struct PositionTagRule
		{
			std::string actorTag;   // lower case
			std::string targetTag;  // lower case
			std::vector<std::string> actions;
		};
		std::vector<PositionTagRule> sexlabPositionTags;

		// Flower Girls: lower-case animation group ("missionary_1", "billyy_3pdp1") -> SexLab tags
		// (keys of sexlabTags) used instead of the ones guessed from the group name
		std::unordered_map<std::string, std::vector<std::string>> flowerGirlsGroups;

		// OStim furniture types (lower-case ids; a type without an entry uses its super type's,
		// then "default"): enabled = align scenes on this furniture at all, probe = measure the
		// furniture surface under the body (classification + lifting sunk bodies out)
		struct FurniturePolicy
		{
			bool enabled = true;
			bool probe = true;
			// an invisible marker (vanilla "Lean on Table marker") whose collision box need not match
			// the visible table it was placed at: probes look through it to the real surface below
			bool invisible = false;
		};
		std::unordered_map<std::string, FurniturePolicy> furniture;
		// first entry of the type chain (type, super type, ...) that has a policy, else "default"
		FurniturePolicy FurnitureFor(const std::vector<std::string>& a_typeChain, std::string* a_matched = nullptr) const;

		// Loads Data/SKSE/Plugins/OStimAnchorAlign/anchors.json; falls back to built-in defaults.
		static Anchors Load();
	};
}
