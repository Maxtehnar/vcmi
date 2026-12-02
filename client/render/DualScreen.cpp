/*
 * DualScreen.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "DualScreen.h"

#include <atomic>
#include <chrono>

#ifdef VCMI_ANDROID
#include <android/native_window.h>
#include <mutex>
#endif

namespace
{
std::atomic<bool> dualScreenEnabled{false};

#ifdef VCMI_ANDROID
std::mutex secondaryMutex;
ANativeWindow * secondaryWindow = nullptr;
int configuredWidth = 0;
int configuredHeight = 0;
std::atomic<bool> secondaryAttached{false};
std::chrono::steady_clock::time_point lastSecondaryPresent;
#endif
}

bool DualScreen::isEnabled()
{
	return dualScreenEnabled.load(std::memory_order_relaxed);
}

void DualScreen::setEnabled(bool enabled)
{
	dualScreenEnabled.store(enabled, std::memory_order_relaxed);
}

int DualScreen::panelWidth()
{
	return static_cast<int>(PAGE_WIDTH / PANEL_SCALE);
}

int DualScreen::panelHeight()
{
	return static_cast<int>(PAGE_HEIGHT / PANEL_SCALE);
}

float DualScreen::panelCanvasX(float windowX)
{
	return windowX / PANEL_SCALE;
}

float DualScreen::panelCanvasY(float windowY)
{
	return PAGE_HEIGHT + windowY / PANEL_SCALE;
}

#ifdef VCMI_ANDROID
void DualScreen::setSecondaryWindow(ANativeWindow * window)
{
	std::lock_guard<std::mutex> lock(secondaryMutex);

	if(secondaryWindow != nullptr)
		ANativeWindow_release(secondaryWindow);

	secondaryWindow = window;
	configuredWidth = 0;
	configuredHeight = 0;
	secondaryAttached.store(window != nullptr, std::memory_order_relaxed);
}
#endif

bool DualScreen::secondaryDue()
{
#ifdef VCMI_ANDROID
	if(!secondaryAttached.load(std::memory_order_relaxed))
		return false;

	const auto now = std::chrono::steady_clock::now();
	if(now - lastSecondaryPresent < std::chrono::milliseconds(SECONDARY_MIN_INTERVAL_MS))
		return false;

	lastSecondaryPresent = now;
	return true;
#else
	return false;
#endif
}

void DualScreen::presentSecondaryPage(const void * pagePixels, int width, int height, int pitchBytes, PixelOrder order)
{
#ifdef VCMI_ANDROID
	std::lock_guard<std::mutex> lock(secondaryMutex);

	if(secondaryWindow == nullptr || pagePixels == nullptr || width <= 0 || height <= 0)
		return;

	if(configuredWidth != width || configuredHeight != height)
	{
		// the compositor scales a buffer of this size to whatever size the view really has
		if(ANativeWindow_setBuffersGeometry(secondaryWindow, width, height, WINDOW_FORMAT_RGBA_8888) != 0)
			return;

		configuredWidth = width;
		configuredHeight = height;
	}

	ANativeWindow_Buffer buffer;
	if(ANativeWindow_lock(secondaryWindow, &buffer, nullptr) != 0)
		return;

	const int rows = std::min(height, static_cast<int>(buffer.height));
	const int columns = std::min(width, static_cast<int>(buffer.width));
	const uint8_t * source = static_cast<const uint8_t *>(pagePixels);

	for(int y = 0; y < rows; ++y)
	{
		const uint32_t * in = reinterpret_cast<const uint32_t *>(source + static_cast<size_t>(y) * pitchBytes);
		uint32_t * out = static_cast<uint32_t *>(buffer.bits) + static_cast<size_t>(y) * buffer.stride;

		if(order == PixelOrder::ABGR8888)
		{
			// already in the byte order of the window, only make sure that nothing is transparent
			for(int x = 0; x < columns; ++x)
				out[x] = in[x] | 0xFF000000u;
		}
		else
		{
			// SDL surface holds ARGB8888 words, the window wants R,G,B,A bytes (ABGR word)
			for(int x = 0; x < columns; ++x)
			{
				const uint32_t p = in[x];
				out[x] = 0xFF000000u | (p & 0x0000FF00u) | ((p >> 16) & 0xFFu) | ((p & 0xFFu) << 16);
			}
		}
	}

	ANativeWindow_unlockAndPost(secondaryWindow);
#else
	(void)pagePixels;
	(void)width;
	(void)height;
	(void)pitchBytes;
	(void)order;
#endif
}
