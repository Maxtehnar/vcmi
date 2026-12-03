package eu.vcmi.vcmi;

import android.app.Activity;
import android.content.Context;
import android.content.pm.PackageInfo;
import android.hardware.display.DisplayManager;
import android.os.Handler;
import android.os.Build;
import android.os.Environment;
import android.os.Process;
import android.os.Looper;
import android.os.SystemClock;
import android.util.Log;
import android.view.Display;

import java.io.BufferedInputStream;
import java.io.BufferedOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.text.SimpleDateFormat;
import java.util.Date;
import java.util.Locale;
import java.util.Map;
import java.util.TimeZone;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.TimeUnit;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;

/**
 * RG DS hang diagnostics. The watchdog and capture worker run outside SDL and the Android UI
 * thread. Native snapshots use atomics only and never enter SDL, GUI, or presenter mutexes.
 */
final class DualScreenDiagnostics {
    private static final String TAG = "VCMI-DualDiag";
    private static final long WATCHDOG_INTERVAL_MS = 1000L;
    private static final long STALL_THRESHOLD_MS = 6000L;
    private static final long SECOND_CAPTURE_THRESHOLD_MS = 14000L;
    private static final long FIRST_FRAME_GRACE_MS = 90000L;
    private static final long COMMAND_TIMEOUT_MS = 3000L;

    private static final ExecutorService CAPTURE_EXECUTOR = Executors.newSingleThreadExecutor(runnable -> {
        final Thread thread = new Thread(runnable, "VCMI-DualDiagCapture");
        thread.setDaemon(true);
        return thread;
    });
    // Startup system checks use a separate worker so they cannot delay a hang capture.
    private static final ExecutorService STARTUP_EXECUTOR = Executors.newSingleThreadExecutor(runnable -> {
        final Thread thread = new Thread(runnable, "VCMI-DualDiagStartup");
        thread.setDaemon(true);
        return thread;
    });

    private static volatile Context appContext;
    private static volatile File outputRoot;
    private static volatile boolean foreground = true;
    private static volatile boolean monitorDualScreen;
    private static volatile boolean started;
    private static volatile boolean stallActive;
    private static volatile int capturesForIncident;
    private static volatile long watchStartedAtMs;

    private static native long nativeFrameAgeMs();
    private static native String nativeDiagnosticsSnapshot();

    private DualScreenDiagnostics() {
    }

    static synchronized void start(final Activity activity, final boolean dualScreenExpected) {
        if (started) {
            setDualScreenExpected(dualScreenExpected);
            return;
        }

        appContext = activity.getApplicationContext();
        monitorDualScreen = dualScreenExpected;
        watchStartedAtMs = SystemClock.elapsedRealtime();
        started = true;

        // Storage probing and startup-file I/O must not delay the SDL/Activity startup path.
        CAPTURE_EXECUTOR.execute(() -> {
            outputRoot = chooseOutputDirectory(appContext);
            final File root = outputRoot;
            if (root == null)
                return;
            writeText(new File(root, "startup_" + timestamp() + ".txt"),
                    buildStartupReport(appContext, monitorDualScreen));
            appendTimeline("VCMI started; dualScreenExpected=" + monitorDualScreen
                    + "; output=" + root.getAbsolutePath());
            Log.i(TAG, "Diagnostics output: " + root.getAbsolutePath());
            STARTUP_EXECUTOR.execute(() -> captureStartupChecks(root));
            registerDisplayListener(appContext);
        });

        watchdogThread = new Thread(DualScreenDiagnostics::watchLoop, "VCMI-DualDiagWatchdog");
        watchdogThread.setDaemon(true);
        watchdogThread.start();
    }

    private static Thread watchdogThread;

    static void setDualScreenExpected(final boolean value) {
        monitorDualScreen = value;
        note("dualScreenExpected=" + value);
    }

