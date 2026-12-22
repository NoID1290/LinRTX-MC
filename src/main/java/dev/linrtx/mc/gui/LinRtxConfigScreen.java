package dev.linrtx.mc.gui;

import dev.linrtx.mc.compat.DistantHorizonsCompat;
import dev.linrtx.mc.compat.FlashbackCompat;
import dev.linrtx.mc.compat.IrisCompat;
import dev.linrtx.mc.config.LinRtxConfig;
import dev.linrtx.mc.config.LinRtxEnums.*;
import dev.linrtx.mc.config.LinRtxPresetProfile;
import dev.linrtx.mc.natives.LinRtxNative;
import dev.linrtx.mc.render.LinRtxPipeline;
import net.minecraft.client.gui.Font;
import net.minecraft.client.gui.GuiGraphicsExtractor;
import net.minecraft.client.gui.components.AbstractButton;
import net.minecraft.client.gui.components.AbstractSliderButton;
import net.minecraft.client.gui.components.Tooltip;
import net.minecraft.client.gui.narration.NarrationElementOutput;
import net.minecraft.client.gui.screens.Screen;
import net.minecraft.client.input.InputWithModifiers;
import net.minecraft.network.chat.Component;

import java.util.ArrayList;
import java.util.List;
import java.util.Locale;
import java.util.function.Consumer;
import java.util.function.Function;

/**
 * Modern dark-glass NVIDIA RTX Control Panel UI for LinRTX (opened via F8, ModMenu, or Sodium).
 * Features left sidebar navigation, card-grouped sections, custom RTX switches/chips/precision sliders,
 * and live GPU / NGX / Auto-Stop / Flashback telemetry.
 */
public final class LinRtxConfigScreen extends Screen {
    // Theme Palette (NVIDIA RTX dark obsidian glass + lime-emerald accents)
    private static final int COL_BG_PANEL     = 0xEB0B100E;
    private static final int COL_BG_SIDEBAR   = 0xF0080C0A;
    private static final int COL_BG_HEADER_T  = 0xF50F1A14;
    private static final int COL_BG_HEADER_B  = 0xF00B120E;
    private static final int COL_BG_CARD      = 0xD6111916;
    private static final int COL_BG_TELEMETRY = 0xE609100D;
    private static final int COL_BORDER_OUTER = 0xFF76B900;
    private static final int COL_BORDER_SUB   = 0xFF203329;
    private static final int COL_BORDER_CARD  = 0xFF253A2F;
    private static final int COL_ACCENT       = 0xFF76B900;
    private static final int COL_ACCENT_HI    = 0xFF9BE628;
    private static final int COL_ACCENT_CYAN  = 0xFF38D9F5;
    private static final int COL_ACCENT_AMBER = 0xFFFFC15E;
    private static final int COL_TEXT_PRIMARY = 0xFFF1F8F4;
    private static final int COL_TEXT_MUTED   = 0xFF93ADA0;
    private static final int COL_TEXT_SECTION = 0xFF8BE0A2;

    private enum Tab {
        PROFILES("Profiles", "◆"),
        DLSS("DLSS 4.5", "◈"),
        NEURAL("DLSS 5 NR", "✦"),
        DENOISE_RR("Denoise & RR", "◎"),
        FRAME_GEN("Frame Gen", "»"),
        RTX_HDR("RTX HDR", "☀");

        final String label;
        final String icon;
        Tab(String label, String icon) {
            this.label = label;
            this.icon = icon;
        }
    }

    private record SectionCard(int x, int y, int w, int h, String title, String rightHint) {}

    private final Screen parent;
    private Tab activeTab = Tab.DENOISE_RR;

    private int panelX, panelY, panelW, panelH;
    private int sideW;
    private int headerH = 32;
    private int footerTotalH = 56;
    private int contentX, contentY, contentW, contentH;
    private int rowH, rowGap, cardPad, secGap;

    private final List<SectionCard> cards = new ArrayList<>();

    public LinRtxConfigScreen(Screen parent) {
        super(Component.translatable("linrtx.title"));
        this.parent = parent;
    }

    @Override
    protected void init() {
        cards.clear();
        LinRtxConfig cfg = LinRtxConfig.get();

        panelW = Math.min(640, Math.max(430, this.width - 24));
        panelH = Math.min(404, Math.max(296, this.height - 16));
        panelX = (this.width - panelW) / 2;
        panelY = (this.height - panelH) / 2;

        sideW = (panelW >= 540) ? 116 : 96;
        contentX = panelX + sideW + 10;
        contentY = panelY + headerH + 8;
        contentW = panelW - sideW - 20;
        contentH = panelH - headerH - footerTotalH - 12;

        boolean spacious = (contentH >= 270);
        rowH = spacious ? 20 : 18;
        rowGap = spacious ? 4 : 3;
        cardPad = spacious ? 7 : 5;
        secGap = spacious ? 7 : 4;

        // Left sidebar navigation tabs
        Tab[] tabs = Tab.values();
        int navY = panelY + headerH + 10;
        int navH = spacious ? 24 : 21;
        for (int i = 0; i < tabs.length; i++) {
            Tab tab = tabs[i];
            boolean enabledDot = isTabFeatureActive(cfg, tab);
            addRenderableWidget(new RtxNavTab(
                panelX + 6, navY + i * (navH + 3), sideW - 12, navH,
                tab.icon, tab.label, tab == activeTab, enabledDot,
                () -> {
                    this.activeTab = tab;
                    this.rebuildWidgets();
                }
            ));
        }

        // Main content canvas for active tab
        switch (activeTab) {
            case PROFILES -> buildProfilesTab(cfg, contentY);
            case DLSS -> buildDlssTab(cfg, contentY);
            case NEURAL -> buildNeuralTab(cfg, contentY);
            case DENOISE_RR -> buildDenoiseRrTab(cfg, contentY);
            case FRAME_GEN -> buildFrameGenTab(cfg, contentY);
            case RTX_HDR -> buildHdrTab(cfg, contentY);
        }

        // Bottom persistent footer buttons
        int footY = panelY + panelH - 25;
        int btnH = 19;
        int doneW = 92;
        int resetW = 104;
        int histW = 96;
        addRenderableWidget(new RtxActionButton(
            panelX + 10, footY, histW, btnH, "Reset History", false,
            () -> {
                LinRtxPipeline.get().requestHistoryReset();
                LinRtxHudOverlay.showToast("LinRTX Temporal History Reset");
            },
            "Clears DLSS, DLSS-RR, OptiX, SVGF, and Auto-Stop static caches immediately."
        ));
        addRenderableWidget(new RtxActionButton(
            panelX + 14 + histW, footY, resetW, btnH, "Reset Defaults", false,
            () -> {
                resetAllDefaults(cfg);
                this.rebuildWidgets();
            },
            "Restores balanced LinRTX defaults across all tabs."
        ));
        addRenderableWidget(new RtxActionButton(
            panelX + panelW - 10 - doneW, footY, doneW, btnH, "Done", true,
            this::onClose,
            "Save configuration and return to game."
        ));
    }

    private static boolean isTabFeatureActive(LinRtxConfig cfg, Tab tab) {
        return switch (tab) {
            case PROFILES -> false;
            case DLSS -> cfg.dlssMode != DlssMode.OFF;
            case NEURAL -> cfg.neuralMode != NeuralEngineMode.OFF;
            case DENOISE_RR -> cfg.denoiseMode != DenoiseMode.OFF || cfg.rrMode != RayReconstructionMode.OFF;
            case FRAME_GEN -> cfg.fgMode != FrameGenMode.OFF;
            case RTX_HDR -> cfg.hdrEngine != HdrEngineMode.OFF;
        };
    }

    private void resetAllDefaults(LinRtxConfig cfg) {
        LinRtxPresetProfile.applyProfile(cfg, LinRtxPresetProfile.PROFILES.get(1));
        cfg.hdrOutputMode = HdrOutputMode.SDR_BOOST;
        cfg.presentBackend = PresentBackend.OPENGL;
        cfg.customScale = 0.75f;
        cfg.autoMipBias = true;
        cfg.combineDistantHorizonsDepth = true;
        cfg.hudlessSplit = true;
        cfg.hdrDebanding = true;
        cfg.rrPreset = RrPreset.DEFAULT;
        cfg.gbufferGuideMode = GbufferGuideMode.AUTO;
        cfg.preTonemapIrisDenoise = true;
        cfg.rtReflections = true;
        cfg.rtReflectionGuides = true;
        cfg.denoiseTemporalBlend = 0.88f;
        cfg.denoiseStrength = 1.0f;
        cfg.denoiseNoiseThreshold = 0.0f;
        cfg.denoiseAtrousPasses = 4;
        cfg.f1AccumFadeSamples = 48;
        cfg.autoStopAccum = true;
        cfg.autoStopFrames = 48;
        cfg.flashbackSubFrames = 6;
        cfg.optixBlendFactor = 0.0f;
        cfg.optixFlowTrust = true;
        cfg.neuralMode = NeuralEngineMode.OFF;
        cfg.neuralStyle = NeuralStyle.DEFAULT;
        cfg.neuralPreset = NeuralPreset.AUTO;
        cfg.neuralPlacement = NeuralPlacement.POST_SR;
        cfg.neuralUnlockAnyRtx = true;
        cfg.neuralUseAutoMask = true;
        cfg.neuralWorkingScale = 1.0f;
        cfg.neuralIntensity = 0.75f;
        cfg.neuralLocalToneStrength = 1.0f;
        cfg.neuralLocalStructureStrength = 1.0f;
        cfg.neuralSkinStructureStrength = -1.0f;
        cfg.save();
        LinRtxPipeline.get().requestHistoryReset();
        LinRtxHudOverlay.showToast("LinRTX Defaults Restored");
    }

