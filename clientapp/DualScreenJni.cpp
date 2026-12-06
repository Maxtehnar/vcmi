/*
 * DualScreenJni.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"

#include "../client/render/DualScreen.h"

// This lives in the shared library target (not in a static library) so that the linker
// can not drop the JNI entry points as unreferenced.
#if defined(VCMI_ANDROID) && defined(VCMI_SDL3)

#include <jni.h>
#include <android/native_window_jni.h>

#include <SDL3/SDL.h>

#include <algorithm>

namespace
{
// all touch callbacks come from the Java UI thread of the second display
float lastX = 0.f;
float lastY = 0.f;
SDL_MouseButtonFlags pressedButtons = 0;

enum MouseAction : int
{
	MOTION = 0,
	LEFT_DOWN = 1,
	LEFT_UP = 2,
	RIGHT_DOWN = 3,
	RIGHT_UP = 4,
	MIDDLE_DOWN = 5, // dragging with the middle button pans the map, whatever the settings are
	MIDDLE_UP = 6
};

void pushMouseEvent(int action, float normalizedX, float normalizedY)
{
	// the second display shows the first page of the canvas (map, battles and all the windows)
	const float x = std::clamp(normalizedX, 0.f, 1.f) * (DualScreen::PAGE_WIDTH - 1);
	const float y = std::clamp(normalizedY, 0.f, 1.f) * (DualScreen::PAGE_HEIGHT - 1);

	SDL_Event event;
	SDL_zero(event);

	if(action == MOTION)
	{
		event.type = SDL_EVENT_MOUSE_MOTION;
		event.motion.which = DualScreen::INJECTED_MOUSE_ID;
		event.motion.state = pressedButtons;
		event.motion.x = x;
		event.motion.y = y;
		event.motion.xrel = x - lastX;
		event.motion.yrel = y - lastY;
	}
	else
	{
		const bool down = action == LEFT_DOWN || action == RIGHT_DOWN || action == MIDDLE_DOWN;
		const bool left = action == LEFT_DOWN || action == LEFT_UP;
		const bool middle = action == MIDDLE_DOWN || action == MIDDLE_UP;
		const SDL_MouseButtonFlags mask = left ? SDL_BUTTON_LMASK : (middle ? SDL_BUTTON_MMASK : SDL_BUTTON_RMASK);

		if(down)
			pressedButtons |= mask;
		else
			pressedButtons &= ~mask;

		event.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
		event.button.which = DualScreen::INJECTED_MOUSE_ID;
		event.button.button = left ? SDL_BUTTON_LEFT : (middle ? SDL_BUTTON_MIDDLE : SDL_BUTTON_RIGHT);
		event.button.down = down;
		event.button.clicks = 1;
		event.button.x = x;
		event.button.y = y;
	}

	lastX = x;
	lastY = y;
	SDL_PushEvent(&event);
}
}

extern "C"
{

JNIEXPORT void JNICALL Java_eu_vcmi_vcmi_DualScreenBridge_nativeSetEnabled(JNIEnv *, jclass, jboolean enabled)
{
	DualScreen::setEnabled(enabled == JNI_TRUE);
}

JNIEXPORT void JNICALL Java_eu_vcmi_vcmi_DualScreenBridge_nativeSetGpuCanvasEnabled(JNIEnv *, jclass, jboolean enabled)
{
    DualScreen::setGpuCanvasEnabled(enabled == JNI_TRUE);
}

JNIEXPORT void JNICALL Java_eu_vcmi_vcmi_DualScreenBridge_nativeSetSecondarySurface(JNIEnv * env, jclass, jobject surface)
{
	ANativeWindow * window = surface != nullptr ? ANativeWindow_fromSurface(env, surface) : nullptr;
	DualScreen::setSecondaryWindow(window);
}

JNIEXPORT void JNICALL Java_eu_vcmi_vcmi_DualScreenBridge_nativeSecondaryMouse(JNIEnv *, jclass, jint action, jfloat x, jfloat y)
{
	pushMouseEvent(action, x, y);
}

JNIEXPORT jlong JNICALL Java_eu_vcmi_vcmi_DualScreenDiagnostics_nativeFrameAgeMs(JNIEnv *, jclass)
{
	return static_cast<jlong>(DualScreen::frameAgeMs());
}

JNIEXPORT jstring JNICALL Java_eu_vcmi_vcmi_DualScreenDiagnostics_nativeDiagnosticsSnapshot(JNIEnv * env, jclass)
{
	const std::string snapshot = DualScreen::diagnosticsSnapshot();
	return env->NewStringUTF(snapshot.c_str());
}

}

#endif