    static void setForeground(final boolean value) {
        if (foreground != value)
            note("activity_foreground=" + value);
        if (!value && monitorDualScreen) {
            // B may send the Activity to the background while the SDL thread is already
            // stalled. Take the pending snapshot before disabling foreground sampling.
            final long ageMs = safeFrameAgeMs();
            if (ageMs >= SECOND_CAPTURE_THRESHOLD_MS) {
                if (capturesForIncident == 0) {
                    capturesForIncident = 1;
                    CAPTURE_EXECUTOR.execute(() -> captureIncident(1, ageMs));
                }
                if (capturesForIncident == 1) {
                    capturesForIncident = 2;
                    CAPTURE_EXECUTOR.execute(() -> captureIncident(2, ageMs));
                }
            } else if (ageMs >= STALL_THRESHOLD_MS && capturesForIncident == 0) {
                capturesForIncident = 1;
                CAPTURE_EXECUTOR.execute(() -> captureIncident(1, ageMs));
            }
        }
        foreground = value;
        if (!value)
            stallActive = false;
        else
            capturesForIncident = 0;
    }

    static void note(final String message) {
        Log.i(TAG, message);
        // Surface/display callbacks can run on the UI thread; never write to the SD card there.
        CAPTURE_EXECUTOR.execute(() -> appendTimeline(message));
    }

    private static void registerDisplayListener(final Context context) {
        try {
            final DisplayManager manager = (DisplayManager) context.getSystemService(Context.DISPLAY_SERVICE);
            if (manager == null)
                return;
            manager.registerDisplayListener(new DisplayManager.DisplayListener() {
                @Override
                public void onDisplayAdded(final int displayId) {
                    noteDisplayChange(manager, "added", displayId);
                }

                @Override
                public void onDisplayChanged(final int displayId) {
                    noteDisplayChange(manager, "changed", displayId);
                }

                @Override
                public void onDisplayRemoved(final int displayId) {
                    note("display_removed id=" + displayId);
                }
            }, new Handler(Looper.getMainLooper()));
            note("display_listener_registered");
        } catch (final Exception error) {
            note("display_listener_failed: " + error);
        }
    }

    private static void noteDisplayChange(final DisplayManager manager, final String action, final int displayId) {
        final Display display = manager.getDisplay(displayId);
        if (display == null) {
            note("display_" + action + " id=" + displayId + " details=unavailable");
            return;
        }
        note("display_" + action + " id=" + displayId + " name=" + display.getName()
                + " valid=" + display.isValid() + " refresh_hz=" + display.getRefreshRate());
    }

    private static void watchLoop() {
        while (!Thread.currentThread().isInterrupted()) {
            SystemClock.sleep(WATCHDOG_INTERVAL_MS);
            if (!foreground || !monitorDualScreen || outputRoot == null)
                continue;

            long ageMs = safeFrameAgeMs();
            if (ageMs < 0) {
                final long sinceStart = SystemClock.elapsedRealtime() - watchStartedAtMs;
                if (sinceStart < FIRST_FRAME_GRACE_MS)
                    continue;
                ageMs = sinceStart;
                if (!stallActive)
                    note("No completed SDL frame observed within first-frame grace period");
            }

            if (ageMs >= STALL_THRESHOLD_MS) {
                if (!stallActive) {
                    stallActive = true;
                    capturesForIncident = 0;
                    note("STALL detected; frameAgeMs=" + ageMs);
                    Log.e(TAG, "No completed SDL frame for " + ageMs + " ms");
                }

                if (capturesForIncident == 0 && ageMs >= STALL_THRESHOLD_MS) {
                    capturesForIncident = 1;
                    final long capturedAge = ageMs;
                    CAPTURE_EXECUTOR.execute(() -> captureIncident(1, capturedAge));
                } else if (capturesForIncident == 1 && ageMs >= SECOND_CAPTURE_THRESHOLD_MS) {
                    capturesForIncident = 2;
                    final long capturedAge = ageMs;
                    CAPTURE_EXECUTOR.execute(() -> captureIncident(2, capturedAge));
                }
            } else if (stallActive && ageMs < 1800L) {
                note("STALL recovered; frameAgeMs=" + ageMs);
                Log.i(TAG, "Frame heartbeat recovered");
                stallActive = false;
                capturesForIncident = 0;
            }
        }
    }