    private int addCard(int y, int rows, String title, String rightHint) {
        int headerBand = 15;
        int h = headerBand + rows * rowH + Math.max(0, rows - 1) * rowGap + cardPad;
        cards.add(new SectionCard(contentX, y, contentW, h, title, rightHint));
        return y + headerBand;
    }

    private int cardBottom(int y, int rows) {
        int headerBand = 15;
        return y + headerBand + rows * rowH + Math.max(0, rows - 1) * rowGap + cardPad;
    }

    private void buildProfilesTab(LinRtxConfig cfg, int yStart) {
        List<LinRtxPresetProfile.Bundle> profiles = LinRtxPresetProfile.PROFILES;
        int n = profiles.size();
        int itemH = Math.min(34, Math.max(20, (contentH - 4 * (n - 1) - 4) / n));
        int gap = (itemH >= 28) ? 4 : 2;
        int y = yStart;
        for (LinRtxPresetProfile.Bundle bundle : profiles) {
            boolean matches = cfg.dlssMode == bundle.dlssMode()
                && cfg.dlssPreset == bundle.dlssPreset()
                && cfg.fgMode == bundle.fgMode()
                && cfg.neuralMode == bundle.neuralMode()
                && cfg.denoiseMode == bundle.denoiseMode();
            addRenderableWidget(new RtxProfileCard(
                contentX, y, contentW, itemH,
                bundle.name(), bundle.subtitle(), matches,
                () -> {
                    LinRtxPresetProfile.applyProfile(cfg, bundle);
                    LinRtxPipeline.get().requestHistoryReset();
                    LinRtxHudOverlay.showToast("LinRTX Profile -> " + bundle.name());
                    this.rebuildWidgets();
                }
            ));
            y += itemH + gap;
        }
    }

    private void buildDlssTab(LinRtxConfig cfg, int yStart) {
        int innerX = contentX + 8;
        int innerW = contentW - 16;
        int halfW = (innerW - 6) / 2;
        int rightX = innerX + halfW + 6;

        // Card 1: Resolution & Sharpening
        int y = yStart;
        int r1 = addCard(y, 2, "SUPER RESOLUTION", cfg.dlssMode.displayName);
        addRenderableWidget(new RtxCycleButton(
            innerX, r1, halfW, rowH, "Quality Mode", shortDlssMode(cfg.dlssMode),
            () -> {
                cfg.dlssMode = nextEnum(cfg.dlssMode);
                cfg.save();
                LinRtxPipeline.get().requestHistoryReset();
                this.rebuildWidgets();
            },
            "Switch DLSS 4.5 internal render scale live."
        ));
        addRenderableWidget(new RtxToggleButton(
            rightX, r1, halfW, rowH, "Auto LOD Mip Bias", cfg.autoMipBias,
            () -> {
                cfg.autoMipBias = !cfg.autoMipBias;
                cfg.save();
                this.rebuildWidgets();
            },
            "Matches texture mip LOD bias to DLSS scale ratio for sharp block textures."
        ));

        int r2 = r1 + rowH + rowGap;
        addRenderableWidget(new RtxSlider(
            innerX, r2, halfW, rowH, 0.25, 1.00, cfg.customScale, false,
            "Custom Scale",
            v -> String.format(Locale.ROOT, "%.2fx", v),
            v -> {
                cfg.customScale = v.floatValue();
                cfg.save();
                LinRtxPipeline.get().requestHistoryReset();
            },
            "Render scale used when Quality Mode is set to Custom."
        ));
        addRenderableWidget(new RtxSlider(
            rightX, r2, halfW, rowH, 0.0, 1.0, cfg.sharpness, false,
            "CAS Sharpness",
            v -> String.format(Locale.ROOT, "%d%%", Math.round(v * 100.0)),
            v -> {
                cfg.sharpness = v.floatValue();
                cfg.save();
            },
            "Post-DLSS FidelityFX CAS sharpening strength (0% recommended for crisp AA)."
        ));

        // Card 2: Live Transformer Presets
        y = cardBottom(y, 2) + secGap;
        int p1 = addCard(y, 1, "TRANSFORMER MODEL PRESET", cfg.dlssPreset.displayName);
        List<DlssPreset> presets = List.of(
            DlssPreset.M, DlssPreset.L, DlssPreset.K, DlssPreset.J,
            DlssPreset.E, DlssPreset.F, DlssPreset.DEFAULT
        );
        int gap = 3;
        int chipW = (innerW - gap * (presets.size() - 1)) / presets.size();
        for (int i = 0; i < presets.size(); i++) {
            DlssPreset p = presets.get(i);
            String lbl = (p == DlssPreset.DEFAULT) ? "Auto" : p.name();
            addRenderableWidget(new RtxChipButton(
                innerX + i * (chipW + gap), p1, chipW, rowH,
                lbl, p == cfg.dlssPreset,
                () -> {
                    cfg.dlssPreset = p;
                    cfg.save();
                    LinRtxPipeline.get().requestHistoryReset();
                    LinRtxHudOverlay.showToast("LinRTX DLSS -> " + p.displayName);
                    this.rebuildWidgets();
                },
                p.displayName
            ));
        }

        // Card 3: Depth Integration
        y = cardBottom(y, 1) + secGap;
        int d1 = addCard(y, 1, "WORLD DEPTH & COMPATIBILITY", DistantHorizonsCompat.isLoaded() ? "DH Detected" : "MC Depth");
        addRenderableWidget(new RtxToggleButton(
            innerX, d1, innerW, rowH, "Distant Horizons Depth Merge", cfg.combineDistantHorizonsDepth,
            () -> {
                cfg.combineDistantHorizonsDepth = !cfg.combineDistantHorizonsDepth;
                cfg.save();
                this.rebuildWidgets();
            },
            "Merges Distant Horizons LOD depth with Minecraft depth for accurate distant motion vectors."
        ));
    }

