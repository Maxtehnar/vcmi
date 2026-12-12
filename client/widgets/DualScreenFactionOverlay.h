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
#include "FactionThemeManager.h"

#include "../../lib/constants/EntityIdentifiers.h"
#include "../../lib/filesystem/ResourcePath.h"

/// Uses the game's solid, faction-colored variants of the brown dialog-box texture.
class DualScreenFactionOverlay : public CIntObject
{
	std::shared_ptr<IImage> texture;
	std::string textureName;
	FactionTheme theme = FactionThemeManager::resolve(FactionID::DEFAULT);
	bool showFactionBorder;

	void setTexture(const ImagePath & imagePath)
	{
		const auto newTextureName = imagePath.getOriginalName();
		if(newTextureName == textureName)
			return;

		textureName = newTextureName;
		texture.reset();
		if(!imagePath.empty())
			texture = ENGINE->renderHandler().loadImage(imagePath, EImageBlitMode::OPAQUE);
	}

public:
	explicit DualScreenFactionOverlay(const Rect & position, bool showFactionBorder = false)
		: CIntObject(0, position.topLeft())
		, showFactionBorder(showFactionBorder)
	{
		pos.w = position.w;
		pos.h = position.h;
		// Repaint the panel underneath too. A neutral theme has no overlay texture,
		// so redrawing this child alone would leave the previous faction texture visible.
		setRedrawParent(true);
	}

	void setFaction(const FactionID & faction)
	{
		theme = FactionThemeManager::resolve(faction);
		setTexture(theme.textureColor[0] == '\0'
			? ImagePath()
			: ImagePath::builtin(std::string("DialogBoxBackground_") + theme.textureColor + ".bmp"));
		// Repaint even when the texture path is unchanged, and restore the underlying
		// panel when switching to the neutral theme.
		redraw();
	}

	const FactionPalette & palette() const { return theme.palette; }

	void showAll(Canvas & to) override
	{
		CanvasClipRectGuard guard(to, pos);
		if(texture && texture->width() > 0 && texture->height() > 0)
			for(int y = pos.top(); y < pos.bottom(); y += texture->height())
				for(int x = pos.left(); x < pos.right(); x += texture->width())
					to.draw(texture, Point(x, y));

		if(showFactionBorder)
			to.drawBorder(pos, theme.palette.Border, 2);
	}
};
