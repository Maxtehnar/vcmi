/*
 * DualScreen.h, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

#include "../../Global.h"

#include <cstdint>
#include <string>

#ifdef VCMI_ANDROID
struct ANativeWindow;
#endif

/// Dual display mode for handhelds with two screens (e.g. Anbernic RG DS).
///
/// The game renders into one tall canvas made of two stacked pages of the classic 800x600 size:
///  - page 1 (y 0..600): the adventure map, battles, towns and every other window.
///    It is copied to a surface that the Java side puts on the second display (the upper screen on RG DS).
///  - page 2 (y 600..): the control panel (minimap, heroes, towns, buttons, info box).
///    Its top left PANEL_SCALE-times smaller part is stretched over the main window (the lower screen on RG DS).
/// Windows, menus and battles keep thinking the screen is a single page, only
/// the adventure map interface uses the whole canvas (see GameEngine::canvasDimensions).
class DualScreen
{
public:
	/// Logical size of one page
	static constexpr int PAGE_WIDTH = 800;
	static constexpr int PAGE_HEIGHT = 600;
	/// The panel is laid out in a (PAGE_WIDTH / PANEL_SCALE) x (PAGE_HEIGHT / PANEL_SCALE) area and enlarged by this factor
	static constexpr float PANEL_SCALE = 1.5f;
	/// SDL mouse id of events that are injected from the second display
	static constexpr uint32_t INJECTED_MOUSE_ID = 0x44534331;
	/// The second display is refreshed at most once per this many milliseconds.
	/// A 25 Hz cap reduces repeated GPU-to-CPU readbacks on low-power handhelds;
	/// the main display continues to render at its normal frame rate.
	static constexpr int SECONDARY_MIN_INTERVAL_MS = 40;

	/// Order of the bytes of the pixels that are handed to presentSecondaryPage
	enum class PixelOrder
	{
		ARGB8888, // SDL surface of the software path
		ABGR8888  // bytes R,G,B,A - what OpenGL read back returns, same as the target window
	};

	/// true if the second display is available and dual mode was requested by the Java side
	static bool isEnabled();
static void setEnabled(bool enabled);
	/// Opt-in experimental GPU canvas path. Disabled by default; enable with dualscreen.gpu.on.
	static bool gpuCanvasEnabled();
	static void setGpuCanvasEnabled(bool enabled);

	/// Lightweight diagnostics shared with the Android-side watchdog.
	enum class DiagnosticEvent : uint32_t
	{
		WindowPushStarted = 1,
		WindowPush,
		PopupPushStarted,
		PopupPush,
		WindowPopStarted,
		WindowPop,
		PopupPopStarted,
		PopupPop,
		WindowPopManyStarted,
		WindowPopMany,
		PopupPopManyStarted,
		PopupPopMany,
		TotalRedrawRequested,
		RedrawReentered,
		RedrawDeferred,
		SecondarySurfaceAttached,
		SecondarySurfaceDetached,
		SecondaryWorkerUnavailable,
		TextureLockFailed
	};
	enum class DiagnosticStage : uint32_t
	{
		Idle = 0,
		WindowRedraw,
		WindowTransition,
		TextureLock,
		TextureUpdateFallback,
		TextureCopy,
		TextureUnlock,
		CanvasSurfaceUpload,
		DualPresent,
		GpuReadback,
		SecondaryEnqueue,
		CursorRender,
		RenderPresent
	};
	static void recordDiagnosticEvent(DiagnosticEvent event);
	static DiagnosticStage setDiagnosticStage(DiagnosticStage stage);
	static void recordWindowStack(uint32_t depth, bool topIsPopup);
	static void recordRedrawStarted();
	static void recordRedrawFinished();
	static bool isRedrawInProgress();
	static void recordRedrawObject(const char * phase, const char * typeName, const void * object, uint32_t index, bool rootObject);
	static void recordPresentStarted();
	static void recordFramePresented(double durationMs);
	/// Returns -1 until the first frame/present has started, otherwise milliseconds since it.
	static int64_t frameAgeMs();
	/// A lock-free snapshot safe to request from the Java watchdog thread.
	static std::string diagnosticsSnapshot();

	/// size of the panel area in canvas units (what the real touches of the main window cover)
	static int panelWidth();
	static int panelHeight();

	/// Converts a position in the logical space of the main window to canvas coordinates of the panel
	static float panelCanvasX(float windowX);
	static float panelCanvasY(float windowY);

#ifdef VCMI_ANDROID
	/// Takes over the reference to the window. Pass nullptr to detach the second display.
	static void setSecondaryWindow(ANativeWindow * window);
#endif

	/// true if the second display exists and it is time to refresh it (rate limited), so the
	/// caller can skip an expensive readback of the frame otherwise
	static bool secondaryDue();

	/// Copies the first page (pixels of PAGE_WIDTH x PAGE_HEIGHT, starting at the first row) to the second display
	static void presentSecondaryPage(const void * pagePixels, int width, int height, int pitchBytes, PixelOrder order);
};
