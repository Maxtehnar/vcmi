/*
 * CResDataBar.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include <cstdint>
#include "CResDataBar.h"

#include "../CPlayerInterface.h"
#include "render/Canvas.h"
#include "render/DualScreen.h"
#include "render/Colors.h"
#include "render/EFont.h"
#include "render/IFont.h"
#include "../GameEngine.h"
#include "../GameInstance.h"
#include "../gui/TextAlignment.h"
#include "../render/IRenderHandler.h"
#include "../widgets/Images.h"
#include "../widgets/CComponent.h"
#include "../windows/InfoWindows.h"

#include "../../lib/CConfigHandler.h"
#include "../../lib/CPlayerState.h"
#include "../../lib/callback/CCallback.h"
#include "../../lib/texts/CGeneralTextHandler.h"
#include "../../lib/texts/TextOperations.h"
#include "../../lib/ResourceSet.h"
#include "../../lib/StartInfo.h"
#include "../../lib/GameLibrary.h"
#include "../../lib/entities/ResourceTypeHandler.h"
#include "../../lib/mapObjects/IOwnableObject.h"
#include "../../lib/networkPacks/Component.h"

#include <algorithm>
#include <array>
#include <utility>

namespace
{
	std::pair<EFonts, std::string> fitDualScreenText(std::string text, int maxWidth, int maxHeight)
	{
		if (maxWidth <= 0 || maxHeight <= 0)
			return {FONT_TINY, {}};

		const auto widthLimit = static_cast<size_t>(maxWidth);
		const auto heightLimit = static_cast<size_t>(maxHeight);
		static constexpr std::array fonts = {FONT_BIG, FONT_MEDIUM, FONT_SMALL, FONT_TINY};
		for (const auto font : fonts)
		{
			const auto fontData = ENGINE->renderHandler().loadFont(font);
			if (fontData->getLineHeight() <= heightLimit && fontData->getStringWidth(text) <= widthLimit)
				return {font, text};
		}

		const auto fontData = ENGINE->renderHandler().loadFont(FONT_TINY);
		if (fontData->getLineHeight() > heightLimit)
			return {FONT_TINY, {}};
		while (!text.empty() && fontData->getStringWidth(text) > widthLimit)
			TextOperations::trimRightUnicode(text);
		return {FONT_TINY, text};
	}
}

CResDataBar::CResDataBar(const ImagePath & imageName, const Point & position)
{
	addUsedEvents(SHOW_POPUP);

	pos.x += position.x;
	pos.y += position.y;

	OBJECT_CONSTRUCTION;
	background = std::make_shared<CPicture>(imageName, 0, 0);
	background->setPlayerColor(GAME->interface()->playerID);

	pos.w = background->pos.w;
	pos.h = background->pos.h;
}

CResDataBar::CResDataBar(const ImagePath & defname, int x, int y, int offx, int offy, int resdist, int datedist):
	CResDataBar(defname, Point(x,y))
{
	for (int i = 0; i < 7 ; i++)
		resourcePositions[GameResID(i)] = Point( offx + resdist*i, offy );

	datePosition = resourcePositions[EGameResID::GOLD] + Point(datedist, 0);
}

void CResDataBar::setDatePosition(const Point & position)
{
	datePosition = position;
}

void CResDataBar::setResourcePosition(const GameResID & resource, const Point & position)
{
	resourcePositions[resource] = position;
}

void CResDataBar::setShowBackgroundInDualScreen(bool show)
{
	showBackgroundInDualScreen = show;
}

void CResDataBar::scaleTo(Point size)
{
	const Point originalSize(background->pos.w, background->pos.h);
	if(size.x <= 0 || size.y <= 0 || originalSize.x <= 0 || originalSize.y <= 0)
		return;

	auto scaleCoordinate = [](int coordinate, int oldSize, int newSize)
	{
		return static_cast<int>((static_cast<std::int64_t>(coordinate) * newSize + oldSize / 2) / oldSize);
	};

	for(auto & entry : resourcePositions)
	{
		entry.second.x = scaleCoordinate(entry.second.x, originalSize.x, size.x);
		entry.second.y = scaleCoordinate(entry.second.y, originalSize.y, size.y);
	}
	if(datePosition)
	{
		datePosition->x = scaleCoordinate(datePosition->x, originalSize.x, size.x);
		datePosition->y = scaleCoordinate(datePosition->y, originalSize.y, size.y);
	}
	resourcePopupWidth = scaleCoordinate(resourcePopupWidth, originalSize.x, size.x);

	background->scaleTo(size);
	pos.w = size.x;
	pos.h = size.y;
}

std::string CResDataBar::buildDateString(bool compact)
{
	auto calendar = GAME->interface()->cb->getCalendar();
	if (compact)
	{
		return "M" + std::to_string(calendar.getMonth())
			+ " W" + std::to_string(calendar.getWeek())
			+ " D" + std::to_string(calendar.getDayOfWeek());
	}

	MetaString date;
	date.appendTextID("vcmi.adventureMap.dateFormat");
	date.replaceTokenTextID("%MONTH", "core.genrltxt.62");
	date.replaceTokenNumber("%MONTHNUMBER", calendar.getMonth());
	date.replaceTokenTextID("%WEEK", "core.genrltxt.63");
	date.replaceTokenNumber("%WEEKNUMBER", calendar.getWeek());
	date.replaceTokenTextID("%DAY", "core.genrltxt.64");
	date.replaceTokenNumber("%DAYNUMBER", calendar.getDayOfWeek());

	return date.toString(&GAME->translator());
}

void CResDataBar::showAll(Canvas & to)
{
	const bool dualScreen = DualScreen::isEnabled();
	// Most dual-screen panels have their own continuous background, so they skip the
	// legacy resource strip. The adventure-map panel opts in to keep its original bar.
	if (!dualScreen || showBackgroundInDualScreen)
		CIntObject::showAll(to);

	if (!dualScreen)
	{
		for (const auto & entry : resourcePositions)
		{
			const std::string text = std::to_string(GAME->interface()->cb->getResourceAmount(entry.first));
			to.drawText(pos.topLeft() + entry.second, FONT_SMALL, Colors::WHITE, ETextAlignment::TOPLEFT, text);
		}
		if (datePosition)
			to.drawText(pos.topLeft() + *datePosition, FONT_SMALL, Colors::WHITE, ETextAlignment::TOPLEFT, buildDateString());
		return;
	}

	// Select the largest font that fits each resource slot on the RG DS panel.
	//TODO: all this should be labels, but they require proper text update on change
	for (const auto & entry : resourcePositions)
	{
		const int x = entry.second.x;
		const int y = entry.second.y;
		if (x >= pos.w || y >= pos.h)
			continue;

		int slotRight = pos.w;
		for (const auto & other : resourcePositions)
			if (other.second.x > x)
				slotRight = std::min(slotRight, other.second.x);
		if (datePosition && datePosition->x > x)
			slotRight = std::min(slotRight, datePosition->x);

		const int slotWidth = std::max(0, slotRight - x - 3);
		const int slotHeight = std::max(0, pos.h - y);
		const std::string text = std::to_string(GAME->interface()->cb->getResourceAmount(entry.first));
		const auto [font, displayText] = fitDualScreenText(text, slotWidth, slotHeight);
		if (!displayText.empty())
			to.drawText(pos.topLeft() + entry.second, font, Colors::WHITE, ETextAlignment::TOPLEFT, displayText);
	}

	if (datePosition)
	{
		const int maxWidth = std::max(0, pos.w - datePosition->x - 3);
		const int maxHeight = std::max(0, pos.h - datePosition->y);
		const auto [font, text] = fitDualScreenText(buildDateString(true), maxWidth, maxHeight);
		if (!text.empty())
			to.drawText(pos.topLeft() + *datePosition, font, Colors::WHITE, ETextAlignment::TOPLEFT, text);
	}
}

void CResDataBar::setPlayerColor(PlayerColor player)
{
	background->setPlayerColor(player);
}

void CResDataBar::showPopupWindow(const Point & cursorPosition)
{
	if((cursorPosition.x - pos.x) > resourcePopupWidth)
		return;

	// only daily income
	ResourceSet income;
	auto playerState = GAME->interface()->cb->getPlayerState(GAME->interface()->playerID);
	auto playerSettings = GAME->interface()->cb->getPlayerSettings(GAME->interface()->playerID);
	for(auto & k : LIBRARY->resourceTypeHandler->getAllObjects())
	{
		income[k] += playerState->valOfBonuses(BonusType::RESOURCES_CONSTANT_BOOST, BonusSubtypeID(k));
		income[k] += playerState->valOfBonuses(BonusType::RESOURCES_TOWN_MULTIPLYING_BOOST, BonusSubtypeID(k)) * playerState->getTowns().size();
	}
	TResources incomeHandicapped = income;
	incomeHandicapped.applyHandicap(playerSettings->handicap.percentIncome);
	for(auto & mapObject : playerState->getOwnedObjects())
		incomeHandicapped += mapObject->asOwnable()->dailyIncome();

	std::vector<std::shared_ptr<CComponent>> comp;
	for (auto & i : LIBRARY->resourceTypeHandler->getAllObjects())
	{
		std::string text = std::to_string(GAME->interface()->cb->getResourceAmount(i));
		if(incomeHandicapped[i])
			text += "\n{lightgreen|(+" + std::to_string(incomeHandicapped[i]) + ")}";
		comp.push_back(std::make_shared<CComponent>(ComponentType::RESOURCE, i, text));
	}

	CRClickPopup::createAndPush(LIBRARY->generaltexth->translate("core.genrltxt.270"), comp);
}
