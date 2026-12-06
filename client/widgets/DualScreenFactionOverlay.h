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
#include "../GameEngine.h"
#include "render/Canvas.h"
#include "render/IImage.h"
#include "render/IRenderHandler.h"

#include "../../lib/constants/EntityIdentifiers.h"
#include "../../lib/filesystem/ResourcePath.h"

/// Uses the game's solid, faction-colored variants of the brown dialog-box texture.
class DualScreenFactionOverlay : public CIntObject
{
	std::shared_ptr<IImage> texture;
	std::string textureName;

	void setTexture(const ImagePath & imagePath)
	{
		const auto newTextureName = imagePath.getOriginalName();
		if(newTextureName == textureName)
			return;

		textureName = newTextureName;
		texture.reset();
		if(!imagePath.empty())
			texture = ENGINE->renderHandler().loadImage(imagePath, EImageBlitMode::OPAQUE);
		redraw();
	}

	static std::string backgroundColorForFaction(const FactionID & faction)
	{
		if(faction == FactionID::CASTLE)
			return "blue";
		if(faction == FactionID::RAMPART || faction == FactionID::FORTRESS)
			return "green";
		if(faction == FactionID::TOWER || faction == FactionID::CONFLUX)
			return "teal";
		if(faction == FactionID::INFERNO)
			return "red";
		if(faction == FactionID::NECROPOLIS)
			return "purple";
		if(faction == FactionID::DUNGEON)
			return "pink";
		if(faction == FactionID::STRONGHOLD)
			return "orange";
		return {};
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
		const auto color = backgroundColorForFaction(faction);
		setTexture(color.empty()
			? ImagePath()
			: ImagePath::builtin("DialogBoxBackground_" + color + ".bmp"));
	}

	void showAll(Canvas & to) override
	{
		if(!texture || texture->width() <= 0 || texture->height() <= 0)
			return;

		CanvasClipRectGuard guard(to, pos);
		for(int y = pos.top(); y < pos.bottom(); y += texture->height())
			for(int x = pos.left(); x < pos.right(); x += texture->width())
				to.draw(texture, Point(x, y));
	}
};
