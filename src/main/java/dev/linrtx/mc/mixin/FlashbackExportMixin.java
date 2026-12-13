package dev.linrtx.mc.mixin;

import dev.linrtx.mc.render.LinRtxPipeline;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

/**
 * Ensures Flashback offline video exports render temporal convergence sub-frames
 * (via Flashback's built-in {@code ExportJob.extraDummyFrames}) when LinRTX
 * DLSS-RR / SVGF / DLSS-SR is active and Flashback's user setting is lower.
 *
 * <p>Eliminates 24fps 1-SPP glossy blotching on frames 2+ and multi-frame dynamic
 * lighting lag without altering replay ticks, camera keyframes, or audio timing.
 * Gated in {@link LinRtxMixinPlugin} so it only loads when Flashback is installed.
 */
@Mixin(targets = "com.moulberry.flashback.exporting.ExportJob", remap = false)
public abstract class FlashbackExportMixin {
    private static final Logger LINRTX_FB_LOGGER = LoggerFactory.getLogger("LinRTX-Flashback");

    @Shadow
    private int extraDummyFrames;

    @Inject(
        method = "run",
        at = @At(
            value = "INVOKE",
            target = "Lcom/moulberry/flashback/exporting/ExportJob;doExport(Lcom/moulberry/flashback/exporting/VideoWriter;Lcom/moulberry/flashback/exporting/SaveableFramebufferQueue;)V"
        ),
        require = 0
    )
    private void linrtx$configureExportSubFrames(CallbackInfo ci) {
        int requested = LinRtxPipeline.get().recommendedFlashbackDummyFrames();
        if (requested > this.extraDummyFrames) {
            LINRTX_FB_LOGGER.info(
                "LinRTX Flashback export convergence: boosting extraDummyFrames {} -> {} ({} samples/exported frame)",
                this.extraDummyFrames, requested, requested + 1
            );
            this.extraDummyFrames = requested;
        }
    }
}
