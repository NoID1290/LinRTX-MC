package dev.linrtx.mc;

import dev.linrtx.mc.config.LinRtxEnums.DlssMode;
import dev.linrtx.mc.natives.LinRtxNative;
import dev.linrtx.mc.natives.NativeExtractor;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;

import java.lang.foreign.MemoryLayout.PathElement;
import java.nio.file.Files;
import java.nio.file.Path;

import static org.junit.jupiter.api.Assertions.*;

class NativeStructLayoutTest {
    @Test
    void ffmStructLayoutsMatchNativeAbi() {
        assertEquals(80L, LinRtxNative.INIT_CONFIG_LAYOUT.byteSize());
        assertEquals(64L, LinRtxNative.INIT_CONFIG_LAYOUT.byteOffset(PathElement.groupElement("logDir")));
        assertEquals(72L, LinRtxNative.INIT_CONFIG_LAYOUT.byteOffset(PathElement.groupElement("neuralSearchDirs")));

        assertEquals(672L, LinRtxNative.FRAME_CONFIG_LAYOUT.byteSize());
        assertEquals(108L, LinRtxNative.FRAME_CONFIG_LAYOUT.byteOffset(PathElement.groupElement("colorInTexGlId")));
        assertEquals(208L, LinRtxNative.FRAME_CONFIG_LAYOUT.byteOffset(PathElement.groupElement("viewToClip")));
        assertEquals(400L, LinRtxNative.FRAME_CONFIG_LAYOUT.byteOffset(PathElement.groupElement("prevClipToClip")));
        assertEquals(464L, LinRtxNative.FRAME_CONFIG_LAYOUT.byteOffset(PathElement.groupElement("denoiseMode")));
        assertEquals(532L, LinRtxNative.FRAME_CONFIG_LAYOUT.byteOffset(PathElement.groupElement("worldToView")));
        assertEquals(600L, LinRtxNative.FRAME_CONFIG_LAYOUT.byteOffset(PathElement.groupElement("neuralMode")));
        assertEquals(624L, LinRtxNative.FRAME_CONFIG_LAYOUT.byteOffset(PathElement.groupElement("neuralWorkingScale")));
        assertEquals(640L, LinRtxNative.FRAME_CONFIG_LAYOUT.byteOffset(PathElement.groupElement("neuralSkinStructureStrength")));
        assertEquals(648L, LinRtxNative.FRAME_CONFIG_LAYOUT.byteOffset(PathElement.groupElement("denoiseNoiseThreshold")));
        assertEquals(652L, LinRtxNative.FRAME_CONFIG_LAYOUT.byteOffset(PathElement.groupElement("autoStopEnabled")));
        assertEquals(656L, LinRtxNative.FRAME_CONFIG_LAYOUT.byteOffset(PathElement.groupElement("autoStopFrames")));
        assertEquals(660L, LinRtxNative.FRAME_CONFIG_LAYOUT.byteOffset(PathElement.groupElement("autoStopSensitivity")));
        assertEquals(664L, LinRtxNative.FRAME_CONFIG_LAYOUT.byteOffset(PathElement.groupElement("optixBlendFactor")));
        assertEquals(668L, LinRtxNative.FRAME_CONFIG_LAYOUT.byteOffset(PathElement.groupElement("optixFlowTrustEnabled")));

        assertEquals(560L, LinRtxNative.DENOISE_CONFIG_LAYOUT.byteSize());
        assertEquals(64L, LinRtxNative.DENOISE_CONFIG_LAYOUT.byteOffset(PathElement.groupElement("temporalBlend")));
        assertEquals(88L, LinRtxNative.DENOISE_CONFIG_LAYOUT.byteOffset(PathElement.groupElement("cameraNear")));
        assertEquals(96L, LinRtxNative.DENOISE_CONFIG_LAYOUT.byteOffset(PathElement.groupElement("rrMode")));
        assertEquals(108L, LinRtxNative.DENOISE_CONFIG_LAYOUT.byteOffset(PathElement.groupElement("inputsTopLeftVk")));
        assertEquals(112L, LinRtxNative.DENOISE_CONFIG_LAYOUT.byteOffset(PathElement.groupElement("f1AccumActive")));
        assertEquals(116L, LinRtxNative.DENOISE_CONFIG_LAYOUT.byteOffset(PathElement.groupElement("f1FadeSamples")));
        assertEquals(184L, LinRtxNative.DENOISE_CONFIG_LAYOUT.byteOffset(PathElement.groupElement("viewToClip")));
        assertEquals(440L, LinRtxNative.DENOISE_CONFIG_LAYOUT.byteOffset(PathElement.groupElement("worldToView")));
        assertEquals(504L, LinRtxNative.DENOISE_CONFIG_LAYOUT.byteOffset(PathElement.groupElement("frameTimeMs")));
        assertEquals(508L, LinRtxNative.DENOISE_CONFIG_LAYOUT.byteOffset(PathElement.groupElement("noiseThreshold")));
        assertEquals(512L, LinRtxNative.DENOISE_CONFIG_LAYOUT.byteOffset(PathElement.groupElement("cameraStatic")));
        assertEquals(516L, LinRtxNative.DENOISE_CONFIG_LAYOUT.byteOffset(PathElement.groupElement("autoStopEnabled")));
        assertEquals(520L, LinRtxNative.DENOISE_CONFIG_LAYOUT.byteOffset(PathElement.groupElement("autoStopFrames")));
        assertEquals(524L, LinRtxNative.DENOISE_CONFIG_LAYOUT.byteOffset(PathElement.groupElement("flags")));
        assertEquals(528L, LinRtxNative.DENOISE_CONFIG_LAYOUT.byteOffset(PathElement.groupElement("materialTexGlId")));
        assertEquals(532L, LinRtxNative.DENOISE_CONFIG_LAYOUT.byteOffset(PathElement.groupElement("materialFormatGl")));
        assertEquals(536L, LinRtxNative.DENOISE_CONFIG_LAYOUT.byteOffset(PathElement.groupElement("optixBlendFactor")));
        assertEquals(540L, LinRtxNative.DENOISE_CONFIG_LAYOUT.byteOffset(PathElement.groupElement("optixFlowTrustEnabled")));
        assertEquals(544L, LinRtxNative.DENOISE_CONFIG_LAYOUT.byteOffset(PathElement.groupElement("specGuideTexGlId")));
        assertEquals(548L, LinRtxNative.DENOISE_CONFIG_LAYOUT.byteOffset(PathElement.groupElement("specGuideFormatGl")));
        assertEquals(552L, LinRtxNative.DENOISE_CONFIG_LAYOUT.byteOffset(PathElement.groupElement("enableRtReflGuides")));
        assertEquals(556L, LinRtxNative.DENOISE_CONFIG_LAYOUT.byteOffset(PathElement.groupElement("_padRtGuide")));

        assertEquals(104L, LinRtxNative.RT_REFL_CONFIG_LAYOUT.byteSize());
        assertEquals(16L, LinRtxNative.RT_REFL_CONFIG_LAYOUT.byteOffset(PathElement.groupElement("controlSsboGlId")));
        assertEquals(32L, LinRtxNative.RT_REFL_CONFIG_LAYOUT.byteOffset(PathElement.groupElement("depthTexGlId")));
        assertEquals(48L, LinRtxNative.RT_REFL_CONFIG_LAYOUT.byteOffset(PathElement.groupElement("outHitDirTexGlId")));
        assertEquals(84L, LinRtxNative.RT_REFL_CONFIG_LAYOUT.byteOffset(PathElement.groupElement("controlSsboBytes")));
        assertEquals(100L, LinRtxNative.RT_REFL_CONFIG_LAYOUT.byteOffset(PathElement.groupElement("maxDistance")));

        assertEquals(1520L, LinRtxNative.STATUS_LAYOUT.byteSize());
        assertEquals(64L, LinRtxNative.STATUS_LAYOUT.byteOffset(PathElement.groupElement("gpuName")));
        assertEquals(640L, LinRtxNative.STATUS_LAYOUT.byteOffset(PathElement.groupElement("lastErrorMsg")));
        assertEquals(896L, LinRtxNative.STATUS_LAYOUT.byteOffset(PathElement.groupElement("dlssdSupported")));
        assertEquals(976L, LinRtxNative.STATUS_LAYOUT.byteOffset(PathElement.groupElement("denoiserStatus")));
        assertEquals(1104L, LinRtxNative.STATUS_LAYOUT.byteOffset(PathElement.groupElement("dlssnrNgxLoaded")));
        assertEquals(1128L, LinRtxNative.STATUS_LAYOUT.byteOffset(PathElement.groupElement("gpuArchName")));
        assertEquals(1160L, LinRtxNative.STATUS_LAYOUT.byteOffset(PathElement.groupElement("dlssnrVersion")));
        assertEquals(1224L, LinRtxNative.STATUS_LAYOUT.byteOffset(PathElement.groupElement("dlssnrStatus")));
        assertEquals(1352L, LinRtxNative.STATUS_LAYOUT.byteOffset(PathElement.groupElement("staticAccumFrozen")));
        assertEquals(1356L, LinRtxNative.STATUS_LAYOUT.byteOffset(PathElement.groupElement("staticStableFrames")));
        assertEquals(1360L, LinRtxNative.STATUS_LAYOUT.byteOffset(PathElement.groupElement("lastSceneDelta")));
        assertEquals(1364L, LinRtxNative.STATUS_LAYOUT.byteOffset(PathElement.groupElement("flashbackExportActive")));
        assertEquals(1368L, LinRtxNative.STATUS_LAYOUT.byteOffset(PathElement.groupElement("optixSupported")));
        assertEquals(1372L, LinRtxNative.STATUS_LAYOUT.byteOffset(PathElement.groupElement("optixActive")));
        assertEquals(1376L, LinRtxNative.STATUS_LAYOUT.byteOffset(PathElement.groupElement("optixVersion")));
        assertEquals(1440L, LinRtxNative.STATUS_LAYOUT.byteOffset(PathElement.groupElement("rtRayQuerySupported")));
        assertEquals(1444L, LinRtxNative.STATUS_LAYOUT.byteOffset(PathElement.groupElement("rtReflActive")));
        assertEquals(1448L, LinRtxNative.STATUS_LAYOUT.byteOffset(PathElement.groupElement("rtStaticQuadCount")));
        assertEquals(1452L, LinRtxNative.STATUS_LAYOUT.byteOffset(PathElement.groupElement("rtDynamicQuadCount")));
        assertEquals(1456L, LinRtxNative.STATUS_LAYOUT.byteOffset(PathElement.groupElement("rtStatusDetail")));
    }

