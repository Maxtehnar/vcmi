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
                        logGlobal->warn("Dual-screen presenter: ANativeWindow_setBuffersGeometry failed (%d)", result);
                }

                if (geometryConfigured)
                {
                    ANativeWindow_Buffer buffer;
                    const auto lockStart = std::chrono::steady_clock::now();
                    if (ANativeWindow_lock(window, &buffer, nullptr) == 0)
                    {
                        const auto copyStart = std::chrono::steady_clock::now();
                        const int rows = std::min(height, static_cast<int>(buffer.height));
                        const int columns = std::min(width, static_cast<int>(buffer.width));
                        const size_t rowBytes = static_cast<size_t>(width) * 4;
                        const uint8_t * source = pixels.data();

                        for (int y = 0; y < rows; ++y)
                        {
                            const uint32_t * in = reinterpret_cast<const uint32_t *>(source + static_cast<size_t>(y) * rowBytes);
                            uint32_t * out = static_cast<uint32_t *>(buffer.bits) + static_cast<size_t>(y) * buffer.stride;

                            if (order == DualScreen::PixelOrder::ABGR8888)
                            {
                                for (int x = 0; x < columns; ++x)
                                    out[x] = in[x] | 0xFF000000u;
                            }
                            else
                            {
                                // SDL ARGB8888 words -> RGBA bytes expected by WINDOW_FORMAT_RGBA_8888.
                                for (int x = 0; x < columns; ++x)
                                {
                                    const uint32_t p = in[x];
                                    out[x] = 0xFF000000u | (p & 0x0000FF00u) |
                                        ((p >> 16) & 0xFFu) | ((p & 0xFFu) << 16);
                                }
                            }
                        }

                        const auto postStart = std::chrono::steady_clock::now();
                        ANativeWindow_unlockAndPost(window);
                        const auto finished = std::chrono::steady_clock::now();
                        lockTotalMs += std::chrono::duration<double, std::milli>(copyStart - lockStart).count();
                        copyTotalMs += std::chrono::duration<double, std::milli>(postStart - copyStart).count();
                        postTotalMs += std::chrono::duration<double, std::milli>(finished - postStart).count();
                        ++presentedFrames;
                    }
                    else
                    {
                        ++lockFailures;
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
            logGlobal->info(
                "Dual-screen async presenter (%.1fs): presented=%llu, overwritten=%llu, lock_avg=%.2f ms, copy_avg=%.2f ms, post_avg=%.2f ms, lock_failures=%llu",
                elapsed,
                static_cast<unsigned long long>(presentedFrames),
                static_cast<unsigned long long>(overwritten),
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
    {
        std::lock_guard<std::mutex> lock(state.mutex);
        if (state.window == nullptr)
            return;
        workerStarted = state.workerStarted;
        if (workerStarted)
            frame.swap(state.sparePixels);
    }

    if (!workerStarted)
    {
        // Rare fallback if Android cannot create the presenter thread.
        ANativeWindow * window = nullptr;
        {
            std::lock_guard<std::mutex> lock(state.mutex);
            window = state.window;
            if (window != nullptr)
                ANativeWindow_acquire(window);
        }
        if (window == nullptr)
            return;

        if (ANativeWindow_setBuffersGeometry(window, width, height, WINDOW_FORMAT_RGBA_8888) == 0)
        {
            ANativeWindow_Buffer buffer;
            if (ANativeWindow_lock(window, &buffer, nullptr) == 0)
            {
                const int rows = std::min(height, static_cast<int>(buffer.height));
                const int columns = std::min(width, static_cast<int>(buffer.width));
                const uint8_t * source = static_cast<const uint8_t *>(pagePixels);
                for (int y = 0; y < rows; ++y)
                {
                    const uint32_t * in = reinterpret_cast<const uint32_t *>(source + static_cast<size_t>(y) * pitchBytes);
                    uint32_t * out = static_cast<uint32_t *>(buffer.bits) + static_cast<size_t>(y) * buffer.stride;
                    for (int x = 0; x < columns; ++x)
                    {
                        if (order == PixelOrder::ABGR8888)
                            out[x] = in[x] | 0xFF000000u;
                        else
                        {
                            const uint32_t p = in[x];
                            out[x] = 0xFF000000u | (p & 0x0000FF00u) |
                                ((p >> 16) & 0xFFu) | ((p & 0xFFu) << 16);
                        }
                    }
                }
                ANativeWindow_unlockAndPost(window);
            }
        }
        ANativeWindow_release(window);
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