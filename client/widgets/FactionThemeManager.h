/*
 * FactionThemeManager.h, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of the license available in license.txt file, in main folder
 */
#pragma once

#include <algorithm>
#include <cstdint>

#include "../../lib/CConfigHandler.h"
#include "../../lib/constants/EntityIdentifiers.h"

#include "render/Colors.h"

/// Colors and the original player-colored texture used by a dual-screen panel.
struct FactionPalette
{
	ColorRGBA Primary;
	ColorRGBA Secondary;
	ColorRGBA Accent;
	ColorRGBA Background;
	ColorRGBA Panel;
	ColorRGBA Border;
	ColorRGBA ButtonNormal;
	ColorRGBA ButtonHover;
	ColorRGBA ButtonPressed;
	ColorRGBA TextPrimary;
	ColorRGBA TextSecondary;
	ColorRGBA Highlight;
	ColorRGBA Decorative;
};

struct FactionTheme
{
	const char * textureColor;
	FactionPalette palette;
};

/// Resolves H3 factions to the matching built-in player-color texture and UI colors.
class FactionThemeManager
{
	static ColorRGBA shade(const ColorRGBA & color, unsigned numerator, unsigned denominator, uint8_t alpha)
	{
		return ColorRGBA(
			static_cast<uint8_t>(color.r * numerator / denominator),
			static_cast<uint8_t>(color.g * numerator / denominator),
			static_cast<uint8_t>(color.b * numerator / denominator),
			alpha);
	}

	static ColorRGBA brighten(const ColorRGBA & color, uint8_t amount)
	{
		return ColorRGBA(
			static_cast<uint8_t>(std::min<unsigned>(255, color.r + amount)),
			static_cast<uint8_t>(std::min<unsigned>(255, color.g + amount)),
			static_cast<uint8_t>(std::min<unsigned>(255, color.b + amount)));
	}

	static FactionTheme makeTheme(const char * textureColor, const ColorRGBA & primary)
	{
		const ColorRGBA gold = Colors::METALLIC_GOLD;
		return {
			textureColor,
			{
				primary,
				brighten(primary, 48),
				Colors::YELLOW,
				shade(primary, 1, 5, 255),
				shade(primary, 1, 4, 225),
				shade(primary, 3, 4, 255),
				shade(primary, 1, 3, 255),
				brighten(primary, 64),
				shade(primary, 1, 2, 255),
				Colors::WHITE,
				ColorRGBA(226, 211, 183),
				Colors::BRIGHT_YELLOW,
				gold
			}
		};
	}

public:
	static FactionTheme resolve(const FactionID & faction)
	{
		static const FactionTheme fallback = makeTheme("", ColorRGBA(116, 79, 48));
		if(!settings["video"]["dualScreenFactionColors"].Bool())
			return fallback;

		static const FactionTheme blue = makeTheme("blue", ColorRGBA(0x31, 0x52, 0xff));
		static const FactionTheme green = makeTheme("green", ColorRGBA(0x42, 0x94, 0x29));
		static const FactionTheme teal = makeTheme("teal", ColorRGBA(0x09, 0x9c, 0xa5));
		static const FactionTheme red = makeTheme("red", ColorRGBA(0xff, 0x00, 0x00));
		static const FactionTheme purple = makeTheme("purple", ColorRGBA(0x8c, 0x29, 0xa5));
		static const FactionTheme pink = makeTheme("pink", ColorRGBA(0xc6, 0x7b, 0x8c));
		static const FactionTheme orange = makeTheme("orange", ColorRGBA(0xff, 0x84, 0x00));

		if(faction == FactionID::CASTLE)
			return blue;
		if(faction == FactionID::RAMPART || faction == FactionID::FORTRESS)
			return green;
		if(faction == FactionID::TOWER || faction == FactionID::CONFLUX)
			return teal;
		if(faction == FactionID::INFERNO)
			return red;
		if(faction == FactionID::NECROPOLIS)
			return purple;
		if(faction == FactionID::DUNGEON)
			return pink;
		if(faction == FactionID::STRONGHOLD)
			return orange;
		return fallback;
	}
};