    @Test
    void loadsLibLinRtxAndQueriesOptimalScale() {
        Path soPath = Path.of("src/main/resources/natives/linux-x86_64/liblinrtx.so").toAbsolutePath();
        assertTrue(LinRtxNative.loadLibrary(soPath), () -> "Failed loading " + soPath + ": " + LinRtxNative.getLoadError());

        int[] q1440 = LinRtxNative.getOptimalScale(DlssMode.QUALITY.nativeId, 2560, 1440);
        assertNotNull(q1440);
        assertEquals(1708, q1440[0]);
        assertEquals(960, q1440[1]);

        int[] dlaa1080 = LinRtxNative.getOptimalScale(DlssMode.DLAA.nativeId, 1920, 1080);
        assertNotNull(dlaa1080);
        assertEquals(1920, dlaa1080[0]);
        assertEquals(1080, dlaa1080[1]);

        // Uninitialized engine should fail gracefully with -1 without crashing
        assertEquals(-1, LinRtxNative.evaluateDenoise(LinRtxNative.scratchDenoiseConfig()));
    }

    @Test
    void nativeExtractorRefreshesStaleOrCorruptedBinaryByHash(@TempDir Path tempGameDir) throws Exception {
        NativeExtractor.ExtractedPaths first = NativeExtractor.extractAndDiscover(tempGameDir, null);
        assertTrue(Files.isRegularFile(first.linrtxSoPath()));
        assertTrue(Files.isRegularFile(first.libDir().resolve("libnvidia-ngx-dlssd.so.310.9.16")));
        assertTrue(Files.exists(first.libDir().resolve("libnvidia-ngx-dlssd.so")));
        long expectedSize = Files.size(first.linrtxSoPath());
        assertTrue(expectedSize > 10_000L);
        assertFalse(first.trueHdrSearchDirs().contains(".cache/uv"),
            () -> "Unexpected uv cache path in TrueHDR search dirs: " + first.trueHdrSearchDirs());
        assertTrue(first.neuralSearchDirs().contains("linrtx-ngx"));

        // Overwrite extracted liblinrtx.so while keeping the current version stamp to simulate stale cache
        Files.writeString(first.linrtxSoPath(), "stale-broken-so");
        NativeExtractor.ExtractedPaths refreshed = NativeExtractor.extractAndDiscover(tempGameDir, null);
        assertEquals(expectedSize, Files.size(refreshed.linrtxSoPath()));
    }
}
