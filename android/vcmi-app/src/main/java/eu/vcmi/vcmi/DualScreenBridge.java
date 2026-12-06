package eu.vcmi.vcmi;

import android.app.Activity;
import android.app.Presentation;
import android.content.Context;
import android.hardware.display.DisplayManager;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.view.Display;
import android.view.MotionEvent;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.ViewConfiguration;
import android.view.WindowManager;

import java.io.File;

import eu.vcmi.vcmi.util.Log;

/**
 * Dual screen mode for handhelds with two displays (e.g. Anbernic RG DS).
 *
 * The native client renders one tall canvas (two 800x600 pages). The first page (map, battles and all
 * the windows) is copied by native code to the surface created here on the second display. The second page
 * (control panel) is shown, enlarged, by the normal game window. Touches on the second display are sent
 * back as mouse events.
 *
 * To turn the mode off, create an empty file named dualscreen.off in the VCMI data folder
 * (Android/data/is.xyz.vcmi/files/).
 */
public final class DualScreenBridge
{
    private static final String DISABLE_MARKER = "dualscreen.off";
    // Create this empty file beside dualscreen.off to A/B test the GPU canvas path.
    // Default (file absent) is the software renderer for stability.
    private static final String GPU_MARKER = "dualscreen.gpu.on";
    static final String PREFERENCES_NAME = "vcmi_dual_screen";
    static final String PREFERENCE_DUAL_SCREEN_ENABLED = "dual_screen_enabled";
    static final String PREFERENCE_GPU_CANVAS_ENABLED = "gpu_canvas_enabled";

    // native action codes, keep in sync with DualScreenJni.cpp
    private static final int MOTION = 0;
    private static final int LEFT_DOWN = 1;
    private static final int LEFT_UP = 2;
    private static final int RIGHT_DOWN = 3;
    private static final int RIGHT_UP = 4;
    private static final int MIDDLE_DOWN = 5;
    private static final int MIDDLE_UP = 6;

    private static native void nativeSetEnabled(boolean enabled);

    private static native void nativeSetGpuCanvasEnabled(boolean enabled);

    private static native void nativeSetSecondarySurface(Surface surface);

    private static native void nativeSecondaryMouse(int action, float x, float y);

    private static Display secondaryDisplay;
    private static Presentation presentation;
    private static boolean dualScreenPrepared;
    private static boolean secondarySurfaceAttached;
    private static boolean activityResumed;
    private static Activity resumedActivity;
    private static long showGeneration;
    private static long presentationShownAtMs;
    private static final Handler presentationHandler = new Handler(Looper.getMainLooper());
    private static final long[] SHOW_RETRY_DELAYS_MS = {250L, 750L, 1500L, 3000L};

    private DualScreenBridge()
    {
    }

    /**
     * Must be called after the client library is loaded and before the game starts rendering,
     * because the canvas size depends on it.
     */
    public static void prepare(final Activity activity)
    {
        secondaryDisplay = null;
        dualScreenPrepared = false;
        secondarySurfaceAttached = false;
        activityResumed = false;
        resumedActivity = null;
        ++showGeneration;
        presentationShownAtMs = 0;
        try
        {
            final File dir = activity.getExternalFilesDir(null);
            final boolean dualScreenAllowed = activity.getSharedPreferences(PREFERENCES_NAME, Context.MODE_PRIVATE)
                    .getBoolean(PREFERENCE_DUAL_SCREEN_ENABLED, true);
            if (!dualScreenAllowed || (dir != null && new File(dir, DISABLE_MARKER).exists()))
            {
                Log.i(DualScreenBridge.class, "dual screen disabled in launcher settings or by " + DISABLE_MARKER);
                DualScreenDiagnostics.start(activity, false);
                nativeSetGpuCanvasEnabled(false);
                nativeSetEnabled(false);
                return;
            }

            final boolean gpuCanvas = activity.getSharedPreferences(PREFERENCES_NAME, Context.MODE_PRIVATE)
                    .getBoolean(PREFERENCE_GPU_CANVAS_ENABLED, false)
                    || (dir != null && new File(dir, GPU_MARKER).exists());
            nativeSetGpuCanvasEnabled(gpuCanvas);
            Log.i(DualScreenBridge.class, "dual screen GPU canvas experiment: " + (gpuCanvas ? "enabled" : "disabled (software renderer)"));

            secondaryDisplay = findSecondaryDisplay(activity);
            dualScreenPrepared = secondaryDisplay != null;
        }
        catch (final RuntimeException ex)
        {
            Log.e(DualScreenBridge.class, "dual screen detection failed", ex);
            secondaryDisplay = null;
            dualScreenPrepared = false;
        }

        Log.i(DualScreenBridge.class, "second display: " + (secondaryDisplay == null ? "none" : secondaryDisplay.toString()));
        nativeSetEnabled(dualScreenPrepared);
        DualScreenDiagnostics.start(activity, dualScreenPrepared);
    }