    private void buildDenoiseRrTab(LinRtxConfig cfg, int yStart) {
        int innerX = contentX + 8;
        int innerW = contentW - 16;
        int halfW = (innerW - 6) / 2;
        int rightX = innerX + halfW + 6;

        // Card 1: Denoiser & Ray Reconstruction
        int y = yStart;
        LinRtxNative.StatusSnapshot curSt = LinRtxPipeline.get().statusSnapshot();
        String card1Hint = cfg.denoiseMode.isOptix()
            ? (curSt.optixSupported() ? "OptiX AI Ready" : "OptiX N/A")
            : cfg.rrPreset.name();
        int r1 = addCard(y, 4, "DENOISER & DLSS RAY RECONSTRUCTION", card1Hint);
        addRenderableWidget(new RtxCycleButton(
            innerX, r1, halfW, rowH, "Denoiser", shortDenoiseMode(cfg.denoiseMode),
            () -> {
                cfg.denoiseMode = nextEnum(cfg.denoiseMode);
                cfg.save();
                LinRtxPipeline.get().requestHistoryReset();
                this.rebuildWidgets();
            },
            "Selects AI/compute denoiser (" + cfg.denoiseMode.displayName + ")."
        ));
        addRenderableWidget(new RtxCycleButton(
            rightX, r1, halfW, rowH, "DLSS-RR", cfg.rrMode.name(),
            () -> {
                cfg.rrMode = nextEnum(cfg.rrMode);
                cfg.save();
                LinRtxPipeline.get().requestHistoryReset();
                this.rebuildWidgets();
            },
            cfg.rrMode.displayName
        ));

        int r2 = r1 + rowH + rowGap;
        List<RrPreset> rrPresets = List.of(RrPreset.DEFAULT, RrPreset.D, RrPreset.E, RrPreset.F);
        int gap = 4;
        int chipW = (innerW - gap * (rrPresets.size() - 1)) / rrPresets.size();
        for (int i = 0; i < rrPresets.size(); i++) {
            RrPreset p = rrPresets.get(i);
            String lbl = (p == RrPreset.DEFAULT) ? "RR Auto" : ("Preset " + p.name());
            addRenderableWidget(new RtxChipButton(
                innerX + i * (chipW + gap), r2, chipW, rowH,
                lbl, p == cfg.rrPreset,
                () -> {
                    cfg.rrPreset = p;
                    cfg.save();
                    LinRtxPipeline.get().requestHistoryReset();
                    LinRtxHudOverlay.showToast("LinRTX DLSS-RR -> " + p.displayName);
                    this.rebuildWidgets();
                },
                p.displayName
            ));
        }

        int r3 = r2 + rowH + rowGap;
        addRenderableWidget(new RtxToggleButton(
            innerX, r3, halfW, rowH, "Pre-Tonemap PT", cfg.preTonemapIrisDenoise,
            () -> {
                cfg.preTonemapIrisDenoise = !cfg.preTonemapIrisDenoise;
                cfg.save();
                LinRtxPipeline.get().requestHistoryReset();
                this.rebuildWidgets();
            },
            "Runs DLSS-RR / SVGF directly on linear HDR colortex5 (CineX / Camellia) before Bloom & AgX."
        ));
        addRenderableWidget(new RtxCycleButton(
            rightX, r3, halfW, rowH, "Guides", shortGuideMode(cfg.gbufferGuideMode),
            () -> {
                cfg.gbufferGuideMode = nextEnum(cfg.gbufferGuideMode);
                cfg.save();
                LinRtxPipeline.get().requestHistoryReset();
                this.rebuildWidgets();
            },
            cfg.gbufferGuideMode.displayName
        ));

        int r4 = r3 + rowH + rowGap;
        addRenderableWidget(new RtxToggleButton(
            innerX, r4, halfW, rowH, "HW RT Reflections", cfg.rtReflections,
            () -> {
                cfg.rtReflections = !cfg.rtReflections;
                cfg.save();
                LinRtxPipeline.get().requestHistoryReset();
                this.rebuildWidgets();
            },
            "Enables Vulkan VK_KHR_ray_query hardware RT primary specular reflections for CineX."
        ));
        addRenderableWidget(new RtxToggleButton(
            rightX, r4, halfW, rowH, "RT Spec Guides", cfg.rtReflectionGuides,
            () -> {
                cfg.rtReflectionGuides = !cfg.rtReflectionGuides;
                cfg.save();
                LinRtxPipeline.get().requestHistoryReset();
                this.rebuildWidgets();
            },
            "Feeds Fresnel SpecularAlbedo, SpecularHitDistance, and parallax SpecularMvec into DLSS-RR."
        ));

        // Card 2: Precision Noise Bypass & SVGF Filtering
        y = cardBottom(y, 4) + secGap;
        String bypassHint = (cfg.denoiseNoiseThreshold <= 0.0005f)
            ? "Full Denoise"
            : String.format(Locale.ROOT, "Accept <= %.1f%%", cfg.denoiseNoiseThreshold * 100.0f);
        int f1 = addCard(y, 3, "PRECISION NOISE BYPASS & FILTERING", bypassHint);

        // Precision Noise Acceptance Bypass slider + fine +/- 0.2% step nudge buttons
        int nudgeW = 20;
        int sliderW = innerW - (nudgeW * 2) - 6;
        addRenderableWidget(new RtxSlider(
            innerX, f1, sliderW, rowH, 0.0, 0.25, cfg.denoiseNoiseThreshold, true,
            "Noise Bypass",
            v -> (v <= 0.0005)
                ? "0.0% (Full Denoise)"
                : String.format(Locale.ROOT, "%.1f%% Accepted", v * 100.0),
            v -> {
                cfg.denoiseNoiseThreshold = v.floatValue();
                cfg.save();
                LinRtxPipeline.get().requestHistoryReset();
            },
            "Precision noise-acceptance threshold: pixels whose local noise ratio is below this percentage bypass denoising to preserve crisp textures & fast lighting."
        ));
        addRenderableWidget(new RtxStepButton(
            innerX + sliderW + 3, f1, nudgeW, rowH, "-",
            () -> {
                cfg.denoiseNoiseThreshold = Math.max(0.0f, Math.round((cfg.denoiseNoiseThreshold - 0.002f) * 1000.0f) / 1000.0f);
                cfg.save();
                LinRtxPipeline.get().requestHistoryReset();
                this.rebuildWidgets();
            },
            "Decrease accepted noise threshold by 0.2%."
        ));
        addRenderableWidget(new RtxStepButton(
            innerX + sliderW + nudgeW + 6, f1, nudgeW, rowH, "+",
            () -> {
                cfg.denoiseNoiseThreshold = Math.min(0.25f, Math.round((cfg.denoiseNoiseThreshold + 0.002f) * 1000.0f) / 1000.0f);
                cfg.save();
                LinRtxPipeline.get().requestHistoryReset();
                this.rebuildWidgets();
            },
            "Increase accepted noise threshold by 0.2%."
        ));

        int f2 = f1 + rowH + rowGap;
        int f3 = f2 + rowH + rowGap;
        if (cfg.denoiseMode.isOptix()) {
            addRenderableWidget(new RtxSlider(
                innerX, f2, halfW, rowH, 0.0, 1.0, cfg.optixBlendFactor, false,
                "OptiX Blend",
                v -> (v <= 0.005) ? "0% (Full AI)" : String.format(Locale.ROOT, "%d%% Raw", Math.round(v * 100.0)),
                v -> { cfg.optixBlendFactor = v.floatValue(); cfg.save(); },
                "Blends denoised AI output (0%) with raw noisy input (100%)."
            ));
            addRenderableWidget(new RtxToggleButton(
                rightX, f2, halfW, rowH, "Flow Disocclusion", cfg.optixFlowTrust,
                () -> {
                    cfg.optixFlowTrust = !cfg.optixFlowTrust;
                    cfg.save();
                    LinRtxPipeline.get().requestHistoryReset();
                    this.rebuildWidgets();
                },
                "Computes per-pixel depth/normal disocclusion confidence (flowTrustworthiness) for OptiX Temporal AI."
            ));

            int chipGap = 6;
            int optixChipW = (innerW - chipGap) / 2;
            addRenderableWidget(new RtxChipButton(
                innerX, f3, optixChipW, rowH,
                "OptiX Temporal AI", cfg.denoiseMode == DenoiseMode.OPTIX_TEMPORAL,
                () -> {
                    cfg.denoiseMode = DenoiseMode.OPTIX_TEMPORAL;
                    cfg.save();
                    LinRtxPipeline.get().requestHistoryReset();
                    this.rebuildWidgets();
                },
                "NVIDIA OptiX Temporal AOV AI denoiser with motion flow & internal temporal layers."
            ));
            addRenderableWidget(new RtxChipButton(
                innerX + optixChipW + chipGap, f3, optixChipW, rowH,
                "OptiX Spatial 1-Frame", cfg.denoiseMode == DenoiseMode.OPTIX_HDR,
                () -> {
                    cfg.denoiseMode = DenoiseMode.OPTIX_HDR;
                    cfg.save();
                    LinRtxPipeline.get().requestHistoryReset();
                    this.rebuildWidgets();
                },
                "NVIDIA OptiX single-frame AI HDR denoiser (zero temporal ghosting)."
            ));
        } else {
            addRenderableWidget(new RtxSlider(
                innerX, f2, halfW, rowH, 0.0, 0.96, cfg.denoiseTemporalBlend, false,
                "Temporal Blend",
                v -> String.format(Locale.ROOT, "%d%%", Math.round(v * 100.0)),
                v -> { cfg.denoiseTemporalBlend = v.floatValue(); cfg.save(); },
                "Maximum SVGF temporal history accumulation weight."
            ));
            addRenderableWidget(new RtxSlider(
                rightX, f2, halfW, rowH, 0.25, 2.50, cfg.denoiseStrength, false,
                "Spatial Strength",
                v -> String.format(Locale.ROOT, "%.2f", v),
                v -> { cfg.denoiseStrength = v.floatValue(); cfg.save(); },
                "Edge-stopping variance tolerance for SVGF À-Trous wavelet passes."
            ));

            addRenderableWidget(new RtxSlider(
                innerX, f3, innerW, rowH, 1, 5, cfg.denoiseAtrousPasses, false,
                "À-Trous Wavelet Passes",
                v -> Math.round(v) + " passes",
                v -> { cfg.denoiseAtrousPasses = (int) Math.round(v); cfg.save(); },
                "Number of multi-scale edge-preserving spatial filtering passes."
            ));
        }

        // Card 3: Static Auto-Stop, F1 & Flashback Export
        y = cardBottom(y, 3) + secGap;
        LinRtxNative.StatusSnapshot st = LinRtxPipeline.get().statusSnapshot();
        String autoHint = st.staticAccumFrozen()
            ? ("LOCKED (" + st.staticStableFrames() + "f)")
            : (cfg.autoStopAccum ? "Armed" : "Off");
        int a1 = addCard(y, 2, "AUTO-STOP, F1 & FLASHBACK EXPORT", autoHint);

        addRenderableWidget(new RtxToggleButton(
            innerX, a1, halfW, rowH, "Static Auto-Stop", cfg.autoStopAccum,
            () -> {
                cfg.autoStopAccum = !cfg.autoStopAccum;
                cfg.save();
                LinRtxPipeline.get().requestHistoryReset();
                this.rebuildWidgets();
            },
            "Monitors camera & GPU scene tiles; stops accumulation and locks the converged frame when a static picture is detected, waking instantly on any motion or lighting change."
        ));
        addRenderableWidget(new RtxSlider(
            rightX, a1, halfW, rowH, 8, 240, cfg.autoStopFrames, false,
            "Lock Delay",
            v -> Math.round(v) + " frames",
            v -> { cfg.autoStopFrames = (int) Math.round(v); cfg.save(); },
            "Consecutive static frames required before Auto-Stop locks accumulation."
        ));

        int a2 = a1 + rowH + rowGap;
        addRenderableWidget(new RtxSlider(
            innerX, a2, halfW, rowH, 0, 256, cfg.f1AccumFadeSamples, false,
            "F1 Accum Blend",
            v -> {
                int spp = (int) Math.round(v);
                return (spp <= 1) ? "100% Denoised" : (spp + " SPP -> Raw");
            },
            v -> { cfg.f1AccumFadeSamples = (int) Math.round(v); cfg.save(); },
            "During F1 still-screenshot mode (ignored during Flashback video export), gradually blends denoised output into raw accumulated path-traced samples."
        ));
        addRenderableWidget(new RtxSlider(
            rightX, a2, halfW, rowH, 0, 16, cfg.flashbackSubFrames, false,
            "Flashback Sub-Frames",
            v -> {
                int n = (int) Math.round(v);
                return (n <= 0) ? "Off (1x)" : ("+" + n + " (" + (n + 1) + "x SPP)");
            },
            v -> { cfg.flashbackSubFrames = (int) Math.round(v); cfg.save(); },
            "Extra convergence sub-frames rendered per Flashback exported video frame so DLSS-RR / DLSS-SR settle glossy reflections & dynamic lighting without 24fps lag or blotching."
        ));
    }