    private static long safeFrameAgeMs() {
        try {
            return nativeFrameAgeMs();
        } catch (final LinkageError | RuntimeException error) {
            note("nativeFrameAgeMs unavailable: " + error);
            monitorDualScreen = false;
            return -1;
        }
    }

    private static String safeNativeSnapshot() {
        try {
            final String result = nativeDiagnosticsSnapshot();
            return result == null ? "native snapshot returned null\n" : result;
        } catch (final LinkageError | RuntimeException error) {
            return "native snapshot unavailable: " + error + "\n";
        }
    }


    private static void captureStartupChecks(final File root) {
        final String stamp = timestamp();
        final File work = new File(root, "startup_checks_" + stamp);
        if (!work.mkdirs()) {
            appendTimeline("Could not create startup check directory: " + work);
            return;
        }
        try {
            captureCommand(work, "getprop", "getprop");
            captureCommand(work, "display", "dumpsys", "display");
            captureCommand(work, "window_displays", "dumpsys", "window", "displays");
            captureCommand(work, "surfaceflinger_list", "dumpsys", "SurfaceFlinger", "--list");
            captureCommand(work, "logcat_startup", "logcat", "-b", "all", "-d", "-v", "threadtime", "-t", "3000");
            captureCommand(work, "storage_df", "df", "-h");
            final File archive = new File(root, "startup_checks_" + stamp + ".zip");
            zipDirectory(work, archive);
            appendTimeline("Startup checks saved: " + archive.getAbsolutePath()
                    + " (" + archive.length() + " bytes)");
        } catch (final IOException error) {
            appendTimeline("Startup checks/ZIP failed: " + error);
            writeText(new File(root, "startup_checks_failed_" + stamp + ".txt"), error.toString());
        } finally {
            deleteRecursively(work);
        }
    }

    private static void captureIncident(final int stage, final long frameAgeMs) {
        final File root = outputRoot;
        if (root == null)
            return;

        final String stamp = timestamp();
        final File work = new File(root, "capture_" + stamp + "_stage" + stage);
        if (!work.mkdirs()) {
            appendTimeline("Could not create capture directory: " + work);
            return;
        }

        try {
            writeText(new File(work, "capture_info.txt"),
                    "stage=" + stage + "\ncaptured_at=" + stamp + "\nframe_age_ms=" + frameAgeMs
                            + "\nforeground=" + foreground + "\ndual_screen_expected=" + monitorDualScreen + "\n");
            writeText(new File(work, "native_state.txt"), safeNativeSnapshot());
            writeText(new File(work, "java_threads.txt"), dumpJavaThreads());
            writeText(new File(work, "device_state.txt"), buildStartupReport(appContext, monitorDualScreen));

            final int pid = Process.myPid();
            final String packageName = appContext.getPackageName();
            // Fast process-local evidence is taken first, before any potentially slow system dumps.
            captureCommand(work, "native_backtrace_debuggerd", "debuggerd", "-b", Integer.toString(pid));
            captureCommand(work, "top_threads", "top", "-H", "-b", "-n", "2", "-d", "1", "-p", Integer.toString(pid));
            captureCommand(work, "proc_threads", "/system/bin/sh", "-c",
                    "PID=" + pid + "; for t in /proc/$PID/task/*; do "
                            + "[ -d \"$t\" ] || continue; echo ==== $t ====; "
                            + "cat $t/comm 2>&1; cat $t/wchan 2>&1; cat $t/stat 2>&1; done");
            captureCommand(work, "proc_status", "/system/bin/sh", "-c",
                    "cat /proc/" + pid + "/status 2>&1; echo ==== limits ====; cat /proc/"
                            + pid + "/limits 2>&1; echo ==== cmdline ====; cat /proc/" + pid + "/cmdline 2>&1");
            captureCommand(work, "proc_cpu", "/system/bin/sh", "-c", "cat /proc/stat; echo ==== uptime ====; cat /proc/uptime");
            captureCommand(work, "logcat_all", "logcat", "-b", "all", "-d", "-v", "threadtime", "-t", "12000");
            captureCommand(work, "logcat_crash", "logcat", "-b", "crash", "-d", "-v", "threadtime", "-t", "3000");

            if (stage >= 2) {
                captureCommand(work, "getprop", "getprop");
                captureCommand(work, "display", "dumpsys", "display");
                captureCommand(work, "window_displays", "dumpsys", "window", "displays");
                captureCommand(work, "input", "dumpsys", "input");
                captureCommand(work, "surfaceflinger_list", "dumpsys", "SurfaceFlinger", "--list");
                captureCommand(work, "surfaceflinger", "dumpsys", "SurfaceFlinger");
                captureCommand(work, "gfxinfo", "dumpsys", "gfxinfo", packageName);
                captureCommand(work, "meminfo", "dumpsys", "meminfo", packageName);
                captureCommand(work, "activity", "dumpsys", "activity", "activities");
                captureCommand(work, "thermal", "dumpsys", "thermalservice");
                captureCommand(work, "power", "dumpsys", "power");
            }

            final File archive = new File(root, "hang_" + stamp + "_stage" + stage + ".zip");
            zipDirectory(work, archive);
            appendTimeline("Wrote " + archive.getAbsolutePath() + " (" + archive.length() + " bytes)");
            Log.e(TAG, "Hang package saved: " + archive.getAbsolutePath());
        } catch (final IOException error) {
            appendTimeline("Capture/ZIP failed: " + error);
            writeText(new File(root, "capture_failed_" + stamp + ".txt"), error.toString());
        } finally {
            deleteRecursively(work);
        }
    }