    /** Shows the first page of the canvas on the second display, if one was found by prepare(). */
    public static void show(final Activity activity)
    {
        if (!dualScreenPrepared)
        {
            return;
        }

        activityResumed = true;
        resumedActivity = activity;
        final long generation = ++showGeneration;
        showPresentation(activity);
        scheduleShowRetry(activity, generation, 0);
    }

    public static void onActivityPaused()
    {
        activityResumed = false;
        resumedActivity = null;
        ++showGeneration;
    }

    private static boolean showPresentation(final Activity activity)
    {
        final Display refreshedDisplay = findSecondaryDisplay(activity);
        if (refreshedDisplay == null)
        {
            DualScreenDiagnostics.note("secondary_display_unavailable_on_resume");
            return false;
        }

        final boolean sameDisplay = secondaryDisplay != null
                && secondaryDisplay.getDisplayId() == refreshedDisplay.getDisplayId();
        secondaryDisplay = refreshedDisplay;

        if (presentation != null && presentation.isShowing() && sameDisplay)
        {
            if (secondarySurfaceAttached || SystemClock.uptimeMillis() - presentationShownAtMs < 1200L)
                return true;
        }

        dismissPresentation();
        try
        {
            presentation = new SecondaryPresentation(activity, refreshedDisplay);
            presentationShownAtMs = SystemClock.uptimeMillis();
            presentation.show();
            DualScreenDiagnostics.note("secondary_presentation_shown display_id=" + refreshedDisplay.getDisplayId());
            return true;
        }
        catch (final RuntimeException ex)
        {
            // A transient WindowManager failure after startup must not switch the native canvas
            // back to one-screen dimensions; keep dual mode and retry when Android is ready.
            Log.e(DualScreenBridge.class, "can not show the second display", ex);
            presentation = null;
            secondarySurfaceAttached = false;
            nativeSetSecondarySurface(null);
            DualScreenDiagnostics.note("secondary_presentation_show_failed");
            return false;
        }
    }

    private static void scheduleShowRetry(final Activity activity, final long generation, final int attempt)
    {
        if (attempt >= SHOW_RETRY_DELAYS_MS.length)
        {
            if (!secondarySurfaceAttached)
                DualScreenDiagnostics.note("secondary_surface_retry_exhausted");
            return;
        }

        presentationHandler.postDelayed(() ->
        {
            if (generation != showGeneration || !activityResumed || resumedActivity != activity || activity.isFinishing())
                return;
            if (secondarySurfaceAttached)
                return;

            DualScreenDiagnostics.note("secondary_surface_retry attempt=" + (attempt + 1));
            showPresentation(activity);
            scheduleShowRetry(activity, generation, attempt + 1);
        }, SHOW_RETRY_DELAYS_MS[attempt]);
    }

    private static Display findSecondaryDisplay(final Activity activity)
    {
        final DisplayManager manager = (DisplayManager) activity.getSystemService(Context.DISPLAY_SERVICE);
        if (manager == null)
            return null;

        final int currentId = currentDisplayId(activity);
        for (final Display display : manager.getDisplays())
        {
            if (display.getDisplayId() != currentId)
                return display;
        }
        return null;
    }

    private static void dismissPresentation()
    {
        final Presentation previous = presentation;
        presentation = null;
        secondarySurfaceAttached = false;
        nativeSetSecondarySurface(null);
        if (previous != null)
        {
            try
            {
                previous.dismiss();
            }
            catch (final RuntimeException ex)
            {
                Log.e(DualScreenBridge.class, "can not dismiss the previous second display", ex);
            }
        }
    }

    public static void hide()
    {
        onActivityPaused();
        dismissPresentation();
    }