    private void buildNeuralTab(LinRtxConfig cfg, int yStart) {
        int innerX = contentX + 8;
        int innerW = contentW - 16;
        int halfW = (innerW - 6) / 2;
        int rightX = innerX + halfW + 6;

        // Card 1: Engine & Style
        int y = yStart;
        int r1 = addCard(y, 2, "DLSS 5 NEURAL ENGINE (DLSS-NR)", cfg.neuralStyle.displayName);
        addRenderableWidget(new RtxCycleButton(
            innerX, r1, halfW, rowH, "Engine", shortNeuralMode(cfg.neuralMode),
            () -> {
                cfg.neuralMode = nextEnum(cfg.neuralMode);
                cfg.save();
                LinRtxPipeline.get().requestHistoryReset();
                this.rebuildWidgets();
            },
            "Selects DLSS 5 Neural Engine backend (NGX Feature 18 or Vulkan Compute)."
        ));
        addRenderableWidget(new RtxToggleButton(
            rightX, r1, halfW, rowH, "Any-RTX Unlock", cfg.neuralUnlockAnyRtx,
            () -> {
                cfg.neuralUnlockAnyRtx = !cfg.neuralUnlockAnyRtx;
                cfg.save();
                LinRtxPipeline.get().requestHistoryReset();
                this.rebuildWidgets();
            },
            "Unlocks DLSS 5 Neural Engine across RTX 20/30/40/50 GPUs."
        ));

        int r2 = r1 + rowH + rowGap;
        NeuralStyle[] styles = NeuralStyle.values();
        int gap = 4;
        int sw = (innerW - gap * (styles.length - 1)) / styles.length;
        for (int i = 0; i < styles.length; i++) {
            NeuralStyle st = styles[i];
            addRenderableWidget(new RtxChipButton(
                innerX + i * (sw + gap), r2, sw, rowH,
                st.displayName, st == cfg.neuralStyle,
                () -> {
                    cfg.neuralStyle = st;
                    cfg.save();
                    LinRtxHudOverlay.showToast("LinRTX DLSS 5 Style -> " + st.displayName);
                    this.rebuildWidgets();
                },
                "DLSS 5 Neural Filter style: " + st.displayName
            ));
        }

        // Card 2: Placement & Scale
        y = cardBottom(y, 2) + secGap;
        int m1 = addCard(y, 2, "PIPELINE & WORKING RESOLUTION", cfg.neuralPreset.displayName);
        addRenderableWidget(new RtxCycleButton(
            innerX, m1, halfW, rowH, "Placement", cfg.neuralPlacement == NeuralPlacement.POST_SR ? "Post-SR" : "Pre-SR",
            () -> {
                cfg.neuralPlacement = nextEnum(cfg.neuralPlacement);
                cfg.save();
                LinRtxPipeline.get().requestHistoryReset();
                this.rebuildWidgets();
            },
            "Post-SR runs at display res pre-HUD; Pre-SR runs at render res before DLSS-SR."
        ));
        addRenderableWidget(new RtxCycleButton(
            rightX, m1, halfW, rowH, "Preset", cfg.neuralPreset.displayName,
            () -> {
                cfg.neuralPreset = nextEnum(cfg.neuralPreset);
                cfg.save();
                LinRtxPipeline.get().requestHistoryReset();
                this.rebuildWidgets();
            },
            "DLSSNR render quality preset: Auto, Quality (HT 5x5), or Small FP8 (3x3 Fast)."
        ));

        int m2 = m1 + rowH + rowGap;
        addRenderableWidget(new RtxSlider(
            innerX, m2, halfW, rowH, 0.0, 2.0, cfg.neuralIntensity, false,
            "Intensity",
            v -> String.format(Locale.ROOT, "%d%%", Math.round(v * 100.0)),
            v -> { cfg.neuralIntensity = v.floatValue(); cfg.save(); },
            "Master DLSS 5 Neural Filter blend strength."
        ));
        addRenderableWidget(new RtxSlider(
            rightX, m2, halfW, rowH, 0.50, 1.00, cfg.neuralWorkingScale, false,
            "Working Scale",
            v -> String.format(Locale.ROOT, "%.2fx", v),
            v -> { cfg.neuralWorkingScale = v.floatValue(); cfg.save(); },
            "Internal working analysis scale (lower = faster GPU cost)."
        ));

        // Card 3: Local Relight & Structure
        y = cardBottom(y, 2) + secGap;
        int t1 = addCard(y, 2, "RELIGHTING, STRUCTURE & MASKING", cfg.neuralUseAutoMask ? "Auto Mask ON" : "Manual");
        addRenderableWidget(new RtxSlider(
            innerX, t1, halfW, rowH, 0.0, 2.0, cfg.neuralLocalToneStrength, false,
            "Local Tone",
            v -> String.format(Locale.ROOT, "%d%%", Math.round(v * 100.0)),
            v -> { cfg.neuralLocalToneStrength = v.floatValue(); cfg.save(); },
            "Multi-scale neural relighting and crevice contact AO strength."
        ));
        addRenderableWidget(new RtxSlider(
            rightX, t1, halfW, rowH, 0.0, 2.0, cfg.neuralLocalStructureStrength, false,
            "Local Structure",
            v -> String.format(Locale.ROOT, "%d%%", Math.round(v * 100.0)),
            v -> { cfg.neuralLocalStructureStrength = v.floatValue(); cfg.save(); },
            "Edge-preserving micro-surface relief reconstruction."
        ));

        int t2 = t1 + rowH + rowGap;
        double initialSkinSlider = (cfg.neuralSkinStructureStrength < -0.5f) ? -0.25 : cfg.neuralSkinStructureStrength;
        addRenderableWidget(new RtxSlider(
            innerX, t2, halfW, rowH, -0.25, 2.0, initialSkinSlider, false,
            "Skin Struct",
            v -> (v < 0.0) ? "Auto" : String.format(Locale.ROOT, "%d%%", Math.round(v * 100.0)),
            v -> { cfg.neuralSkinStructureStrength = (v < 0.0) ? -1.0f : v.floatValue(); cfg.save(); },
            "Skin/organic micro-structure protection (-1 = Auto)."
        ));
        addRenderableWidget(new RtxToggleButton(
            rightX, t2, halfW, rowH, "Auto Mask", cfg.neuralUseAutoMask,
            () -> {
                cfg.neuralUseAutoMask = !cfg.neuralUseAutoMask;
                cfg.save();
                this.rebuildWidgets();
            },
            "Protects sky gradients, fast disocclusions, and organic skin tones."
        ));
    }