    private static void captureCommand(final File directory, final String name, final String... command) {
        final File output = new File(directory, name + ".txt");
        try {
            final java.lang.Process process = new ProcessBuilder(command)
                    .redirectErrorStream(true)
                    .redirectOutput(output)
                    .start();
            final long deadline = SystemClock.elapsedRealtime() + COMMAND_TIMEOUT_MS;
            boolean exited = false;
            int exitCode = -1;
            while (SystemClock.elapsedRealtime() < deadline) {
                try {
                    exitCode = process.exitValue();
                    exited = true;
                    break;
                } catch (final IllegalThreadStateException stillRunning) {
                    SystemClock.sleep(100L);
                }
            }
            if (!exited) {
                process.destroy();
                appendText(output, "\n[VCMI-DualDiag: command timed out after " + COMMAND_TIMEOUT_MS + " ms]\n");
            } else {
                appendText(output, "\n[VCMI-DualDiag: exit_code=" + exitCode + "]\n");
            }
        } catch (final Exception error) {
            writeText(output, "[VCMI-DualDiag: command failed: " + error + "]\n");
        }
    }

    private static String dumpJavaThreads() {
        final StringBuilder result = new StringBuilder();
        result.append("captured_at=").append(timestamp()).append('\n');
        for (final Map.Entry<Thread, StackTraceElement[]> entry : Thread.getAllStackTraces().entrySet()) {
            final Thread thread = entry.getKey();
            result.append("\n=== ").append(thread.getName())
                    .append(" id=").append(thread.getId())
                    .append(" state=").append(thread.getState()).append(" ===\n");
            for (final StackTraceElement frame : entry.getValue())
                result.append("  at ").append(frame).append('\n');
        }
        return result.toString();
    }

