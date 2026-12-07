/*
 * DualScreenPanelLayout.h, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of the license available in license.txt file, in main folder
 */
#pragma once

#include "render/DualScreen.h"

#include <array>

/// Layout profiles for interactive panels shown on the lower RG DS display.
namespace DualScreenPanelLayout
{
namespace Detail
{
inline constexpr int BASE_WIDTH = 533;
inline constexpr int BASE_HEIGHT = 400;

inline int x(int value)
{
	return (value * DualScreen::panelWidth() + BASE_WIDTH / 2) / BASE_WIDTH;
}

inline int y(int value)
{
	return DualScreen::PAGE_HEIGHT + (value * DualScreen::panelHeight() + BASE_HEIGHT / 2) / BASE_HEIGHT;
}

inline int width(int value)
{
	return (value * DualScreen::panelWidth() + BASE_WIDTH / 2) / BASE_WIDTH;
}

inline int height(int value)
{
	return (value * DualScreen::panelHeight() + BASE_HEIGHT / 2) / BASE_HEIGHT;
}

inline Rect rect(int left, int top, int w, int h)
{
	return Rect(x(left), y(top), width(w), height(h));
}
}

inline Rect bounds() { return Detail::rect(0, 0, Detail::BASE_WIDTH, Detail::BASE_HEIGHT); }

struct TownLayout
{
	static Rect header() { return Detail::rect(10, 6, 513, 58); }
	static Rect actionsFrame() { return Detail::rect(8, 64, 517, 84); }
	static Rect armyFrame() { return Detail::rect(8, 148, 517, 176); }
	static Rect creatureFrame() { return Detail::rect(8, 324, 517, 52); }
	static int resourceBarTop() { return Detail::BASE_HEIGHT - 24; }
	static int resourceBarHeight() { return Detail::height(24); }
	static Point title() { return Point(Detail::x(266), Detail::y(8)); }
	static Point goldIcon() { return Point(Detail::x(42), Detail::y(34)); }
	static Point goldLabel() { return Point(Detail::x(112), Detail::y(38)); }
	static Point availableLabel() { return Point(Detail::x(356), Detail::y(38)); }
	static int goldLabelWidth() { return Detail::width(130); }
	static int availableLabelWidth() { return Detail::width(230); }
	static Point actionButton(int index, int count, int buttonWidth = 64)
	{
		const int center = count <= 1 ? Detail::x(266) : Detail::x(84 + 336 * index / (count - 1));
		return Point(center - Detail::width(buttonWidth) / 2, Detail::y(66));
	}
	static int actionButtonWidth() { return Detail::width(64); }
	static int actionIconWidth() { return Detail::width(44); }
	static Point actionLabel(int index, int count)
	{
		const int center = count <= 1 ? Detail::x(266) : Detail::x(84 + 336 * index / (count - 1));
		return Point(center, Detail::y(132));
	}
	static int actionLabelWidth() { return Detail::width(110); }
};

struct BattleLayout
{
	static Point queuePosition(int queueWidth) { return Point((DualScreen::panelWidth() - queueWidth) / 2, Detail::y(5)); }
	static Rect queueFrame() { return Detail::rect(78, 1, 377, 57); }
	static Rect consoleFrame() { return Detail::rect(84, 65, 365, 44); }
	static Rect actionsFrame() { return Detail::rect(84, 328, 365, 62); }
	static Rect consoleBounds() { return Detail::rect(88, 66, 332, 32); }
	static Point actionButton(int index)
	{
		static constexpr std::array<int, 9> LEFT = {91, 142, 193, 244, 295, 346, 397, 208, 281};
		return Point(Detail::x(LEFT.at(index)), Detail::y(334));
	}
	static int actionButtonWidth() { return Detail::width(44); }
	static Point consoleButton(bool down)
	{
		return Point(Detail::x(424), Detail::y(down ? 84 : 66));
	}
	static int consoleButtonWidth() { return Detail::width(18); }
};
}
