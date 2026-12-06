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

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <functional>
#include <sstream>
#include <string>
#include <thread>

#ifdef VCMI_ANDROID
#include <android/native_window.h>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <exception>
#include <mutex>
#include <new>
#include <thread>
#include <vector>
#endif

namespace
{
std::atomic<bool> dualScreenEnabled{false};
std::atomic<bool> dualScreenGpuCanvasEnabled{false};

// The Java watchdog may read these while the SDL thread is stuck in a driver call.
// The snapshot deliberately avoids SDL, GUI and presenter locks.
constexpr size_t diagnosticRingSize = 48;
struct DiagnosticEventRecord
{
	std::atomic<uint64_t> serial{0};
	std::atomic<uint64_t> timestampMs{0};
	std::atomic<uint32_t> code{0};
	std::atomic<uint32_t> threadHash{0};
};
std::array<DiagnosticEventRecord, diagnosticRingSize> diagnosticEvents{};
std::atomic<uint64_t> diagnosticEventCursor{0};
std::array<std::atomic<uint64_t>, 32> diagnosticEventCounts{};
std::atomic<uint32_t> diagnosticWindowDepth{0};
std::atomic<bool> diagnosticTopPopup{false};
std::atomic<uint64_t> diagnosticRedrawStartNs{0};
std::atomic<uint64_t> diagnosticRedrawCount{0};
std::atomic<uint64_t> diagnosticRedrawTotalUs{0};
std::atomic<uint64_t> diagnosticRedrawMaxUs{0};
std::atomic<uint64_t> diagnosticFrameCount{0};
std::atomic<uint64_t> diagnosticLastFrameNs{0};
std::atomic<uint64_t> diagnosticPresentStartNs{0};
std::atomic<uint64_t> diagnosticPresentTotalUs{0};
std::atomic<uint64_t> diagnosticPresentMaxUs{0};
std::atomic<uint32_t> diagnosticStageCode{0};
std::atomic<uint64_t> diagnosticStageStartNs{0};
std::atomic<const char *> diagnosticRedrawRootPhase{"none"};
std::atomic<const char *> diagnosticRedrawRootType{"none"};
std::atomic<uintptr_t> diagnosticRedrawRootAddress{0};
std::atomic<uint32_t> diagnosticRedrawRootIndex{0};
std::atomic<const char *> diagnosticRedrawPhase{"none"};
std::atomic<const char *> diagnosticRedrawObjectType{"none"};
std::atomic<uintptr_t> diagnosticRedrawObjectAddress{0};
std::atomic<uint32_t> diagnosticRedrawObjectIndex{0};

uint64_t diagnosticNowNs()
{
	return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count());
}

const char * diagnosticStageName(uint32_t code)
{
	switch(static_cast<DualScreen::DiagnosticStage>(code))
	{
		case DualScreen::DiagnosticStage::Idle: return "idle";
		case DualScreen::DiagnosticStage::WindowRedraw: return "window_redraw";
		case DualScreen::DiagnosticStage::WindowTransition: return "window_transition";
		case DualScreen::DiagnosticStage::TextureLock: return "texture_lock";
		case DualScreen::DiagnosticStage::TextureUpdateFallback: return "texture_update_fallback";
		case DualScreen::DiagnosticStage::TextureCopy: return "texture_copy";
		case DualScreen::DiagnosticStage::TextureUnlock: return "texture_unlock";
		case DualScreen::DiagnosticStage::CanvasSurfaceUpload: return "canvas_surface_upload";
		case DualScreen::DiagnosticStage::DualPresent: return "dual_present";
		case DualScreen::DiagnosticStage::GpuReadback: return "gpu_readback";
		case DualScreen::DiagnosticStage::SecondaryEnqueue: return "secondary_enqueue";
		case DualScreen::DiagnosticStage::CursorRender: return "cursor_render";
		case DualScreen::DiagnosticStage::RenderPresent: return "render_present";
		default: return "unknown";
	}
}

