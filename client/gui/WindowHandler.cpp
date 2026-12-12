/*
 * WindowHandler.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "WindowHandler.h"

#include "GameEngine.h"
#include "adventureMap/AdventureMapInterface.h"
#include "CIntObject.h"
#include "CursorHandler.h"
#include "EventDispatcher.h"

#include "render/Canvas.h"
#include "render/IScreenHandler.h"
#include "render/IRenderHandler.h"
#include "render/IImage.h"
#include "render/Colors.h"
#include "render/DualScreen.h"
#include "../../lib/filesystem/ResourcePath.h"

void WindowHandler::updateDualScreenPanelInput()
{
	if(!adventureInt)
		return;

	const auto * activeWindow = windowsStack.empty() ? nullptr : windowsStack.back().get();
	const bool mapScreenActive = activeWindow == adventureInt.get();

	adventureInt->setDualScreenPanelInputActive(DualScreen::isEnabled() && mapScreenActive);
}

void WindowHandler::popWindow(std::shared_ptr<IShowActivatable> top)
{
	if (windowsStack.back() != top)
		throw std::runtime_error("Attempt to pop non-top window from stack!");
	const bool wasPopup = top->isPopupWindow();
	const auto * topPointer = top.get();
	logGlobal->info("Dual-screen V11 window pop begin: type=%s popup=%d depth=%zu", typeid(*topPointer).name(), wasPopup ? 1 : 0, windowsStack.size());
	const auto previousStage = DualScreen::setDiagnosticStage(DualScreen::DiagnosticStage::WindowTransition);
	DualScreen::recordDiagnosticEvent(wasPopup ? DualScreen::DiagnosticEvent::PopupPopStarted : DualScreen::DiagnosticEvent::WindowPopStarted);

	ENGINE->events().cancelControllerInput(false);
	top->deactivate();
	disposed.push_back(top);
	windowsStack.pop_back();
	if(!windowsStack.empty())
		windowsStack.back()->activate();
	updateDualScreenPanelInput();

	DualScreen::setDiagnosticStage(previousStage);
	DualScreen::recordDiagnosticEvent(wasPopup ? DualScreen::DiagnosticEvent::PopupPop : DualScreen::DiagnosticEvent::WindowPop);
	DualScreen::recordWindowStack(static_cast<uint32_t>(windowsStack.size()), !windowsStack.empty() && windowsStack.back()->isPopupWindow());
	totalRedraw();
}

void WindowHandler::pushWindow(std::shared_ptr<IShowActivatable> newInt)
{
	if (newInt == nullptr)
		throw std::runtime_error("Attempt to push null window onto windows stack!");
	const bool isPopup = newInt->isPopupWindow();

	if (vstd::contains(windowsStack, newInt))
		throw std::runtime_error("Attempt to add already existing window to stack!");
	const auto previousStage = DualScreen::setDiagnosticStage(DualScreen::DiagnosticStage::WindowTransition);
	const auto * newWindowPointer = newInt.get();
	logGlobal->info("Dual-screen V11 window push begin: type=%s popup=%d depth=%zu", typeid(*newWindowPointer).name(), isPopup ? 1 : 0, windowsStack.size() + 1);
	DualScreen::recordDiagnosticEvent(isPopup ? DualScreen::DiagnosticEvent::PopupPushStarted : DualScreen::DiagnosticEvent::WindowPushStarted);

	ENGINE->events().cancelControllerInput(true);
	if(!windowsStack.empty())
		windowsStack.back()->deactivate();
	windowsStack.push_back(newInt);
	ENGINE->cursor().set(Cursor::Map::POINTER);
	newInt->activate();
	updateDualScreenPanelInput();
	DualScreen::setDiagnosticStage(previousStage);
	DualScreen::recordDiagnosticEvent(isPopup ? DualScreen::DiagnosticEvent::PopupPush : DualScreen::DiagnosticEvent::WindowPush);
	DualScreen::recordWindowStack(static_cast<uint32_t>(windowsStack.size()), isPopup);
	totalRedraw();
}

bool WindowHandler::isTopWindowPopup() const
{
	if (windowsStack.empty())
		return false;

	return windowsStack.back()->isPopupWindow();
}

void WindowHandler::popWindows(int howMany)
{
	if(!howMany)
		return; //senseless but who knows...
	const bool wasPopup = !windowsStack.empty() && windowsStack.back()->isPopupWindow();
	if(!windowsStack.empty())
	{
		const auto * topPointer = windowsStack.back().get();
		logGlobal->info("Dual-screen V11 window pop-many begin: top=%s popup=%d count=%d depth=%zu", typeid(*topPointer).name(), wasPopup ? 1 : 0, howMany, windowsStack.size());
	}
	const auto previousStage = DualScreen::setDiagnosticStage(DualScreen::DiagnosticStage::WindowTransition);
	DualScreen::recordDiagnosticEvent(wasPopup ? DualScreen::DiagnosticEvent::PopupPopManyStarted : DualScreen::DiagnosticEvent::WindowPopManyStarted);

	assert(windowsStack.size() >= howMany);
	ENGINE->events().cancelControllerInput(false);
	windowsStack.back()->deactivate();
	for(int i = 0; i < howMany; i++)
	{
		disposed.push_back(windowsStack.back());
		windowsStack.pop_back();
	}

	if(!windowsStack.empty())
	{
		windowsStack.back()->activate();
		totalRedraw();
	}
	updateDualScreenPanelInput();
	DualScreen::setDiagnosticStage(previousStage);
	DualScreen::recordDiagnosticEvent(wasPopup ? DualScreen::DiagnosticEvent::PopupPopMany : DualScreen::DiagnosticEvent::WindowPopMany);
	DualScreen::recordWindowStack(static_cast<uint32_t>(windowsStack.size()), !windowsStack.empty() && windowsStack.back()->isPopupWindow());
	ENGINE->fakeMouseMove();
}

std::shared_ptr<IShowActivatable> WindowHandler::topWindowImpl() const
{
	if(windowsStack.empty())
		return nullptr;

	return windowsStack.back();
}

bool WindowHandler::isTopWindow(std::shared_ptr<IShowActivatable> window) const
{
	assert(window != nullptr);
	return !windowsStack.empty() && windowsStack.back() == window;
}

bool WindowHandler::isTopWindow(IShowActivatable * window) const
{
	assert(window != nullptr);
	return !windowsStack.empty() && windowsStack.back().get() == window;
}

void WindowHandler::totalRedraw()
{
	DualScreen::recordDiagnosticEvent(DualScreen::DiagnosticEvent::TotalRedrawRequested);
	totalRedrawRequested = true;
}

void WindowHandler::requestRedraw(CIntObject * object)
{
	if(!vstd::contains(pendingRedraws, object))
		pendingRedraws.push_back(object);

	hasPendingRedraws = true;
}

void WindowHandler::cancelRedraw(CIntObject * object)
{
	// every destroyed widget passes here, so the common case must stay cheap
	if(!hasPendingRedraws)
		return;

	vstd::erase(pendingRedraws, object);
	hasPendingRedraws = !pendingRedraws.empty();
}

void WindowHandler::processPendingRedraws()
{
	std::vector<CIntObject *> pending;
	pending.swap(pendingRedraws);
	hasPendingRedraws = false;

	if(pending.empty())
		return;

	Canvas target = ENGINE->screenHandler().getScreenCanvas();

	uint32_t index = 0;
	for(CIntObject * object : pending)
	{
		DualScreen::recordRedrawObject("pending", typeid(*object).name(), object, index++, true);
		object->showAll(target);
	}
}

void WindowHandler::totalRedrawImpl()
{
	logGlobal->debug("totalRedraw requested!");

	Canvas target = ENGINE->screenHandler().getScreenCanvas();
	const bool adventureMapIsTop = !windowsStack.empty() && windowsStack.back().get() == adventureInt.get();
	if(DualScreen::isEnabled() && !adventureMapIsTop)
	{
		// A town, battle or modal window often leaves unused space in its classic 800x600
		// bounds. Clear both pages first so the adventure map and its lower controls do not
		// leak through those gaps; the active window draws its own scene and lower panel next.
		target.fillTexture(ENGINE->renderHandler().loadImage(ImagePath::builtin("DiBoxBck"), EImageBlitMode::OPAQUE));
	}

	uint32_t index = 0;
	for(auto & elem : windowsStack)
	{
		if(DualScreen::isEnabled() && !adventureMapIsTop && elem.get() == adventureInt.get())
			continue;

		auto * window = elem.get();
		DualScreen::recordRedrawObject("window_stack", typeid(*window).name(), window, index++, true);
		window->showAll(target);
	}

	if(overlay)
	{
		auto * overlayObject = overlay.get();
		DualScreen::recordRedrawObject("overlay", typeid(*overlayObject).name(), overlayObject, 0, true);
		overlayObject->showAll(target);
	}
}

void WindowHandler::simpleRedraw()
{
	static thread_local bool inSimpleRedraw = false;
	if(DualScreen::isEnabled() && inSimpleRedraw)
	{
		DualScreen::recordDiagnosticEvent(DualScreen::DiagnosticEvent::RedrawReentered);
		return; // recursive redraw is not a valid nested operation; preserve the outer frame
	}
	struct RedrawScope
	{
		bool & active;
		bool enabled;
		RedrawScope(bool & flag, bool on) : active(flag), enabled(on)
		{
			if(enabled)
			{
				active = true;
				DualScreen::recordRedrawStarted();
			}
		}
		~RedrawScope()
		{
			if(enabled)
			{
				DualScreen::recordRedrawFinished();
				active = false;
			}
		}
	} redrawScope(inSimpleRedraw, DualScreen::isEnabled());

	processPendingRedraws();

	if (totalRedrawRequested)
		totalRedrawImpl();
	else
		simpleRedrawImpl();

	totalRedrawRequested = false;
}

void WindowHandler::simpleRedrawImpl()
{
	Canvas target = ENGINE->screenHandler().getScreenCanvas();

	if(!windowsStack.empty())
	{
		auto * activeWindow = windowsStack.back().get();
		DualScreen::recordRedrawObject("active_window", typeid(*activeWindow).name(), activeWindow, 0, true);
		activeWindow->show(target); //blit active interface/window
	}

	if(overlay)
	{
		auto * overlayObject = overlay.get();
		DualScreen::recordRedrawObject("overlay", typeid(*overlayObject).name(), overlayObject, 0, true);
		overlayObject->showAll(target);
	}
}

void WindowHandler::onScreenResize()
{
	for(const auto & entry : windowsStack)
		entry->onScreenResize();

	totalRedraw();
}

void WindowHandler::onFrameRendered()
{
	disposed.clear();
}

size_t WindowHandler::count() const
{
	return windowsStack.size();
}

void WindowHandler::clear()
{
	if(!windowsStack.empty())
		windowsStack.back()->deactivate();

	windowsStack.clear();
	updateDualScreenPanelInput();
	disposed.clear();

	// covered windows reclaim their layers on redraw, and only the top one was deactivated
	for(size_t i = 0; i < static_cast<size_t>(GpuRenderLayer::COUNT); ++i)
		ENGINE->screenHandler().releaseLayer(static_cast<GpuRenderLayer>(i));
}

void WindowHandler::setOverlay(std::shared_ptr<IShowActivatable> newOverlay)
{
	if(overlay)
		overlay->deactivate();

	overlay = std::move(newOverlay);

	if(overlay)
		overlay->activate();

	totalRedraw();
}

std::vector<std::shared_ptr<IShowActivatable>> WindowHandler::detachAll()
{
	if(!windowsStack.empty())
		windowsStack.back()->deactivate();

	auto result = std::move(windowsStack);
	windowsStack.clear();
	updateDualScreenPanelInput();
	disposed.clear();
	return result;
}

void WindowHandler::attachAll(std::vector<std::shared_ptr<IShowActivatable>> windows)
{
	clear();

	windowsStack = std::move(windows);

	if(!windowsStack.empty())
		windowsStack.back()->activate();
	updateDualScreenPanelInput();

	totalRedraw();
}