    private void buildFrameGenTab(LinRtxConfig cfg, int yStart) {
        int innerX = contentX + 8;
        int innerW = contentW - 16;
        int halfW = (innerW - 6) / 2;
        int rightX = innerX + halfW + 6;

        // Card 1: Multiplier
        int y = yStart;
        LinRtxNative.StatusSnapshot st = LinRtxPipeline.get().statusSnapshot();
        int r1 = addCard(y, 1, "DLSS-G OPTICAL FLOW FRAME GENERATION", "Max " + st.maxFgMultiplier() + "x on GPU");
        FrameGenMode[] fgModes = FrameGenMode.values();
        int gap = 5;
        int bw = (innerW - gap * (fgModes.length - 1)) / fgModes.length;
        for (int i = 0; i < fgModes.length; i++) {
            FrameGenMode m = fgModes[i];
            String shortLbl = (m == FrameGenMode.OFF) ? "Off (1x)" : (m.multiplier + "x Frame Gen");
            addRenderableWidget(new RtxChipButton(
                innerX + i * (bw + gap), r1, bw, rowH,
                shortLbl, m == cfg.fgMode,
                () -> {
                    cfg.fgMode = m;
                    cfg.save();
                    LinRtxPipeline.get().requestHistoryReset();
                    LinRtxHudOverlay.showToast("LinRTX Frame Gen -> " + m.displayName);
                    this.rebuildWidgets();
                },
                m.displayName + " (automatically bypassed during Flashback offline video export)."
            ));
        }

        // Card 2: UI Split & Present Backend
        y = cardBottom(y, 1) + secGap;
        int u1 = addCard(y, 2, "UI PROTECTION & PRESENTATION", st.swapchainStatus());
        addRenderableWidget(new RtxToggleButton(
            innerX, u1, halfW, rowH, "HUDless UI Split", cfg.hudlessSplit,
            () -> {
                cfg.hudlessSplit = !cfg.hudlessSplit;
                cfg.save();
                this.rebuildWidgets();
            },
            "Supplies pre-HUD world color to DLSS-G to prevent crosshairs and hotbars from warping."
        ));
        addRenderableWidget(new RtxToggleButton(
            rightX, u1, halfW, rowH, "Status HUD Pill", cfg.showStatusOverlay,
            () -> {
                cfg.showStatusOverlay = !cfg.showStatusOverlay;
                cfg.save();
                this.rebuildWidgets();
            },
            "Shows live top-left LinRTX status badge during gameplay."
        ));

        int u2 = u1 + rowH + rowGap;
        addRenderableWidget(new RtxCycleButton(
            innerX, u2, innerW, rowH, "Present Backend",
            cfg.presentBackend == PresentBackend.OPENGL ? "OpenGL Swap (Gamescope / Compat)" : "Vulkan HDR10 Swapchain",
            () -> {
                cfg.presentBackend = nextEnum(cfg.presentBackend);
                cfg.save();
                this.rebuildWidgets();
            },
            cfg.presentBackend.displayName
        ));
    }

    private void buildHdrTab(LinRtxConfig cfg, int yStart) {
        int innerX = contentX + 8;
        int innerW = contentW - 16;
        int halfW = (innerW - 6) / 2;
        int rightX = innerX + halfW + 6;

        // Card 1: HDR Engine & Format
        int y = yStart;
        int r1 = addCard(y, 2, "RTX HDR / TRUEHDR ENGINE", cfg.hdrTonePreset.displayName);
        addRenderableWidget(new RtxCycleButton(
            innerX, r1, halfW, rowH, "HDR Engine", shortHdrEngine(cfg.hdrEngine),
            () -> {
                cfg.hdrEngine = nextEnum(cfg.hdrEngine);
                cfg.save();
                this.rebuildWidgets();
            },
            cfg.hdrEngine.displayName
        ));
        addRenderableWidget(new RtxCycleButton(
            rightX, r1, halfW, rowH, "Output", shortHdrOutput(cfg.hdrOutputMode),
            () -> {
                cfg.hdrOutputMode = nextEnum(cfg.hdrOutputMode);
                cfg.save();
                this.rebuildWidgets();
            },
            cfg.hdrOutputMode.displayName
        ));

        int r2 = r1 + rowH + rowGap;
        addRenderableWidget(new RtxCycleButton(
            innerX, r2, halfW, rowH, "Tone Preset", cfg.hdrTonePreset.name(),
            () -> {
                HdrTonePreset next = nextEnum(cfg.hdrTonePreset);
                if (next == HdrTonePreset.CUSTOM) {
                    next = HdrTonePreset.CINEMATIC;
                }
                cfg.applyHdrPreset(next);
                cfg.save();
                this.rebuildWidgets();
            },
            cfg.hdrTonePreset.displayName
        ));
        addRenderableWidget(new RtxToggleButton(
            rightX, r2, halfW, rowH, "HDR Debanding", cfg.hdrDebanding,
            () -> {
                cfg.hdrDebanding = !cfg.hdrDebanding;
                cfg.save();
                this.rebuildWidgets();
            },
            "Reduces sky & dark-room gradient banding in 8-bit / 10-bit output."
        ));

        // Card 2: Tone Curve Controls
        y = cardBottom(y, 2) + secGap;
        int t1 = addCard(y, 3, "TONE MAPPING & PEAK LUMINANCE", cfg.hdrMaxLuminance + " nits");
        addRenderableWidget(new RtxSlider(
            innerX, t1, halfW, rowH, 50, 175, cfg.hdrContrast, false,
            "Contrast",
            v -> Math.round(v) + "%",
            v -> { cfg.hdrContrast = (int) Math.round(v); cfg.hdrTonePreset = HdrTonePreset.CUSTOM; cfg.save(); },
            "RTX HDR dynamic contrast."
        ));
        addRenderableWidget(new RtxSlider(
            rightX, t1, halfW, rowH, 50, 175, cfg.hdrSaturation, false,
            "Saturation",
            v -> Math.round(v) + "%",
            v -> { cfg.hdrSaturation = (int) Math.round(v); cfg.hdrTonePreset = HdrTonePreset.CUSTOM; cfg.save(); },
            "RTX HDR color saturation."
        ));

        int t2 = t1 + rowH + rowGap;
        addRenderableWidget(new RtxSlider(
            innerX, t2, halfW, rowH, 10, 100, cfg.hdrMiddleGray, false,
            "Middle Gray",
            v -> String.valueOf(Math.round(v)),
            v -> { cfg.hdrMiddleGray = (int) Math.round(v); cfg.hdrTonePreset = HdrTonePreset.CUSTOM; cfg.save(); },
            "Reference mid-tone exposure anchor."
        ));
        addRenderableWidget(new RtxSlider(
            rightX, t2, halfW, rowH, 400, 2000, cfg.hdrMaxLuminance, false,
            "Peak Nits",
            v -> Math.round(v) + " nt",
            v -> { cfg.hdrMaxLuminance = (int) Math.round(v); cfg.hdrTonePreset = HdrTonePreset.CUSTOM; cfg.save(); },
            "Target display peak luminance in nits."
        ));

        int t3 = t2 + rowH + rowGap;
        addRenderableWidget(new RtxSlider(
            innerX, t3, innerW, rowH, 0.0, 1.5, cfg.hdrHighlightBoost, false,
            "RTX Specular Highlight Boost",
            v -> String.format(Locale.ROOT, "%.2f", v),
            v -> { cfg.hdrHighlightBoost = v.floatValue(); cfg.hdrTonePreset = HdrTonePreset.CUSTOM; cfg.save(); },
            "Extra specular and emissive bloom lift."
        ));
    }