const char * diagnosticEventName(uint32_t code)
{
	switch(static_cast<DualScreen::DiagnosticEvent>(code))
	{
		case DualScreen::DiagnosticEvent::WindowPushStarted: return "window_push_started";
		case DualScreen::DiagnosticEvent::WindowPush: return "window_push";
		case DualScreen::DiagnosticEvent::PopupPushStarted: return "popup_push_started";
		case DualScreen::DiagnosticEvent::PopupPush: return "popup_push";
		case DualScreen::DiagnosticEvent::WindowPopStarted: return "window_pop_started";
		case DualScreen::DiagnosticEvent::WindowPop: return "window_pop";
		case DualScreen::DiagnosticEvent::PopupPopStarted: return "popup_pop_started";
		case DualScreen::DiagnosticEvent::PopupPop: return "popup_pop";
		case DualScreen::DiagnosticEvent::WindowPopManyStarted: return "window_pop_many_started";
		case DualScreen::DiagnosticEvent::WindowPopMany: return "window_pop_many";
		case DualScreen::DiagnosticEvent::PopupPopManyStarted: return "popup_pop_many_started";
		case DualScreen::DiagnosticEvent::PopupPopMany: return "popup_pop_many";
		case DualScreen::DiagnosticEvent::TotalRedrawRequested: return "total_redraw_requested";
		case DualScreen::DiagnosticEvent::RedrawReentered: return "redraw_reentered";
		case DualScreen::DiagnosticEvent::RedrawDeferred: return "redraw_deferred";
		case DualScreen::DiagnosticEvent::SecondarySurfaceAttached: return "secondary_surface_attached";
		case DualScreen::DiagnosticEvent::SecondarySurfaceDetached: return "secondary_surface_detached";
		case DualScreen::DiagnosticEvent::SecondaryWorkerUnavailable: return "secondary_worker_unavailable";
		case DualScreen::DiagnosticEvent::TextureLockFailed: return "texture_lock_failed";
		default: return "unknown";
	}
}

#ifdef VCMI_ANDROID
std::atomic<bool> secondaryAttached{false};
std::chrono::steady_clock::time_point lastSecondaryPresent;

// The secondary display must never block the SDL/game thread. Keep only the newest
// pending frame; if the display is slow, intermediate frames are deliberately dropped.
struct SecondaryPresenterState
{
    std::mutex mutex;
    std::condition_variable condition;
    ANativeWindow * window = nullptr; // owns the reference received from ANativeWindow_fromSurface
    uint64_t surfaceGeneration = 0;
    bool workerStarted = false;
    bool framePending = false;
    int pendingWidth = 0;
    int pendingHeight = 0;
    DualScreen::PixelOrder pendingOrder = DualScreen::PixelOrder::ARGB8888;
    uint64_t pendingGeneration = 0;
    std::vector<uint8_t> pendingPixels;
    std::vector<uint8_t> sparePixels;
    std::atomic<uint64_t> overwrittenFrames{0};
    std::atomic<uint64_t> unchangedFrames{0};
    uint64_t pendingHash = 0;
    uint64_t lastQueuedHash = 0;
    bool hasLastQueuedHash = false;
};

SecondaryPresenterState & presenterState()
{
    // Intentionally process-lifetime storage: the detached presenter thread may still be
    // waiting when Android tears down the Activity or the native library is unloaded.
    static SecondaryPresenterState * state = new SecondaryPresenterState();
    return *state;
}

