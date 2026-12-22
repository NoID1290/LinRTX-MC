package dev.linrtx.mc.gui;

import dev.linrtx.mc.compat.DistantHorizonsCompat;
import dev.linrtx.mc.compat.FlashbackCompat;
import dev.linrtx.mc.compat.IrisCompat;
import dev.linrtx.mc.config.LinRtxConfig;
import dev.linrtx.mc.config.LinRtxEnums.*;
import dev.linrtx.mc.natives.LinRtxNative;
import dev.linrtx.mc.render.LinRtxPipeline;
import net.minecraft.client.DeltaTracker;
import net.minecraft.client.Minecraft;
import net.minecraft.client.gui.Font;
import net.minecraft.client.gui.GuiGraphicsExtractor;

import java.util.Locale;

/**
 * Sleek RTX-accented top-left HUD telemetry pill and live preset switch toast notification.
 */
public final class LinRtxHudOverlay {
    private static String toastText = "";
    private static long toastUntilMs = 0L;

    private LinRtxHudOverlay() {}

    public static void showToast(String message) {
        toastText = message != null ? message : "";
        toastUntilMs = System.currentTimeMillis() + 2600L;
    }

    public static void extractRenderState(GuiGraphicsExtractor gui, DeltaTracker deltaTracker) {
        Minecraft mc = Minecraft.getInstance();
        if (mc == null) {
            return;
        }
        LinRtxConfig cfg = LinRtxConfig.get();
        Font font = mc.font;
        long now = System.currentTimeMillis();

        if (!toastText.isEmpty() && now < toastUntilMs) {
            int tw = font.width(toastText) + 18;
            int tx = (gui.guiWidth() - tw) / 2;
            int ty = 12;
            gui.fillGradient(tx, ty, tx + tw, ty + 18, 0xE60E1813, 0xDC09100C);
            gui.fill(tx, ty, tx + 3, ty + 18, 0xFF76B900);
            gui.outline(tx, ty, tw, 18, 0xFF47781E);
            gui.centeredText(font, toastText, gui.guiWidth() / 2 + 1, ty + 5, 0xFF9BE628);
        }

        if (!cfg.showStatusOverlay || mc.gui.screen() != null || FlashbackCompat.isExporting()) {
            return;
        }

        LinRtxPipeline pipe = LinRtxPipeline.get();
        LinRtxNative.StatusSnapshot st = pipe.statusSnapshot();
        StringBuilder sb = new StringBuilder("LinRTX ");
        if (st.dlssdActive()) {
            sb.append("DLSS-RR ").append(RrPreset.fromNativeId(st.activeRrPreset()).name());
            if (pipe.currentRenderWidth() > 0 && pipe.currentDisplayWidth() > 0) {
                sb.append(' ').append(pipe.currentRenderWidth()).append('x').append(pipe.currentRenderHeight())
                  .append("->").append(pipe.currentDisplayWidth()).append('x').append(pipe.currentDisplayHeight());
            }
        } else if (cfg.dlssMode != DlssMode.OFF) {
            sb.append("DLSS ").append(cfg.dlssPreset.name());
            if (pipe.currentRenderWidth() > 0 && pipe.currentDisplayWidth() > 0) {
                sb.append(' ').append(pipe.currentRenderWidth()).append('x').append(pipe.currentRenderHeight())
                  .append("->").append(pipe.currentDisplayWidth()).append('x').append(pipe.currentDisplayHeight());
            }
        } else {
            sb.append("Native");
        }
        if (!st.dlssdActive()) {
            if (st.optixActive()) {
                sb.append(cfg.denoiseMode == DenoiseMode.OPTIX_HDR ? " • OptiX 1F" : " • OptiX AI");
            } else if (cfg.denoiseMode.isOptix() && !st.optixSupported()) {
                sb.append(" • OptiX(n/a)");
            } else if (st.denoiserActive() || cfg.denoiseMode != DenoiseMode.OFF) {
                sb.append(" • SVGF");
            }
        }
        if (cfg.denoiseNoiseThreshold > 0.0005f) {
            sb.append(String.format(Locale.ROOT, " • NB %.1f%%", cfg.denoiseNoiseThreshold * 100.0f));
        }
        if (st.staticAccumFrozen()) {
            sb.append(" • LOCKED");
        }
        if (st.dlssnrActive()) {
            sb.append(" • DLSS5(").append(st.dlssnrUsingNgx() ? "F18" : "VK").append(')');
        } else if (cfg.neuralMode != NeuralEngineMode.OFF) {
            sb.append(" • DLSS5");
        }
        if (cfg.fgMode != FrameGenMode.OFF) {
            sb.append(" • FG ").append(cfg.fgMode.multiplier).append('x');
            if (!st.dlssgActive() && st.vkReady() && !st.dlssgSupported()) {
                sb.append("(n/a)");
            }
        }
        if (cfg.hdrEngine != HdrEngineMode.OFF) {
            sb.append(" • ");
            if (st.trueHdrActive()) sb.append("TrueHDR");
            else if (st.hdrShaderActive()) sb.append("RTX HDR");
            else sb.append("HDR");
        }
        if (IrisCompat.isPackInUse()) {
            sb.append(" • Iris");
        }
        if (st.rtReflActive()) {
            sb.append(" • RT-Refl");
        }
        if (DistantHorizonsCompat.isLoaded() && cfg.combineDistantHorizonsDepth) {
            sb.append("+DH");
        }

        String line = sb.toString();
        int padX = 7;
        int w = font.width(line) + padX * 2 + 2;
        int x = 6;
        int y = 6;
        boolean active = st.dlssActive() || st.dlssdActive() || st.denoiserActive() || st.optixActive() || st.dlssnrActive();
        int accent = st.staticAccumFrozen() ? 0xFF38D9F5 : (active ? 0xFF76B900 : 0xFF556B60);

        gui.fillGradient(x, y, x + w, y + 16, 0xCC0D1612, 0xC009100C);
        gui.fill(x, y, x + 3, y + 16, accent);
        gui.outline(x, y, w, 16, st.staticAccumFrozen() ? 0xFF287C8F : (active ? 0xFF365E22 : 0xFF2A3B32));
        gui.text(font, line, x + padX + 1, y + 4, 0xFFEAF6EE, false);
    }
}
