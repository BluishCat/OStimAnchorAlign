#pragma once

namespace OAA
{
	// The node every height offset goes into. Human skeletons (vanilla, XPMSE) and creature
	// skeletons from XPMSSE/ABC/BakaFactory name it "NPC". Vanilla creature skeletons and the ones
	// shipped by More Nasty Critters / OCreatures don't have it: there NPC Root [Root] hangs under
	// "_" (falmer) or "Canine_" (wolf, dog). Fall back to NPC Root's parent, but never to the 3D
	// root itself (the engine rewrites its transform from the reference every frame).
	inline RE::NiAVObject* FindNpcNode(RE::NiAVObject* a_root)
	{
		if (!a_root) {
			return nullptr;
		}
		static const RE::BSFixedString kNpc{ "NPC" };
		static const RE::BSFixedString kNpcRoot{ "NPC Root [Root]" };
		if (auto* npc = a_root->GetObjectByName(kNpc)) {
			return npc;
		}
		auto* npcRoot = a_root->GetObjectByName(kNpcRoot);
		auto* parent = npcRoot ? npcRoot->parent : nullptr;
		if (!parent || parent == a_root || !parent->parent) {
			return nullptr;
		}
		return parent;
	}
}