void secondaryPresenterLoop()
{
    auto & state = presenterState();
    bool geometryAttempted = false;
    bool geometryConfigured = false;
    int configuredWidth = 0;
    int configuredHeight = 0;
    uint64_t configuredGeneration = 0;

    auto reportStart = std::chrono::steady_clock::now();
    uint64_t presentedFrames = 0;
    uint64_t lockFailures = 0;
    double lockTotalMs = 0.0;
    double copyTotalMs = 0.0;
    double postTotalMs = 0.0;

    for (;;)
    {
        std::vector<uint8_t> pixels;
        int width = 0;
        int height = 0;
        DualScreen::PixelOrder order = DualScreen::PixelOrder::ARGB8888;
        uint64_t generation = 0;
        uint64_t frameHash = 0;
        ANativeWindow * window = nullptr;

        {
            std::unique_lock<std::mutex> lock(state.mutex);
            state.condition.wait(lock, [&state]() { return state.framePending; });

            state.framePending = false;
            pixels.swap(state.pendingPixels);
            width = state.pendingWidth;
            height = state.pendingHeight;
            order = state.pendingOrder;
            generation = state.pendingGeneration;
            frameHash = state.pendingHash;
            window = state.window;
            if (window != nullptr)
                ANativeWindow_acquire(window);
        }

        if (window != nullptr && !pixels.empty())
        {
            bool stillCurrent = false;
            {
                std::lock_guard<std::mutex> lock(state.mutex);
                stillCurrent = state.window == window && state.surfaceGeneration == generation;
            }

            if (stillCurrent)
            {
                if (!geometryAttempted || configuredGeneration != generation ||
                    configuredWidth != width || configuredHeight != height)
                {
                    const int result = ANativeWindow_setBuffersGeometry(window, width, height, WINDOW_FORMAT_RGBA_8888);
                    geometryConfigured = result == 0;
                    geometryAttempted = true;
                    configuredGeneration = generation;
                    configuredWidth = width;
                    configuredHeight = height;
                    if (!geometryConfigured)
                    {
                        logGlobal->warn("Dual-screen presenter: ANativeWindow_setBuffersGeometry failed (%d)", result);
                        std::lock_guard<std::mutex> lock(state.mutex);
                        if (state.lastQueuedHash == frameHash)
                            state.hasLastQueuedHash = false;
                    }
                }

                if (geometryConfigured)
                {
                    ANativeWindow_Buffer buffer;
                    const auto lockStart = std::chrono::steady_clock::now();
                    if (ANativeWindow_lock(window, &buffer, nullptr) == 0)
                    {
                        const auto copyStart = std::chrono::steady_clock::now();
                        const int rows = static_cast<int>(buffer.height);
                        const int columns = static_cast<int>(buffer.width);
                        const size_t rowBytes = static_cast<size_t>(width) * 4;
                        const uint8_t * source = pixels.data();
                        if (buffer.width != width || buffer.height != height || buffer.format != WINDOW_FORMAT_RGBA_8888)
                            logGlobal->warn("Dual-screen presenter: buffer geometry/format differs (requested %dx%d, got %dx%d format=%d stride=%d)", width, height, columns, rows, buffer.format, buffer.stride);

                        // dirtyBounds is null, so overwrite the complete visible buffer, including
                        // any area outside the requested frame. This avoids stale buffer contents.
                        for (int y = 0; y < rows; ++y)
                        {
                            uint32_t * out = static_cast<uint32_t *>(buffer.bits) + static_cast<size_t>(y) * buffer.stride;
                            const uint32_t * in = y < height ? reinterpret_cast<const uint32_t *>(source + static_cast<size_t>(y) * rowBytes) : nullptr;
                            for (int x = 0; x < columns; ++x)
                            {
                                if (!in || x >= width)
                                {
                                    out[x] = 0xFF000000u;
                                    continue;
                                }
                                if (order == DualScreen::PixelOrder::ABGR8888)
                                    out[x] = in[x] | 0xFF000000u;
                                else
                                {
                                    const uint32_t p = in[x];
                                    out[x] = 0xFF000000u | (p & 0x0000FF00u) |
                                        ((p >> 16) & 0xFFu) | ((p & 0xFFu) << 16);
                                }
                            }
                        }

                        const auto postStart = std::chrono::steady_clock::now();
                        const int postResult = ANativeWindow_unlockAndPost(window);
                        const auto finished = std::chrono::steady_clock::now();
                        lockTotalMs += std::chrono::duration<double, std::milli>(copyStart - lockStart).count();
                        copyTotalMs += std::chrono::duration<double, std::milli>(postStart - copyStart).count();
                        postTotalMs += std::chrono::duration<double, std::milli>(finished - postStart).count();
                        if (postResult == 0)
                            ++presentedFrames;
                        else
                        {
                            ++lockFailures;
                            logGlobal->warn("Dual-screen presenter: ANativeWindow_unlockAndPost failed (%d)", postResult);
                            std::lock_guard<std::mutex> lock(state.mutex);
                            if (state.lastQueuedHash == frameHash)
                                state.hasLastQueuedHash = false;
                        }
                    }
                    else
                    {
                        ++lockFailures;
                        std::lock_guard<std::mutex> lock(state.mutex);
                        if (state.lastQueuedHash == frameHash)
                            state.hasLastQueuedHash = false;
                    }
                }
            }

            ANativeWindow_release(window);
        }

        {
            std::lock_guard<std::mutex> lock(state.mutex);
            if (state.sparePixels.empty())
                state.sparePixels.swap(pixels);
        }

        const auto now = std::chrono::steady_clock::now();
        const double elapsed = std::chrono::duration<double>(now - reportStart).count();
        if (elapsed >= 5.0)
        {
            const double divisor = std::max(1.0, static_cast<double>(presentedFrames));
            const uint64_t overwritten = state.overwrittenFrames.exchange(0, std::memory_order_relaxed);
            const uint64_t unchanged = state.unchangedFrames.exchange(0, std::memory_order_relaxed);
            logGlobal->info(
                "Dual-screen async presenter (%.1fs): presented=%llu, overwritten=%llu, unchanged=%llu, lock_avg=%.2f ms, copy_avg=%.2f ms, post_avg=%.2f ms, lock_failures=%llu",
                elapsed,
                static_cast<unsigned long long>(presentedFrames),
                static_cast<unsigned long long>(overwritten),
                static_cast<unsigned long long>(unchanged),
                lockTotalMs / divisor, copyTotalMs / divisor, postTotalMs / divisor,
                static_cast<unsigned long long>(lockFailures));
            reportStart = now;
            presentedFrames = 0;
            lockFailures = 0;
            lockTotalMs = 0.0;
            copyTotalMs = 0.0;
            postTotalMs = 0.0;
        }
    }
}
#endif
}