    private static String buildStartupReport(final Context context, final boolean dualScreenExpected) {
        final StringBuilder out = new StringBuilder();
        out.append("VCMI RG DS V11 diagnostic report\n");
        out.append("captured_at=").append(timestamp()).append('\n');
        out.append("package=").append(context.getPackageName()).append('\n');
        out.append("pid=").append(Process.myPid()).append('\n');
        out.append("dual_screen_expected=").append(dualScreenExpected).append('\n');
        out.append("manufacturer=").append(Build.MANUFACTURER).append('\n');
        out.append("model=").append(Build.MODEL).append('\n');
        out.append("device=").append(Build.DEVICE).append('\n');
        out.append("product=").append(Build.PRODUCT).append('\n');
        out.append("build_display=").append(Build.DISPLAY).append('\n');
        out.append("android_release=").append(Build.VERSION.RELEASE).append('\n');
        out.append("sdk_int=").append(Build.VERSION.SDK_INT).append('\n');
        try {
            final PackageInfo packageInfo = context.getPackageManager().getPackageInfo(context.getPackageName(), 0);
            out.append("version_name=").append(packageInfo.versionName).append('\n');
            out.append("version_code=").append(packageInfo.versionCode).append('\n');
        } catch (final Exception error) {
            out.append("package_info_error=").append(error).append('\n');
        }

        out.append("\n--- external app directories ---\n");
        final File[] directories = Build.VERSION.SDK_INT >= Build.VERSION_CODES.KITKAT
                ? context.getExternalFilesDirs(null) : new File[]{context.getExternalFilesDir(null)};
        if (directories != null) {
            for (int i = 0; i < directories.length; ++i) {
                final File directory = directories[i];
                if (directory == null) {
                    out.append(i).append("=null\n");
                    continue;
                }
                out.append(i).append('=').append(directory.getAbsolutePath())
                        .append(" removable=").append(isRemovable(directory))
                        .append(" state=").append(externalState(directory))
                        .append(" usable_bytes=").append(directory.getUsableSpace()).append('\n');
            }
        }
        out.append("selected_diagnostics_path=")
                .append(outputRoot == null ? "unavailable" : outputRoot.getAbsolutePath()).append('\n');
        out.append("native_snapshot:\n").append(safeNativeSnapshot());

        out.append("\n--- Android displays ---\n");
        try {
            final DisplayManager manager = (DisplayManager) context.getSystemService(Context.DISPLAY_SERVICE);
            final Display[] displays = manager == null ? new Display[0] : manager.getDisplays();
            out.append("display_count=").append(displays.length).append('\n');
            for (final Display display : displays) {
                out.append("display_id=").append(display.getDisplayId())
                        .append(" name=").append(display.getName())
                        .append(" valid=").append(display.isValid())
                        .append(" refresh_hz=").append(display.getRefreshRate());
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.LOLLIPOP)
                    out.append(" state=").append(display.getState());
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.M) {
                    out.append(" flags=").append(display.getFlags());
                    final Display.Mode mode = display.getMode();
                    if (mode != null)
                        out.append(" mode=").append(mode.getPhysicalWidth()).append('x').append(mode.getPhysicalHeight());
                }
                out.append('\n');
            }
        } catch (final Exception error) {
            out.append("display_query_error=").append(error).append('\n');
        }
        return out.toString();
    }

    private static File chooseOutputDirectory(final Context context) {
        final File[] directories = Build.VERSION.SDK_INT >= Build.VERSION_CODES.KITKAT
                ? context.getExternalFilesDirs(null) : new File[]{context.getExternalFilesDir(null)};
        if (directories != null) {
            for (final File base : directories) {
                if (base != null && !isRemovable(base) && isWritableExternal(base)) {
                    final File candidate = new File(base, "vcmi-diagnostics");
                    if (ensureWritable(candidate))
                        return candidate;
                }
            }
            for (final File base : directories) {
                if (base != null && isRemovable(base) && isWritableExternal(base)) {
                    final File candidate = new File(base, "vcmi-diagnostics");
                    if (ensureWritable(candidate))
                        return candidate;
                }
            }
        }
        final File internal = new File(context.getFilesDir(), "vcmi-diagnostics");
        ensureWritable(internal);
        return internal;
    }

    private static boolean isRemovable(final File directory) {
        try {
            return Build.VERSION.SDK_INT >= Build.VERSION_CODES.LOLLIPOP
                    ? Environment.isExternalStorageRemovable(directory)
                    : Environment.isExternalStorageRemovable();
        } catch (final Exception ignored) {
            return false;
        }
    }

    private static String externalState(final File directory) {
        try {
            return Build.VERSION.SDK_INT >= Build.VERSION_CODES.LOLLIPOP
                    ? Environment.getExternalStorageState(directory) : Environment.getExternalStorageState();
        } catch (final Exception error) {
            return "unknown:" + error.getClass().getSimpleName();
        }
    }

    private static boolean isWritableExternal(final File directory) {
        return Environment.MEDIA_MOUNTED.equals(externalState(directory)) && directory.canWrite();
    }

    private static boolean ensureWritable(final File directory) {
        File probe = null;
        boolean writable = false;
        try {
            if (!directory.exists() && !directory.mkdirs())
                return false;
            if (!directory.isDirectory() || !directory.canWrite()
                    || directory.getUsableSpace() <= 16L * 1024L * 1024L)
                return false;

            probe = File.createTempFile("vcmi-write-probe-", ".tmp", directory);
            try (FileOutputStream stream = new FileOutputStream(probe, false)) {
                stream.write(new byte[]{0x56, 0x43, 0x4d, 0x49});
                stream.getFD().sync();
            }
            writable = true;
        } catch (final Exception ignored) {
            writable = false;
        } finally {
            if (probe != null && probe.exists() && !probe.delete())
                writable = false;
        }
        return writable;
    }

    private static void appendTimeline(final String line) {
        if (outputRoot == null)
            return;
        appendText(new File(outputRoot, "timeline.txt"), timestamp() + " " + line + "\n");
    }

    private static String timestamp() {
        final SimpleDateFormat format = new SimpleDateFormat("yyyyMMdd_HHmmss_SSS", Locale.US);
        format.setTimeZone(TimeZone.getDefault());
        return format.format(new Date());
    }

    private static void writeText(final File file, final String text) {
        try (FileOutputStream stream = new FileOutputStream(file, false)) {
            stream.write(text.getBytes("UTF-8"));
        } catch (final Exception error) {
            Log.e(TAG, "write failed: " + file, error);
        }
    }

    private static void appendText(final File file, final String text) {
        try (FileOutputStream stream = new FileOutputStream(file, true)) {
            stream.write(text.getBytes("UTF-8"));
        } catch (final Exception error) {
            Log.e(TAG, "append failed: " + file, error);
        }
    }

    private static void zipDirectory(final File directory, final File archive) throws IOException {
        try (ZipOutputStream zip = new ZipOutputStream(new BufferedOutputStream(new FileOutputStream(archive)))) {
            addDirectoryToZip(directory, directory, zip);
        }
    }

    private static void addDirectoryToZip(final File root, final File current, final ZipOutputStream zip) throws IOException {
        final File[] files = current.listFiles();
        if (files == null)
            return;
        for (final File file : files) {
            if (file.isDirectory()) {
                addDirectoryToZip(root, file, zip);
                continue;
            }
            final String name = root.toURI().relativize(file.toURI()).getPath();
            zip.putNextEntry(new ZipEntry(name));
            try (BufferedInputStream input = new BufferedInputStream(new FileInputStream(file))) {
                final byte[] buffer = new byte[16 * 1024];
                int count;
                while ((count = input.read(buffer)) != -1)
                    zip.write(buffer, 0, count);
            }
            zip.closeEntry();
        }
    }

    private static void deleteRecursively(final File file) {
        if (file.isDirectory()) {
            final File[] children = file.listFiles();
            if (children != null) {
                for (final File child : children)
                    deleteRecursively(child);
            }
        }
        // Temporary files are diagnostic working data; the ZIP is the retained artifact.
        //noinspection ResultOfMethodCallIgnored
        file.delete();
    }
}