    @Override
    public void extractRenderState(GuiGraphicsExtractor gui, int mouseX, int mouseY, float delta) {
        LinRtxConfig cfg = LinRtxConfig.get();
        LinRtxPipeline pipe = LinRtxPipeline.get();
        LinRtxNative.StatusSnapshot st = pipe.statusSnapshot();

        // Soft dimmed backdrop over game world
        gui.fill(0, 0, this.width, this.height, 0x66040806);

        // Subtle outer drop shadow
        gui.fill(panelX - 3, panelY - 2, panelX + panelW + 3, panelY + panelH + 4, 0x60000000);

        // Main dark-glass panel
        gui.fill(panelX, panelY, panelX + panelW, panelY + panelH, COL_BG_PANEL);

        // Left sidebar surface
        gui.fill(panelX, panelY + headerH, panelX + sideW, panelY + panelH - footerTotalH, COL_BG_SIDEBAR);
        gui.fill(panelX + sideW, panelY + headerH, panelX + sideW + 1, panelY + panelH - footerTotalH, COL_BORDER_SUB);

        // Top brand header bar with gradient & RTX emerald accent strip
        gui.fillGradient(panelX, panelY, panelX + panelW, panelY + headerH, COL_BG_HEADER_T, COL_BG_HEADER_B);
        gui.fill(panelX, panelY, panelX + panelW, panelY + 2, COL_ACCENT);
        gui.fill(panelX, panelY + headerH - 1, panelX + panelW, panelY + headerH, COL_BORDER_SUB);

        // Brand emblem + title
        int badgeX = panelX + 10;
        int badgeY = panelY + 9;
        gui.fill(badgeX, badgeY, badgeX + 26, badgeY + 14, COL_ACCENT);
        gui.centeredText(this.font, "RTX", badgeX + 13, badgeY + 3, 0xFF071005);
        gui.text(this.font, "LinRTX Studio", badgeX + 32, badgeY + 3, COL_TEXT_PRIMARY, false);
        int subX = badgeX + 32 + this.font.width("LinRTX Studio") + 6;
        if (panelW >= 540) {
            gui.text(this.font, "DLSS 4.5 / 5 • Vulkan", subX, badgeY + 3, COL_TEXT_MUTED, false);
        }

        // Right-aligned live hardware & state pills in header
        int pillRight = panelX + panelW - 10;
        String gpuShort = compactGpuName(st.gpuName(), st.gpuArchName());
        pillRight = drawHeaderPill(gui, pillRight, badgeY, gpuShort, 0xFF14221B, COL_ACCENT, COL_ACCENT_HI) - 5;
        if (st.staticAccumFrozen()) {
            pillRight = drawHeaderPill(gui, pillRight, badgeY, "STATIC LOCK", 0xFF0E232B, COL_ACCENT_CYAN, COL_ACCENT_CYAN) - 5;
        } else if (st.flashbackExportActive() || FlashbackCompat.isExporting()) {
            pillRight = drawHeaderPill(gui, pillRight, badgeY, "FLASHBACK", 0xFF2B210E, COL_ACCENT_AMBER, COL_ACCENT_AMBER) - 5;
        }

        // Section cards inside content canvas (painted behind widgets)
        for (SectionCard card : cards) {
            gui.fill(card.x(), card.y(), card.x() + card.w(), card.y() + card.h(), COL_BG_CARD);
            gui.outline(card.x(), card.y(), card.w(), card.h(), COL_BORDER_CARD);
            gui.fill(card.x() + 1, card.y() + 1, card.x() + 3, card.y() + 12, COL_ACCENT);
            gui.text(this.font, card.title(), card.x() + 8, card.y() + 4, COL_TEXT_SECTION, false);
            if (card.rightHint() != null && !card.rightHint().isEmpty()) {
                int hw = this.font.width(card.rightHint());
                int maxRightW = card.w() - this.font.width(card.title()) - 20;
                if (maxRightW > 24) {
                    String hint = trimToWidth(card.rightHint(), maxRightW);
                    gui.text(this.font, hint, card.x() + card.w() - 7 - this.font.width(hint), card.y() + 4, COL_TEXT_MUTED, false);
                }
            }
        }

        // Sidebar mini resolution & active state box (bottom of sidebar)
        int miniH = 44;
        int miniY = panelY + panelH - footerTotalH - miniH - 6;
        if (miniY > panelY + headerH + 158) {
            gui.fill(panelX + 6, miniY, panelX + sideW - 6, miniY + miniH, 0xCC0E1713);
            gui.outline(panelX + 6, miniY, sideW - 12, miniH, COL_BORDER_SUB);
            String resTop = pipe.currentRenderWidth() > 0
                ? (pipe.currentRenderWidth() + "x" + pipe.currentRenderHeight())
                : "Standby";
            String resBot = pipe.currentDisplayWidth() > 0
                ? ("-> " + pipe.currentDisplayWidth() + "x" + pipe.currentDisplayHeight())
                : "NGX Idle";
            String drv = st.driverVersion().equals("-") ? "Vulkan" : ("DRV " + st.driverVersion());
            gui.text(this.font, trimToWidth(resTop, sideW - 20), panelX + 10, miniY + 5, COL_ACCENT_HI, false);
            gui.text(this.font, trimToWidth(resBot, sideW - 20), panelX + 10, miniY + 17, COL_TEXT_PRIMARY, false);
            gui.text(this.font, trimToWidth(drv, sideW - 20), panelX + 10, miniY + 30, COL_TEXT_MUTED, false);
        }

        // Bottom live telemetry strip + footer background
        int teleY = panelY + panelH - footerTotalH;
        gui.fill(panelX, teleY, panelX + panelW, panelY + panelH, COL_BG_TELEMETRY);
        gui.fill(panelX, teleY, panelX + panelW, teleY + 1, COL_BORDER_SUB);
        gui.fill(panelX, teleY + 26, panelX + panelW, teleY + 27, 0xFF17251E);

        // Render widgets on top of cards
        super.extractRenderState(gui, mouseX, mouseY, delta);

        // Telemetry strip text (2 crisp lines)
        String engineTag = st.dlssdActive()
            ? ("DLSS-RR " + RrPreset.fromNativeId(st.activeRrPreset()).name())
            : (cfg.dlssMode != DlssMode.OFF ? ("DLSS " + cfg.dlssPreset.name()) : "Native");
        String nrTag = st.dlssnrActive()
            ? (st.dlssnrUsingNgx() ? "F18" : "VK")
            : (cfg.neuralMode != NeuralEngineMode.OFF ? "WAIT" : "OFF");
        String autoTag = st.staticAccumFrozen()
            ? String.format(Locale.ROOT, "LOCKED (%df)", st.staticStableFrames())
            : String.format(Locale.ROOT, "Delta %.1f%%", st.lastSceneDelta() * 100.0f);
        String line1 = String.format(Locale.ROOT,
            "Engine: %s  •  Denoise: %s  •  Auto-Stop: %s  •  NR: %s",
            engineTag,
            st.denoiserActive() ? st.denoiserStatus() : cfg.denoiseMode.name(),
            autoTag,
            nrTag);

        String line2;
        int line2Color;
        if (!st.lastErrorMsg().isEmpty()) {
            line2 = "Note: " + st.lastErrorMsg();
            line2Color = COL_ACCENT_AMBER;
        } else {
            line2 = String.format(Locale.ROOT,
                "NGX=%s  DLSS=%s  RR=%s  OptiX=%s  FG=%dx  HDR=%s  •  Iris=%s  DH=%s  Flashback=%s",
                st.ngxReady() ? "OK" : "Off",
                st.dlssSupported() ? "OK" : "N/A",
                st.dlssdSupported() ? "OK" : "N/A",
                st.optixSupported() ? "OK" : "N/A",
                st.maxFgMultiplier(),
                st.trueHdrStatus(),
                IrisCompat.isLoaded() ? (IrisCompat.isPackInUse() ? "Active" : "Yes") : "No",
                DistantHorizonsCompat.isLoaded() ? "Yes" : "No",
                FlashbackCompat.isLoaded() ? (FlashbackCompat.isExporting() ? "Export" : "Yes") : "No");
            line2Color = COL_TEXT_MUTED;
        }
        gui.text(this.font, trimToWidth(line1, panelW - 22), panelX + 11, teleY + 4, COL_TEXT_PRIMARY, false);
        gui.text(this.font, trimToWidth(line2, panelW - 22), panelX + 11, teleY + 15, line2Color, false);

        // Crisp outer frame
        gui.outline(panelX, panelY, panelW, panelH, COL_BORDER_OUTER);
    }

    private int drawHeaderPill(GuiGraphicsExtractor gui, int rightEdge, int y, String text, int bg, int border, int fg) {
        int pw = this.font.width(text) + 10;
        int px = rightEdge - pw;
        gui.fill(px, y, px + pw, y + 14, bg);
        gui.outline(px, y, pw, 14, border);
        gui.text(this.font, text, px + 5, y + 3, fg, false);
        return px;
    }

    private static String compactGpuName(String gpuName, String archName) {
        String g = (gpuName == null || gpuName.isEmpty()) ? "GPU" : gpuName.replace("NVIDIA GeForce ", "");
        if (archName != null && !archName.isEmpty() && !archName.equals("-")) {
            int sp = archName.indexOf(' ');
            String shortArch = (sp > 0) ? archName.substring(0, sp) : archName;
            return g + " • " + shortArch;
        }
        return g;
    }

    private static String shortDlssMode(DlssMode m) {
        return switch (m) {
            case OFF -> "Off";
            case DLAA -> "DLAA 1.0x";
            case QUALITY -> "Quality";
            case BALANCED -> "Balanced";
            case PERFORMANCE -> "Perf 0.5x";
            case ULTRA_PERFORMANCE -> "Ultra Perf";
            case CUSTOM -> "Custom";
        };
    }