bool DualScreen::isEnabled()
{
    return dualScreenEnabled.load(std::memory_order_relaxed);
}

void DualScreen::setEnabled(bool enabled)
{
    dualScreenEnabled.store(enabled, std::memory_order_relaxed);
    if (!enabled)
        dualScreenGpuCanvasEnabled.store(false, std::memory_order_relaxed);
}

bool DualScreen::gpuCanvasEnabled()
{
    return dualScreenGpuCanvasEnabled.load(std::memory_order_relaxed);
}

void DualScreen::setGpuCanvasEnabled(bool enabled)
{
    dualScreenGpuCanvasEnabled.store(enabled, std::memory_order_relaxed);
}

void DualScreen::recordDiagnosticEvent(DiagnosticEvent event)
{
	const uint32_t code = static_cast<uint32_t>(event);
	if(code < diagnosticEventCounts.size())
		diagnosticEventCounts[code].fetch_add(1, std::memory_order_relaxed);

	const uint64_t serial = diagnosticEventCursor.fetch_add(1, std::memory_order_relaxed) + 1;
	auto & record = diagnosticEvents[(serial - 1) % diagnosticRingSize];
	// Mark the slot unavailable before replacing its payload. The reader validates
	// the serial both before and after reading the atomic fields.
	record.serial.store(0, std::memory_order_release);
	record.timestampMs.store(diagnosticNowNs() / 1000000, std::memory_order_relaxed);
	record.code.store(code, std::memory_order_relaxed);
	record.threadHash.store(static_cast<uint32_t>(std::hash<std::thread::id>{}(std::this_thread::get_id())), std::memory_order_relaxed);
	record.serial.store(serial, std::memory_order_release);
}

DualScreen::DiagnosticStage DualScreen::setDiagnosticStage(DiagnosticStage stage)
{
	const auto previous = static_cast<DiagnosticStage>(diagnosticStageCode.exchange(
		static_cast<uint32_t>(stage), std::memory_order_acq_rel));
	diagnosticStageStartNs.store(diagnosticNowNs(), std::memory_order_release);
	return previous;
}