    @SuppressWarnings("deprecation")
    private static int currentDisplayId(final Activity activity)
    {
        try
        {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R && activity.getDisplay() != null)
            {
                return activity.getDisplay().getDisplayId();
            }
            return activity.getWindowManager().getDefaultDisplay().getDisplayId();
        }
        catch (final RuntimeException ex)
        {
            return Display.DEFAULT_DISPLAY;
        }
    }

    private static final class SecondaryPresentation extends Presentation
    {
        SecondaryPresentation(final Context outerContext, final Display display)
        {
            super(outerContext, display);
        }

        @Override
        protected void onCreate(final Bundle savedInstanceState)
        {
            super.onCreate(savedInstanceState);
            getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON
                | WindowManager.LayoutParams.FLAG_FULLSCREEN
                // Keep Android's input focus on the SDL activity so controller events
                // continue reaching the game while the secondary display is touched.
                | WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE);

            final SurfaceView view = new SurfaceView(getContext());
            view.getHolder().addCallback(new SurfaceHolder.Callback()
            {
                @Override
                public void surfaceCreated(final SurfaceHolder holder)
                {
                    if (presentation != SecondaryPresentation.this)
                        return;
                    DualScreenDiagnostics.note("secondary_surface_created");
                    secondarySurfaceAttached = true;
                    nativeSetSecondarySurface(holder.getSurface());
                }

                @Override
                public void surfaceChanged(final SurfaceHolder holder, final int format, final int width, final int height)
                {
                    DualScreenDiagnostics.note("secondary_surface_changed format=" + format + " size=" + width + "x" + height);
                }

                @Override
                public void surfaceDestroyed(final SurfaceHolder holder)
                {
                    if (presentation != SecondaryPresentation.this)
                        return;
                    DualScreenDiagnostics.note("secondary_surface_destroyed");
                    secondarySurfaceAttached = false;
                    nativeSetSecondarySurface(null);
                    if (activityResumed && resumedActivity != null)
                    {
                        final long generation = ++showGeneration;
                        scheduleShowRetry(resumedActivity, generation, 0);
                    }
                }
            });
            // Make the Presentation surface a reliable touch target on devices that do not
            // assign touch focus to a bare SurfaceView by default.
            view.setClickable(true);
            view.setOnTouchListener(new TouchForwarder(getContext()));
            setContentView(view);
        }
    }

    /**
     * Converts touches to mouse events: tap = left click, long press = right click (popup, released
     * with the finger), drag = left button drag.
     */
    private static final class TouchForwarder implements View.OnTouchListener
    {
        private enum State { IDLE, PENDING, DRAG, LONG }

        private final Handler handler = new Handler(Looper.getMainLooper());
        private final int slop;
        private final long longPressMs;

        private State state = State.IDLE;
        private float downX;
        private float downY;
        private float lastX;
        private float lastY;

        private final Runnable longPress = new Runnable()
        {
            @Override
            public void run()
            {
                if (state == State.PENDING)
                {
                    state = State.LONG;
                    nativeSecondaryMouse(MOTION, downX, downY);
                    nativeSecondaryMouse(RIGHT_DOWN, downX, downY);
                }
            }
        };

        TouchForwarder(final Context context)
        {
            final ViewConfiguration configuration = ViewConfiguration.get(context);
            slop = configuration.getScaledTouchSlop();
            longPressMs = ViewConfiguration.getLongPressTimeout();
        }

        @Override
        public boolean onTouch(final View view, final MotionEvent event)
        {
            final int w = Math.max(view.getWidth(), 1);
            final int h = Math.max(view.getHeight(), 1);
            final float nx = event.getX() / w;
            final float ny = event.getY() / h;

            switch (event.getActionMasked())
            {
                case MotionEvent.ACTION_DOWN:
                    state = State.PENDING;
                    downX = nx;
                    downY = ny;
                    lastX = event.getX();
                    lastY = event.getY();
                    nativeSecondaryMouse(MOTION, nx, ny);
                    handler.postDelayed(longPress, longPressMs);
                    return true;

                case MotionEvent.ACTION_MOVE:
                    if (state == State.PENDING)
                    {
                        final float dx = event.getX() - lastX;
                        final float dy = event.getY() - lastY;
                        if (dx * dx + dy * dy > slop * slop)
                        {
                            handler.removeCallbacks(longPress);
                            state = State.DRAG;
                            // dragging with the middle button pans the map
                            nativeSecondaryMouse(MOTION, downX, downY);
                            nativeSecondaryMouse(MIDDLE_DOWN, downX, downY);
                            nativeSecondaryMouse(MOTION, nx, ny);
                        }
                    }
                    else if (state == State.DRAG || state == State.LONG)
                    {
                        nativeSecondaryMouse(MOTION, nx, ny);
                    }
                    return true;

                case MotionEvent.ACTION_UP:
                case MotionEvent.ACTION_CANCEL:
                    handler.removeCallbacks(longPress);
                    if (state == State.PENDING && event.getActionMasked() == MotionEvent.ACTION_UP)
                    {
                        nativeSecondaryMouse(MOTION, nx, ny);
                        nativeSecondaryMouse(LEFT_DOWN, nx, ny);
                        nativeSecondaryMouse(LEFT_UP, nx, ny);
                    }
                    else if (state == State.DRAG)
                    {
                        nativeSecondaryMouse(MIDDLE_UP, nx, ny);
                    }
                    else if (state == State.LONG)
                    {
                        nativeSecondaryMouse(RIGHT_UP, nx, ny);
                    }
                    state = State.IDLE;
                    return true;

                default:
                    return true;
            }
        }
    }
}