    private static String shortDenoiseMode(DenoiseMode m) {
        return switch (m) {
            case OFF -> "Off";
            case SVGF_ATROUS -> "SVGF HQ";
            case SVGF_FAST -> "SVGF Fast";
            case OPTIX_TEMPORAL -> "OptiX AI Temp";
            case OPTIX_HDR -> "OptiX AI 1-Fr";
        };
    }

    private static String shortGuideMode(GbufferGuideMode m) {
        return switch (m) {
            case AUTO -> "Auto";
            case CAMELLIA_IRIS -> "Iris Only";
            case SYNTHETIC -> "Synthetic";
            case NONE -> "None";
        };
    }

    private static String shortNeuralMode(NeuralEngineMode m) {
        return switch (m) {
            case OFF -> "Off";
            case AUTO -> "Auto";
            case NGX_ONLY -> "NGX F18";
            case VULKAN_ONLY -> "Vulkan NR";
        };
    }

    private static String shortHdrEngine(HdrEngineMode m) {
        return switch (m) {
            case OFF -> "Off";
            case AUTO -> "Auto";
            case TRUEHDR_ONLY -> "TrueHDR";
            case SHADER_ONLY -> "GPU Shader";
        };
    }

    private static String shortHdrOutput(HdrOutputMode m) {
        return switch (m) {
            case SDR_BOOST -> "SDR Boost";
            case PQ_BT2020 -> "HDR10 PQ";
            case SCRGB_FP16 -> "scRGB FP16";
        };
    }

    @Override
    public void onClose() {
        LinRtxConfig.get().save();
        if (this.minecraft != null) {
            this.minecraft.gui.setScreen(this.parent);
        }
    }

    private String trimToWidth(String text, int maxPx) {
        return trimStatic(this.font, text, maxPx);
    }

    private static String trimStatic(Font font, String text, int maxPx) {
        if (text == null) return "";
        if (font.width(text) <= maxPx) {
            return text;
        }
        String t = text;
        while (t.length() > 3 && font.width(t + "..") > maxPx) {
            t = t.substring(0, t.length() - 1);
        }
        return t + "..";
    }

    private static <E extends Enum<E>> E nextEnum(E cur) {
        @SuppressWarnings("unchecked")
        E[] vals = (E[]) cur.getDeclaringClass().getEnumConstants();
        return vals[(cur.ordinal() + 1) % vals.length];
    }

    // =========================================================================
    // Custom Sleek RTX Dark-Glass Widgets
    // =========================================================================

    private abstract class BaseRtxButton extends AbstractButton {
        private final Runnable action;

        BaseRtxButton(int x, int y, int w, int h, String label, Runnable action, String tooltip) {
            super(x, y, w, h, Component.literal(label));
            this.action = action;
            if (tooltip != null && !tooltip.isEmpty()) {
                setTooltip(Tooltip.create(Component.literal(tooltip)));
            }
        }

        @Override
        public void onPress(InputWithModifiers input) {
            if (action != null) {
                action.run();
            }
        }

        @Override
        protected void updateWidgetNarration(NarrationElementOutput output) {
            defaultButtonNarrationText(output);
        }
    }

    private final class RtxNavTab extends BaseRtxButton {
        private final String icon;
        private final String label;
        private final boolean selected;
        private final boolean featureOn;

        RtxNavTab(int x, int y, int w, int h, String icon, String label,
                  boolean selected, boolean featureOn, Runnable onClick) {
            super(x, y, w, h, label, onClick, null);
            this.icon = icon;
            this.label = label;
            this.selected = selected;
            this.featureOn = featureOn;
        }

        @Override
        protected void extractContents(GuiGraphicsExtractor gui, int mouseX, int mouseY, float delta) {
            int x = getX(), y = getY(), w = getWidth(), h = getHeight();
            boolean hov = isHoveredOrFocused();
            int bg = selected ? 0xE6182B1E : (hov ? 0xCC121E17 : 0x00000000);
            if (bg != 0) {
                gui.fill(x, y, x + w, y + h, bg);
            }
            if (selected) {
                gui.fill(x, y + 2, x + 3, y + h - 2, COL_ACCENT);
                gui.outline(x, y, w, h, 0xFF2D5433);
            } else if (hov) {
                gui.outline(x, y, w, h, 0xFF263F30);
            }
            int textY = y + (h - 8) / 2;
            int iconColor = selected ? COL_ACCENT_HI : (hov ? 0xFFB8DAC2 : 0xFF6B8576);
            int txtColor = selected ? COL_TEXT_PRIMARY : (hov ? 0xFFD9EDE0 : COL_TEXT_MUTED);
            gui.text(font, icon, x + 7, textY, iconColor, false);
            gui.text(font, trimStatic(font, label, w - 28), x + 18, textY, txtColor, false);

            // Live subsystem active indicator dot on right
            int dotX = x + w - 9;
            int dotY = y + h / 2 - 2;
            gui.fill(dotX, dotY, dotX + 4, dotY + 4, featureOn ? COL_ACCENT_HI : 0xFF2A3A32);
        }
    }

    private final class RtxToggleButton extends BaseRtxButton {
        private final String label;
        private final boolean enabledState;

        RtxToggleButton(int x, int y, int w, int h, String label, boolean enabledState,
                        Runnable onToggle, String tooltip) {
            super(x, y, w, h, label + ": " + (enabledState ? "ON" : "OFF"), onToggle, tooltip);
            this.label = label;
            this.enabledState = enabledState;
        }

        @Override
        protected void extractContents(GuiGraphicsExtractor gui, int mouseX, int mouseY, float delta) {
            int x = getX(), y = getY(), w = getWidth(), h = getHeight();
            boolean hov = isHoveredOrFocused();
            gui.fill(x, y, x + w, y + h, hov ? 0xEB1B2822 : 0xE0141E1A);
            gui.outline(x, y, w, h, hov ? COL_ACCENT : (enabledState ? 0xFF335C28 : COL_BORDER_SUB));

            int textY = y + (h - 8) / 2;
            gui.text(font, trimStatic(font, label, w - 38), x + 6, textY, COL_TEXT_PRIMARY, false);

            // Sliding toggle switch pill on right
            int swW = 24;
            int swH = 10;
            int swX = x + w - swW - 6;
            int swY = y + (h - swH) / 2;
            gui.fill(swX, swY, swX + swW, swY + swH, enabledState ? 0xFF5D9900 : 0xFF25322C);
            gui.outline(swX, swY, swW, swH, enabledState ? COL_ACCENT_HI : 0xFF3C4F46);
            int knobW = 9;
            int knobX = enabledState ? (swX + swW - knobW - 1) : (swX + 1);
            gui.fill(knobX, swY + 1, knobX + knobW, swY + swH - 1, enabledState ? 0xFFF4FFF0 : 0xFF8EA397);
        }
    }

    private final class RtxCycleButton extends BaseRtxButton {
        private final String label;
        private final String valueText;

        RtxCycleButton(int x, int y, int w, int h, String label, String valueText,
                       Runnable onClick, String tooltip) {
            super(x, y, w, h, label + ": " + valueText, onClick, tooltip);
            this.label = label;
            this.valueText = valueText;
        }

        @Override
        protected void extractContents(GuiGraphicsExtractor gui, int mouseX, int mouseY, float delta) {
            int x = getX(), y = getY(), w = getWidth(), h = getHeight();
            boolean hov = isHoveredOrFocused();
            gui.fill(x, y, x + w, y + h, hov ? 0xEB1B2822 : 0xE0141E1A);
            gui.outline(x, y, w, h, hov ? COL_ACCENT : COL_BORDER_SUB);

            int textY = y + (h - 8) / 2;
            int valW = Math.min(w / 2 + 8, font.width(valueText));
            String clippedVal = trimStatic(font, valueText, Math.max(24, w / 2 + 8));
            valW = font.width(clippedVal);
            int maxLblW = Math.max(20, w - valW - 16);
            gui.text(font, trimStatic(font, label, maxLblW), x + 6, textY, COL_TEXT_MUTED, false);
            gui.text(font, clippedVal, x + w - 6 - valW, textY, hov ? COL_ACCENT_HI : COL_TEXT_PRIMARY, false);
        }
    }

    private final class RtxChipButton extends BaseRtxButton {
        private final String label;
        private final boolean selected;

        RtxChipButton(int x, int y, int w, int h, String label, boolean selected,
                      Runnable onClick, String tooltip) {
            super(x, y, w, h, label, onClick, tooltip);
            this.label = label;
            this.selected = selected;
        }