void DualScreen::recordWindowStack(uint32_t depth, bool topIsPopup)
{
	diagnosticWindowDepth.store(depth, std::memory_order_relaxed);
	diagnosticTopPopup.store(topIsPopup, std::memory_order_relaxed);
}

void DualScreen::recordRedrawStarted()
{
	diagnosticRedrawStartNs.store(diagnosticNowNs(), std::memory_order_release);
	setDiagnosticStage(DiagnosticStage::WindowRedraw);
}

void DualScreen::recordRedrawFinished()
{
	const uint64_t now = diagnosticNowNs();
	const uint64_t start = diagnosticRedrawStartNs.exchange(0, std::memory_order_relaxed);
	if(start == 0 || now < start)
		return;
	setDiagnosticStage(DiagnosticStage::Idle);
	const uint64_t durationUs = (now - start) / 1000;
	diagnosticRedrawCount.fetch_add(1, std::memory_order_relaxed);
	diagnosticRedrawTotalUs.fetch_add(durationUs, std::memory_order_relaxed);
	uint64_t previousMax = diagnosticRedrawMaxUs.load(std::memory_order_relaxed);
	while(durationUs > previousMax && !diagnosticRedrawMaxUs.compare_exchange_weak(previousMax, durationUs, std::memory_order_relaxed))
	{
	}
}

bool DualScreen::isRedrawInProgress()
{
	return diagnosticRedrawStartNs.load(std::memory_order_acquire) != 0;
}

void DualScreen::recordRedrawObject(const char * phase, const char * typeName, const void * object, uint32_t index, bool rootObject)
{
	if(!isEnabled())
		return;

	if(rootObject)
	{
		diagnosticRedrawRootPhase.store(phase ? phase : "unknown", std::memory_order_relaxed);
		diagnosticRedrawRootType.store(typeName ? typeName : "unknown", std::memory_order_relaxed);
		diagnosticRedrawRootAddress.store(reinterpret_cast<uintptr_t>(object), std::memory_order_relaxed);
		diagnosticRedrawRootIndex.store(index, std::memory_order_relaxed);
	}
	diagnosticRedrawPhase.store(phase ? phase : "unknown", std::memory_order_relaxed);
	diagnosticRedrawObjectType.store(typeName ? typeName : "unknown", std::memory_order_relaxed);
	diagnosticRedrawObjectAddress.store(reinterpret_cast<uintptr_t>(object), std::memory_order_relaxed);
	diagnosticRedrawObjectIndex.store(index, std::memory_order_relaxed);
}

void DualScreen::recordPresentStarted()
{
	diagnosticPresentStartNs.store(diagnosticNowNs(), std::memory_order_release);
}

void DualScreen::recordFramePresented(double durationMs)
{
	const uint64_t now = diagnosticNowNs();
	diagnosticFrameCount.fetch_add(1, std::memory_order_relaxed);
	diagnosticLastFrameNs.store(now, std::memory_order_release);
	diagnosticPresentStartNs.store(0, std::memory_order_relaxed);
	const uint64_t durationUs = durationMs > 0.0 ? static_cast<uint64_t>(durationMs * 1000.0) : 0;
	diagnosticPresentTotalUs.fetch_add(durationUs, std::memory_order_relaxed);
	uint64_t previousMax = diagnosticPresentMaxUs.load(std::memory_order_relaxed);
	while(durationUs > previousMax && !diagnosticPresentMaxUs.compare_exchange_weak(previousMax, durationUs, std::memory_order_relaxed))
	{
	}
}

int64_t DualScreen::frameAgeMs()
{
	uint64_t reference = diagnosticLastFrameNs.load(std::memory_order_acquire);
	if(reference == 0)
		reference = diagnosticPresentStartNs.load(std::memory_order_acquire);
	if(reference == 0)
		return -1;
	return static_cast<int64_t>((diagnosticNowNs() - reference) / 1000000);
}

