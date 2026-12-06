/*
* InputSourceMouse.cpp, part of VCMI engine
*
* Authors: listed in file AUTHORS in main folder
*
* License: GNU General Public License v2.0 or later
* Full text of license available in license.txt file, in main folder
*
*/

#include "StdInc.h"
#include "InputSourceMouse.h"
#include "../render/GpuResources.h"
#include "InputHandler.h"

#include "CMT.h"
#include "GameEngine.h"
#include "gui/EventDispatcher.h"
#include "gui/MouseButton.h"
#include "render/DualScreen.h"

#include "../render/IScreenHandler.h"

#include "lib/Point.h"
#include "lib/CConfigHandler.h"

#include <SDL3/SDL_events.h>
#include <SDL3/SDL_hints.h>
#include <SDL3/SDL_render.h>

InputSourceMouse::InputSourceMouse()
	:mouseToleranceDistance(settings["input"]["mouseToleranceDistance"].Integer())
	,motionAccumulatedX(.0f)
	,motionAccumulatedY(.0f)
	,wheelAccumulatedX(.0f)
	,wheelAccumulatedY(.0f)
{
#ifndef VCMI_MAC
	// macOS apps do not pass the click that activates a window to that window
	SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");
#endif
}

void InputSourceMouse::convertToRenderCoordinates(SDL_Event & event)
{
	if(GpuResources::get().renderer() == nullptr)
		return;

	// events injected from the second display already carry canvas coordinates
	switch(event.type)
	{
		case SDL_EVENT_MOUSE_MOTION:
			if(event.motion.which == DualScreen::INJECTED_MOUSE_ID)
				return;
			break;
		case SDL_EVENT_MOUSE_BUTTON_DOWN:
		case SDL_EVENT_MOUSE_BUTTON_UP:
			if(event.button.which == DualScreen::INJECTED_MOUSE_ID)
				return;
			break;
		default:
			break;
	}

	switch(event.type)
	{
		case SDL_EVENT_MOUSE_MOTION:
		case SDL_EVENT_MOUSE_BUTTON_DOWN:
		case SDL_EVENT_MOUSE_BUTTON_UP:
		case SDL_EVENT_MOUSE_WHEEL:
			SDL_ConvertEventToRenderCoordinates(GpuResources::get().renderer(), &event);
			break;
	}

	if(!DualScreen::isEnabled())
		return;

	// the main window shows the enlarged control panel that lives on the second page of the canvas
	switch(event.type)
	{
		case SDL_EVENT_MOUSE_MOTION:
			event.motion.x = DualScreen::panelCanvasX(event.motion.x);
			event.motion.y = DualScreen::panelCanvasY(event.motion.y);
			event.motion.xrel /= DualScreen::PANEL_SCALE;
			event.motion.yrel /= DualScreen::PANEL_SCALE;
			break;
		case SDL_EVENT_MOUSE_BUTTON_DOWN:
		case SDL_EVENT_MOUSE_BUTTON_UP:
			event.button.x = DualScreen::panelCanvasX(event.button.x);
			event.button.y = DualScreen::panelCanvasY(event.button.y);
			break;
		case SDL_EVENT_MOUSE_WHEEL:
			event.wheel.mouse_x = DualScreen::panelCanvasX(event.wheel.mouse_x);
			event.wheel.mouse_y = DualScreen::panelCanvasY(event.wheel.mouse_y);
			break;
	}
}

void InputSourceMouse::handleEventMouseMotion(const SDL_MouseMotionEvent & motion)
{
	const int scalingFactor = motion.which == DualScreen::INJECTED_MOUSE_ID ? 1 : ENGINE->screenHandler().getScalingFactor();
	Point newPosition = Point(motion.x, motion.y) / scalingFactor;
	motionAccumulatedX += -motion.xrel / scalingFactor;
	motionAccumulatedY += -motion.yrel / scalingFactor;
	Point distance = Point(motionAccumulatedX, motionAccumulatedY);
	motionAccumulatedX -= distance.x;
	motionAccumulatedY -= distance.y;

	mouseButtonsMask = motion.state;

	if (mouseButtonsMask & SDL_BUTTON_MASK(SDL_BUTTON_MIDDLE))
		ENGINE->events().dispatchGesturePanning(middleClickPosition, newPosition, distance);
	else if (mouseButtonsMask & SDL_BUTTON_MASK(SDL_BUTTON_LEFT))
		ENGINE->events().dispatchMouseDragged(newPosition, distance);
	else if (mouseButtonsMask & SDL_BUTTON_MASK(SDL_BUTTON_RIGHT))
		ENGINE->events().dispatchMouseDraggedPopup(newPosition, distance);
	else
		ENGINE->input().setCursorPosition(newPosition);
}

void InputSourceMouse::handleEventMouseButtonDown(const SDL_MouseButtonEvent & button)
{
	const int scalingFactor = button.which == DualScreen::INJECTED_MOUSE_ID ? 1 : ENGINE->screenHandler().getScalingFactor();
	Point position = Point(button.x, button.y) / scalingFactor;

	switch(button.button)
	{
		case SDL_BUTTON_LEFT:
			if(button.clicks > 1)
				ENGINE->events().dispatchMouseDoubleClick(position, mouseToleranceDistance);
			else
				ENGINE->events().dispatchMouseLeftButtonPressed(position, mouseToleranceDistance);
			break;
		case SDL_BUTTON_RIGHT:
			ENGINE->events().dispatchShowPopup(position, mouseToleranceDistance);
			break;
		case SDL_BUTTON_MIDDLE:
			middleClickPosition = position;
			ENGINE->events().dispatchGesturePanningStarted(position);
			break;
	}
}

void InputSourceMouse::handleEventMouseWheel(const SDL_MouseWheelEvent & wheel)
{
	// On Wayland (and some other platforms), SDL delivers smooth/precise scroll events
	// carrying only a fractional value each - accumulate those and dispatch whole steps only
	wheelAccumulatedX += wheel.x;
	wheelAccumulatedY += wheel.y;

	int stepsX = static_cast<int>(wheelAccumulatedX);
	wheelAccumulatedX -= static_cast<float>(stepsX);
	int stepsY = static_cast<int>(wheelAccumulatedY);
	wheelAccumulatedY -= static_cast<float>(stepsY);

	if(stepsX == 0 && stepsY == 0)
		return;

	ENGINE->events().dispatchMouseScrolled(Point(stepsX, stepsY), Point(wheel.mouse_x, wheel.mouse_y) / ENGINE->screenHandler().getScalingFactor());
}

void InputSourceMouse::handleEventMouseButtonUp(const SDL_MouseButtonEvent & button)
{
	const int scalingFactor = button.which == DualScreen::INJECTED_MOUSE_ID ? 1 : ENGINE->screenHandler().getScalingFactor();
	Point position = Point(button.x, button.y) / scalingFactor;

	switch(button.button)
	{
		case SDL_BUTTON_LEFT:
			ENGINE->events().dispatchMouseLeftButtonReleased(position, mouseToleranceDistance);
			break;
		case SDL_BUTTON_RIGHT:
			ENGINE->events().dispatchClosePopup(position);
			break;
		case SDL_BUTTON_MIDDLE:
			ENGINE->events().dispatchGesturePanningEnded(middleClickPosition, position);
			break;
	}
}
