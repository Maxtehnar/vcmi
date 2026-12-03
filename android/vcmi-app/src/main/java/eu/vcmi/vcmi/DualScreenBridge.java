package eu.vcmi.vcmi;

import android.app.Activity;
import android.app.Presentation;
import android.content.Context;
import android.hardware.display.DisplayManager;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.view.Display;
import android.view.MotionEvent;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.ViewConfiguration;
import android.view.WindowManager;
import android.widget.Toast;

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
        try
        {
            final File dir = activity.getExternalFilesDir(null);
            if (dir != null && new File(dir, DISABLE_MARKER).exists())
            {
                Log.i(DualScreenBridge.class, "dual screen disabled by " + DISABLE_MARKER);
                DualScreenDiagnostics.start(activity, false);
                nativeSetGpuCanvasEnabled(false);
                nativeSetEnabled(false);
                return;
            }

            final boolean gpuCanvas = dir != null && new File(dir, GPU_MARKER).exists();
            nativeSetGpuCanvasEnabled(gpuCanvas);
            Log.i(DualScreenBridge.class, "dual screen GPU canvas experiment: " + (gpuCanvas ? "enabled" : "disabled (software renderer)"));

            final DisplayManager manager = (DisplayManager) activity.getSystemService(Context.DISPLAY_SERVICE);
            final int currentId = currentDisplayId(activity);
            for (final Display display : manager.getDisplays())
            {
                if (display.getDisplayId() != currentId)
                {
                    secondaryDisplay = display;
                    break;
                }
            }
        }
        catch (final RuntimeException ex)
        {
            Log.e(DualScreenBridge.class, "dual screen detection failed", ex);
            secondaryDisplay = null;
        }

        Log.i(DualScreenBridge.class, "second display: " + (secondaryDisplay == null ? "none" : secondaryDisplay.toString()));
        nativeSetEnabled(secondaryDisplay != null);
        DualScreenDiagnostics.start(activity, secondaryDisplay != null);
    }

    /** Shows the first page of the canvas on the second display, if one was found by prepare(). */
    public static void show(final Activity activity)
    {
        if (secondaryDisplay == null)
        {
            return;
        }

        // Presentation windows are tied to the Activity and may be hidden or detached
        // by the system while the game is in the background. Replace any previous
        // instance so the secondary surface is attached again after Activity.resume.
        if (presentation != null)
        {
            try
            {
                presentation.dismiss();
            }
            catch (final RuntimeException ex)
            {
                Log.e(DualScreenBridge.class, "can not replace the second display", ex);
            }
            presentation = null;
            nativeSetSecondarySurface(null);
        }

        try
        {
            presentation = new SecondaryPresentation(activity, secondaryDisplay);
            presentation.show();
        }
        catch (final RuntimeException ex)
        {
            // e.g. WindowManager.InvalidDisplayException when the system refuses a window there.
            // The native client has not created its screen buffers yet, so it is still safe to go back to one screen.
            Log.e(DualScreenBridge.class, "can not show the second display", ex);
            presentation = null;
            secondaryDisplay = null;
            nativeSetEnabled(false);
            DualScreenDiagnostics.setDualScreenExpected(false);
            Toast.makeText(activity, "VCMI dual screen is off: " + ex, Toast.LENGTH_LONG).show();
        }
    }

    public static void hide()
    {
        if (presentation != null)
        {
            try
            {
                presentation.dismiss();
            }
            catch (final RuntimeException ex)
            {
                Log.e(DualScreenBridge.class, "can not dismiss the second display", ex);
            }
            presentation = null;
        }
        nativeSetSecondarySurface(null);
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
                | WindowManager.LayoutParams.FLAG_FULLSCREEN);

            final SurfaceView view = new SurfaceView(getContext());
            view.getHolder().addCallback(new SurfaceHolder.Callback()
            {
                @Override
                public void surfaceCreated(final SurfaceHolder holder)
                {
                    DualScreenDiagnostics.note("secondary_surface_created");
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
                    DualScreenDiagnostics.note("secondary_surface_destroyed");
                    nativeSetSecondarySurface(null);
                }
            });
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