        @Override
        protected void extractContents(GuiGraphicsExtractor gui, int mouseX, int mouseY, float delta) {
            int x = getX(), y = getY(), w = getWidth(), h = getHeight();
            boolean hov = isHoveredOrFocused();
            if (selected) {
                gui.fillGradient(x, y, x + w, y + h, 0xFF5D9A00, 0xFF427000);
                gui.outline(x, y, w, h, COL_ACCENT_HI);
            } else {
                gui.fill(x, y, x + w, y + h, hov ? 0xEB1D2C25 : 0xDC131D19);
                gui.outline(x, y, w, h, hov ? COL_ACCENT : COL_BORDER_SUB);
            }
            int textY = y + (h - 8) / 2;
            String t = trimStatic(font, label, w - 6);
            gui.centeredText(font, t, x + w / 2, textY, selected ? 0xFFFFFFFF : (hov ? COL_TEXT_PRIMARY : COL_TEXT_MUTED));
        }
    }

    private final class RtxStepButton extends BaseRtxButton {
        private final String glyph;

        RtxStepButton(int x, int y, int w, int h, String glyph, Runnable onClick, String tooltip) {
            super(x, y, w, h, glyph, onClick, tooltip);
            this.glyph = glyph;
        }

        @Override
        protected void extractContents(GuiGraphicsExtractor gui, int mouseX, int mouseY, float delta) {
            int x = getX(), y = getY(), w = getWidth(), h = getHeight();
            boolean hov = isHoveredOrFocused();
            gui.fill(x, y, x + w, y + h, hov ? 0xFF233829 : 0xE0141E1A);
            gui.outline(x, y, w, h, hov ? COL_ACCENT_HI : COL_BORDER_SUB);
            gui.centeredText(font, glyph, x + w / 2, y + (h - 8) / 2, hov ? COL_ACCENT_HI : COL_TEXT_PRIMARY);
        }
    }

    private final class RtxActionButton extends BaseRtxButton {
        private final String label;
        private final boolean primary;

        RtxActionButton(int x, int y, int w, int h, String label, boolean primary,
                        Runnable onClick, String tooltip) {
            super(x, y, w, h, label, onClick, tooltip);
            this.label = label;
            this.primary = primary;
        }

        @Override
        protected void extractContents(GuiGraphicsExtractor gui, int mouseX, int mouseY, float delta) {
            int x = getX(), y = getY(), w = getWidth(), h = getHeight();
            boolean hov = isHoveredOrFocused();
            if (primary) {
                gui.fillGradient(x, y, x + w, y + h, hov ? 0xFF76B900 : 0xFF5D9600, hov ? 0xFF568D00 : 0xFF3E6A00);
                gui.outline(x, y, w, h, COL_ACCENT_HI);
            } else {
                gui.fill(x, y, x + w, y + h, hov ? 0xEB1D2B24 : 0xDC131D19);
                gui.outline(x, y, w, h, hov ? COL_ACCENT : COL_BORDER_SUB);
            }
            gui.centeredText(font, label, x + w / 2, y + (h - 8) / 2, primary ? 0xFFFFFFFF : (hov ? COL_TEXT_PRIMARY : COL_TEXT_MUTED));
        }
    }

    private final class RtxProfileCard extends BaseRtxButton {
        private final String title;
        private final String subtitle;
        private final boolean activeMatch;

        RtxProfileCard(int x, int y, int w, int h, String title, String subtitle,
                       boolean activeMatch, Runnable onClick) {
            super(x, y, w, h, title, onClick, subtitle);
            this.title = title;
            this.subtitle = subtitle;
            this.activeMatch = activeMatch;
        }

        @Override
        protected void extractContents(GuiGraphicsExtractor gui, int mouseX, int mouseY, float delta) {
            int x = getX(), y = getY(), w = getWidth(), h = getHeight();
            boolean hov = isHoveredOrFocused();
            gui.fill(x, y, x + w, y + h, activeMatch ? 0xEB17291D : (hov ? 0xEB18251F : COL_BG_CARD));
            gui.outline(x, y, w, h, activeMatch ? COL_ACCENT_HI : (hov ? COL_ACCENT : COL_BORDER_CARD));
            gui.fill(x + 1, y + 1, x + 4, y + h - 1, activeMatch ? COL_ACCENT_HI : (hov ? COL_ACCENT : 0xFF2B4336));

            if (h >= 28) {
                gui.text(font, trimStatic(font, title, w - 66), x + 10, y + 5,
                    activeMatch ? COL_ACCENT_HI : COL_TEXT_PRIMARY, false);
                gui.text(font, trimStatic(font, subtitle, w - 66), x + 10, y + 16, COL_TEXT_MUTED, false);
            } else {
                gui.text(font, trimStatic(font, title + " — " + subtitle, w - 66), x + 10, y + (h - 8) / 2,
                    activeMatch ? COL_ACCENT_HI : COL_TEXT_PRIMARY, false);
            }

            String badge = activeMatch ? "ACTIVE" : (hov ? "APPLY" : "");
            if (!badge.isEmpty()) {
                int bw = font.width(badge) + 8;
                int bx = x + w - bw - 6;
                int by = y + (h - 12) / 2;
                gui.fill(bx, by, bx + bw, by + 12, activeMatch ? 0xFF477A00 : 0xFF1F3329);
                gui.outline(bx, by, bw, 12, activeMatch ? COL_ACCENT_HI : COL_ACCENT);
                gui.centeredText(font, badge, bx + bw / 2, by + 2, 0xFFFFFFFF);
            }
        }
    }

    private final class RtxSlider extends AbstractSliderButton {
        private final double minVal;
        private final double maxVal;
        private final boolean quadraticPrecision;
        private final String label;
        private final Function<Double, String> valueFormatter;
        private final Consumer<Double> onChange;
        private String formattedVal;

        RtxSlider(int x, int y, int w, int h, double minVal, double maxVal, double initial,
                  boolean quadraticPrecision, String label,
                  Function<Double, String> valueFormatter, Consumer<Double> onChange, String tooltip) {
            super(x, y, w, h, Component.literal(label),
                toNormalized(initial, minVal, maxVal, quadraticPrecision));
            this.minVal = minVal;
            this.maxVal = maxVal;
            this.quadraticPrecision = quadraticPrecision;
            this.label = label;
            this.valueFormatter = valueFormatter;
            this.onChange = onChange;
            this.formattedVal = valueFormatter.apply(initial);
            if (tooltip != null && !tooltip.isEmpty()) {
                setTooltip(Tooltip.create(Component.literal(tooltip)));
            }
            updateMessage();
        }

        private static double toNormalized(double actual, double min, double max, boolean quad) {
            double t = Math.max(0.0, Math.min(1.0, (actual - min) / (max - min)));
            return quad ? Math.sqrt(t) : t;
        }

        private double currentActual() {
            double t = quadraticPrecision ? (this.value * this.value) : this.value;
            return minVal + t * (maxVal - minVal);
        }

        @Override
        protected void updateMessage() {
            this.formattedVal = valueFormatter.apply(currentActual());
            setMessage(Component.literal(label + ": " + formattedVal));
        }

        @Override
        protected void applyValue() {
            onChange.accept(currentActual());
        }

        @Override
        public void extractWidgetRenderState(GuiGraphicsExtractor gui, int mouseX, int mouseY, float delta) {
            int x = getX(), y = getY(), w = getWidth(), h = getHeight();
            boolean hov = isHoveredOrFocused();
            gui.fill(x, y, x + w, y + h, hov ? 0xEB1A2721 : 0xE0131D19);
            gui.outline(x, y, w, h, hov ? COL_ACCENT : COL_BORDER_SUB);

            // Subtle progress wash behind bottom track
            int fillW = (int) Math.round((w - 2) * this.value);
            if (fillW > 0) {
                gui.fill(x + 1, y + h - 4, x + 1 + fillW, y + h - 1, COL_ACCENT);
                gui.fill(x + 1, y + 1, x + 1 + fillW, y + h - 4, 0x2876B900);
            }
            // Recessed baseline track
            gui.fill(x + 1 + fillW, y + h - 3, x + w - 1, y + h - 1, 0xFF20312A);

            // Crisp thumb indicator bar
            int thumbX = x + 1 + Math.max(0, Math.min(w - 5, (int) Math.round((w - 5) * this.value)));
            gui.fill(thumbX, y + h - 6, thumbX + 3, y + h - 1, hov ? 0xFFFFFFFF : COL_ACCENT_HI);

            // Split left label + right exact value readout (never collides)
            int textY = y + Math.max(2, (h - 11) / 2);
            String valStr = trimStatic(font, formattedVal, Math.max(28, w / 2 + 12));
            int valW = font.width(valStr);
            int maxLblW = Math.max(20, w - valW - 16);
            gui.text(font, trimStatic(font, label, maxLblW), x + 6, textY, COL_TEXT_MUTED, false);
            gui.text(font, valStr, x + w - 6 - valW, textY, hov ? COL_ACCENT_HI : COL_TEXT_PRIMARY, false);
            handleCursor(gui);
        }
    }
}
