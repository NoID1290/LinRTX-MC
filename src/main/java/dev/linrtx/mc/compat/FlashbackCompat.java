package dev.linrtx.mc.compat;

import net.fabricmc.loader.api.FabricLoader;

import java.lang.reflect.Field;
import java.lang.reflect.Method;

/**
 * Reflection-safe runtime integration for the Flashback replay/video-export mod.
 *
 * <p>Prevents offline Flashback video renders (which hide the HUD) from falsely
 * triggering F1 still-screenshot accumulation in Iris path-tracing shaders or
 * disabling Halton jitter, and supplies Flashback's deterministic virtual frame
 * delta (1000 / exportFps) instead of wall-clock render stall times.
 */
public final class FlashbackCompat {
    private static final boolean LOADED = FabricLoader.getInstance().isModLoaded("flashback");

    private static volatile boolean initialized = false;
    private static Method mIsExporting;
    private static Method mIsInReplay;
    private static Field fExportJob;
    private static Field fExtraDummyFrames;
    private static Method mGetSettings;
    private static Method mFramerate;

    private FlashbackCompat() {}

    public static boolean isLoaded() {
        return LOADED;
    }

    public static boolean isExporting() {
        if (!LOADED) {
            return false;
        }
        ensureResolved();
        if (mIsExporting == null) {
            return false;
        }
        try {
            return Boolean.TRUE.equals(mIsExporting.invoke(null));
        } catch (Throwable ignored) {
            return false;
        }
    }

    public static boolean isInReplay() {
        if (!LOADED) {
            return false;
        }
        ensureResolved();
        if (mIsInReplay == null) {
            return false;
        }
        try {
            return Boolean.TRUE.equals(mIsInReplay.invoke(null));
        } catch (Throwable ignored) {
            return false;
        }
    }

    /**
     * Returns virtual frame delta in milliseconds for the active Flashback export
     * (e.g. 41.667ms at 24fps, 16.667ms at 60fps), or {@code 16.666f} if unavailable.
     */
    public static float getExportFrameTimeMs() {
        if (!LOADED) {
            return 16.666f;
        }
        ensureResolved();
        if (fExportJob == null || mGetSettings == null || mFramerate == null) {
            return 16.666f;
        }
        try {
            Object job = fExportJob.get(null);
            if (job == null) {
                return 16.666f;
            }
            Object settings = mGetSettings.invoke(job);
            if (settings == null) {
                return 16.666f;
            }
            double fps = ((Number) mFramerate.invoke(settings)).doubleValue();
            if (fps >= 1.0 && fps <= 480.0) {
                return (float) (1000.0 / fps);
            }
        } catch (Throwable ignored) {
        }
        return 16.666f;
    }

    /**
     * Returns the active per-frame dummy/convergence sub-frame count configured on Flashback's
     * running {@code ExportJob}, or {@code 0} when unavailable.
     */
    public static int getActiveDummyFrames() {
        if (!LOADED) {
            return 0;
        }
        ensureResolved();
        if (fExportJob == null || fExtraDummyFrames == null) {
            return 0;
        }
        try {
            Object job = fExportJob.get(null);
            if (job == null) {
                return 0;
            }
            return Math.max(0, fExtraDummyFrames.getInt(job));
        } catch (Throwable ignored) {
            return 0;
        }
    }

    private static void ensureResolved() {
        if (initialized) {
            return;
        }
        synchronized (FlashbackCompat.class) {
            if (initialized) {
                return;
            }
            try {
                Class<?> fb = Class.forName("com.moulberry.flashback.Flashback");
                mIsExporting = fb.getMethod("isExporting");
                mIsInReplay = fb.getMethod("isInReplay");
                fExportJob = fb.getField("EXPORT_JOB");
                Class<?> ej = Class.forName("com.moulberry.flashback.exporting.ExportJob");
                mGetSettings = ej.getMethod("getSettings");
                try {
                    fExtraDummyFrames = ej.getDeclaredField("extraDummyFrames");
                    fExtraDummyFrames.setAccessible(true);
                } catch (Throwable ignored) {
                    fExtraDummyFrames = null;
                }
                Class<?> es = Class.forName("com.moulberry.flashback.exporting.ExportSettings");
                mFramerate = es.getMethod("framerate");
            } catch (Throwable ignored) {
            } finally {
                initialized = true;
            }
        }
    }
}
