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
#include "../../lib/entities/faction/CFaction.h"
#include "../../lib/entities/faction/CTown.h"

/// Replaces the brown dual-screen panel fill with the selected faction's town background.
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
		{
			texture = ENGINE->renderHandler().loadImage(imagePath, EImageBlitMode::OPAQUE);
			if(texture)
				texture->scaleTo(Point(pos.w, pos.h), EScalingAlgorithm::BILINEAR);
		}
		redraw();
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
		const auto * factionDefinition = faction.toFaction();
		if(!factionDefinition || !factionDefinition->hasTown())
		{
			setTexture(ImagePath());
			return;
		}

		setTexture(factionDefinition->getTown()->clientInfo.townBackground);
	}

	void showAll(Canvas & to) override
	{
		if(texture)
			to.draw(texture, pos.topLeft());
	}
};