std::string DualScreen::diagnosticsSnapshot()
{
	std::ostringstream out;
	const uint64_t nowNs = diagnosticNowNs();
	const uint64_t frames = diagnosticFrameCount.load(std::memory_order_relaxed);
	const uint64_t redraws = diagnosticRedrawCount.load(std::memory_order_relaxed);
	const uint64_t redrawStart = diagnosticRedrawStartNs.load(std::memory_order_relaxed);
	const uint64_t presentStart = diagnosticPresentStartNs.load(std::memory_order_relaxed);
	const int64_t redrawInProgressMs = redrawStart != 0 && nowNs >= redrawStart ? static_cast<int64_t>((nowNs - redrawStart) / 1000000) : -1;
	const int64_t presentInProgressMs = presentStart != 0 && nowNs >= presentStart ? static_cast<int64_t>((nowNs - presentStart) / 1000000) : -1;
	const uint32_t stageCode = diagnosticStageCode.load(std::memory_order_acquire);
	const uint64_t stageStart = diagnosticStageStartNs.load(std::memory_order_relaxed);
	const int64_t stageAgeMs = stageCode != 0 && stageStart != 0 && nowNs >= stageStart ? static_cast<int64_t>((nowNs - stageStart) / 1000000) : -1;
	const char * redrawRootPhase = diagnosticRedrawRootPhase.load(std::memory_order_relaxed);
	const char * redrawRootType = diagnosticRedrawRootType.load(std::memory_order_relaxed);
	const char * redrawPhase = diagnosticRedrawPhase.load(std::memory_order_relaxed);
	const char * redrawObjectType = diagnosticRedrawObjectType.load(std::memory_order_relaxed);
	out << "native_stage=" << diagnosticStageName(stageCode) << '\n';
	out << "native_stage_age_ms=" << stageAgeMs << '\n';
	out << "dual_screen_enabled=" << (isEnabled() ? 1 : 0) << '\n';
	out << "gpu_canvas_enabled=" << (gpuCanvasEnabled() ? 1 : 0) << '\n';
	out << "window_depth=" << diagnosticWindowDepth.load(std::memory_order_relaxed) << '\n';
	out << "top_is_popup=" << (diagnosticTopPopup.load(std::memory_order_relaxed) ? 1 : 0) << '\n';
	out << "frame_count=" << frames << '\n';
	out << "frame_age_ms=" << frameAgeMs() << '\n';
	out << "redraw_in_progress_ms=" << redrawInProgressMs << '\n';
	out << "redraw_count=" << redraws << '\n';
	out << "redraw_avg_ms=" << (redraws ? static_cast<double>(diagnosticRedrawTotalUs.load(std::memory_order_relaxed)) / redraws / 1000.0 : 0.0) << '\n';
	out << "redraw_max_ms=" << static_cast<double>(diagnosticRedrawMaxUs.load(std::memory_order_relaxed)) / 1000.0 << '\n';
	out << "redraw_root_phase=" << (redrawRootPhase ? redrawRootPhase : "unknown") << '\n';
	out << "redraw_root_type=" << (redrawRootType ? redrawRootType : "unknown") << '\n';
	out << "redraw_root_address=0x" << std::hex << diagnosticRedrawRootAddress.load(std::memory_order_relaxed) << std::dec << '\n';
	out << "redraw_root_index=" << diagnosticRedrawRootIndex.load(std::memory_order_relaxed) << '\n';
	out << "redraw_phase=" << (redrawPhase ? redrawPhase : "unknown") << '\n';
	out << "redraw_object_type=" << (redrawObjectType ? redrawObjectType : "unknown") << '\n';
	out << "redraw_object_address=0x" << std::hex << diagnosticRedrawObjectAddress.load(std::memory_order_relaxed) << std::dec << '\n';
	out << "redraw_object_index=" << diagnosticRedrawObjectIndex.load(std::memory_order_relaxed) << '\n';
	out << "present_in_progress_ms=" << presentInProgressMs << '\n';
	out << "present_avg_ms=" << (frames ? static_cast<double>(diagnosticPresentTotalUs.load(std::memory_order_relaxed)) / frames / 1000.0 : 0.0) << '\n';
	out << "present_max_ms=" << static_cast<double>(diagnosticPresentMaxUs.load(std::memory_order_relaxed)) / 1000.0 << '\n';
	for(uint32_t code = 1; code < diagnosticEventCounts.size(); ++code)
	{
		const uint64_t count = diagnosticEventCounts[code].load(std::memory_order_relaxed);
		if(count)
			out << "event_count." << diagnosticEventName(code) << '=' << count << '\n';
	}
	const uint64_t lastSerial = diagnosticEventCursor.load(std::memory_order_acquire);
	const uint64_t firstSerial = lastSerial > diagnosticRingSize ? lastSerial - diagnosticRingSize + 1 : 1;
	out << "recent_events_begin\n";
	for(uint64_t serial = firstSerial; serial <= lastSerial && lastSerial != 0; ++serial)
	{
		const auto & record = diagnosticEvents[(serial - 1) % diagnosticRingSize];
		const uint64_t before = record.serial.load(std::memory_order_acquire);
		if(before != serial)
			continue;
		const uint64_t timestamp = record.timestampMs.load(std::memory_order_relaxed);
		const uint32_t code = record.code.load(std::memory_order_relaxed);
		const uint32_t threadHash = record.threadHash.load(std::memory_order_relaxed);
		if(record.serial.load(std::memory_order_acquire) != before)
			continue;
		out << serial << ' ' << timestamp << "ms " << diagnosticEventName(code)
			<< " thread_hash=" << threadHash << '\n';
	}
	out << "recent_events_end\n";
	return out.str();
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
	return std::clamp(windowX / PANEL_SCALE, 0.f, static_cast<float>(panelWidth() - 1));
}

