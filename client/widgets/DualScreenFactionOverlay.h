/*
 * DualScreenFactionOverlay.h, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of the license available in license.txt file in main folder
 */
#pragma once

#include "../gui/CIntObject.h"
#include "../render/Canvas.h"

#include "../../lib/Color.h"
#include "../../lib/constants/EntityIdentifiers.h"

/// Adds a restrained faction tint to the brown dual-screen panel texture.
class DualScreenFactionOverlay : public CIntObject
{
	ColorRGBA tint;

	static ColorRGBA colorForFaction(const FactionID & faction)
	{
		if(faction == FactionID::CASTLE)
			return ColorRGBA(42, 87, 164, 58);
		if(faction == FactionID::RAMPART)
			return ColorRGBA(49, 112, 52, 58);
		if(faction == FactionID::TOWER)
			return ColorRGBA(55, 116, 161, 58);
		if(faction == FactionID::INFERNO)
			return ColorRGBA(176, 33, 25, 72);
		if(faction == FactionID::NECROPOLIS)
			return ColorRGBA(28, 31, 40, 100);
		if(faction == FactionID::DUNGEON)
			return ColorRGBA(104, 49, 139, 62);
		if(faction == FactionID::STRONGHOLD)
			return ColorRGBA(150, 84, 30, 62);
		if(faction == FactionID::FORTRESS)
			return ColorRGBA(75, 96, 38, 62);
		if(faction == FactionID::CONFLUX)
			return ColorRGBA(25, 123, 123, 62);
		return ColorRGBA(0, 0, 0, 0);
	}

public:
	explicit DualScreenFactionOverlay(const Rect & position)
		: CIntObject(0, position.topLeft())
	{
		pos.w = position.w;
		pos.h = position.h;
	}

	void setFaction(const FactionID & faction)
	{
		tint = colorForFaction(faction);
		redraw();
	}

	void showAll(Canvas & to) override
	{
		if(tint.a == 0)
			return;

		to.drawColorBlended(pos, tint);
		const ColorRGBA accent(tint.r, tint.g, tint.b, 170);
		to.drawColorBlended(Rect(pos.x, pos.y, pos.w, 3), accent);
		to.drawColorBlended(Rect(pos.x, pos.bottom() - 3, pos.w, 3), accent);
	}
};
