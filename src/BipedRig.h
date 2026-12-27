#pragma once

#include "LegIK.h"

namespace OAA
{
	// Cache names, not scene pointers: the VR callback may see a rebuilt skeleton.
	struct BipedRig
	{
		LegIK::LegPair legs;
		std::array<std::array<RE::BSFixedString, 3>, 2> arms;
		std::array<RE::BSFixedString, 2> fingers, spine;
		RE::BSFixedString pelvis, chest, neck, head;

		const RE::BSFixedString& Support(size_t i) const
		{
			return i < 2 ? legs[i].foot : legs[i - 2].calf;
		}

		float LegLength(RE::NiAVObject* root) const;
		static const BipedRig& Human();
		static RE::NiAVObject* Slot(RE::NiAVObject* root, const BipedRig* rig, const std::string& name);
		static std::shared_ptr<const BipedRig> Resolve(RE::NiAVObject* root);
	};
}