float DualScreen::panelCanvasY(float windowY)
{
	return PAGE_HEIGHT + std::clamp(windowY / PANEL_SCALE, 0.f, static_cast<float>(panelHeight() - 1));
}

#ifdef VCMI_ANDROID
void DualScreen::setSecondaryWindow(ANativeWindow * window)
{
	recordDiagnosticEvent(window != nullptr ? DiagnosticEvent::SecondarySurfaceAttached : DiagnosticEvent::SecondarySurfaceDetached);
    auto & state = presenterState();
    ANativeWindow * previousWindow = nullptr;
    bool startWorker = false;

    {
        std::lock_guard<std::mutex> lock(state.mutex);
        previousWindow = state.window;
        state.window = window;
        ++state.surfaceGeneration;
        state.framePending = false;
        state.pendingPixels.clear();
        state.pendingWidth = 0;
        state.pendingHeight = 0;
        state.hasLastQueuedHash = false;
        state.lastQueuedHash = 0;
        secondaryAttached.store(window != nullptr, std::memory_order_relaxed);

        if (window != nullptr && !state.workerStarted)
        {
            state.workerStarted = true;
            startWorker = true;
        }
    }

    if (previousWindow != nullptr)
        ANativeWindow_release(previousWindow);

    if (startWorker)
    {
        try
        {
            std::thread(secondaryPresenterLoop).detach();
        }
        catch (const std::exception & error)
        {
            std::lock_guard<std::mutex> lock(state.mutex);
            state.workerStarted = false;
            state.framePending = false;
            state.pendingPixels.clear();
            logGlobal->error("Dual-screen presenter worker could not start: %s", error.what());
        }
    }
}
#endif

bool DualScreen::secondaryDue()
{
#ifdef VCMI_ANDROID
    if (!secondaryAttached.load(std::memory_order_relaxed))
        return false;

    const auto now = std::chrono::steady_clock::now();
    if (now - lastSecondaryPresent < std::chrono::milliseconds(SECONDARY_MIN_INTERVAL_MS))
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
    if (pagePixels == nullptr || width <= 0 || height <= 0 || pitchBytes < width * 4 ||
        !secondaryAttached.load(std::memory_order_relaxed))
        return;

    auto & state = presenterState();
    std::vector<uint8_t> frame;
    bool workerStarted = false;

    // Hash only the active pixels, not pitch padding. The upper display is capped at 25 Hz,
    // so this avoids both the second copy and ANativeWindow post when the page is unchanged.
    uint64_t frameHash = 1469598103934665603ULL;
    const uint64_t hashMeta[] = { static_cast<uint64_t>(width), static_cast<uint64_t>(height), static_cast<uint64_t>(order) };
    for (uint64_t value : hashMeta)
    {
        frameHash ^= value;
        frameHash *= 1099511628211ULL;
    }
    const auto * hashSource = static_cast<const uint8_t *>(pagePixels);
    const size_t hashRowBytes = static_cast<size_t>(width) * 4;
    for (int y = 0; y < height; ++y)
    {
        const uint8_t * row = hashSource + static_cast<size_t>(y) * pitchBytes;
        size_t x = 0;
        // Hash 64-bit chunks so the 25 Hz dirty check does not become a byte-at-a-time hotspot.
        for (; x + sizeof(uint64_t) <= hashRowBytes; x += sizeof(uint64_t))
        {
            uint64_t word = 0;
            std::memcpy(&word, row + x, sizeof(word));
            frameHash ^= word;
            frameHash *= 1099511628211ULL;
        }
        for (; x < hashRowBytes; ++x)
        {
            frameHash ^= row[x];
            frameHash *= 1099511628211ULL;
        }
    }

    {
        std::lock_guard<std::mutex> lock(state.mutex);
        if (state.window == nullptr)
            return;
        if (state.hasLastQueuedHash && state.lastQueuedHash == frameHash)
        {
            state.unchangedFrames.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        workerStarted = state.workerStarted;
        if (workerStarted)
            frame.swap(state.sparePixels);
    }

    if (!workerStarted)
    {
		// Never perform ANativeWindow_lock/unlockAndPost on the SDL/game thread.
		// Degrade the secondary view rather than allowing a failed worker to freeze gameplay.
		static std::atomic<bool> warningIssued{false};
		if(!warningIssued.exchange(true, std::memory_order_relaxed))
		{
			recordDiagnosticEvent(DiagnosticEvent::SecondaryWorkerUnavailable);
			logGlobal->error("Dual-screen presenter worker unavailable; dropping secondary frames to protect SDL thread");
		}
        return;
    }

    const size_t rowBytes = static_cast<size_t>(width) * 4;
    const size_t frameBytes = rowBytes * static_cast<size_t>(height);
    try
    {
        frame.resize(frameBytes);
    }
    catch (const std::bad_alloc &)
    {
        std::lock_guard<std::mutex> lock(state.mutex);
        if (state.sparePixels.empty())
            state.sparePixels.swap(frame);
        return;
    }

    const uint8_t * source = static_cast<const uint8_t *>(pagePixels);
    for (int y = 0; y < height; ++y)
        std::memcpy(frame.data() + static_cast<size_t>(y) * rowBytes,
            source + static_cast<size_t>(y) * pitchBytes, rowBytes);

    {
        std::lock_guard<std::mutex> lock(state.mutex);
        if (state.window == nullptr)
        {
            if (state.sparePixels.empty())
                state.sparePixels.swap(frame);
            return;
        }

        if (state.framePending)
            state.overwrittenFrames.fetch_add(1, std::memory_order_relaxed);

        // Replacing a pending frame is intentional: the presenter always shows the newest state.
        state.pendingPixels.swap(frame);
        if (state.sparePixels.empty())
            state.sparePixels.swap(frame);
        state.pendingWidth = width;
        state.pendingHeight = height;
        state.pendingOrder = order;
        state.pendingGeneration = state.surfaceGeneration;
        state.pendingHash = frameHash;
        state.lastQueuedHash = frameHash;
        state.hasLastQueuedHash = true;
        state.framePending = true;
    }
    state.condition.notify_one();
#else
    (void)pagePixels;
    (void)width;
    (void)height;
    (void)pitchBytes;
    (void)order;
#endif
}
