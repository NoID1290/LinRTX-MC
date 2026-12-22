#include "linrtx_api.h"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

int main() {
    // 1. Verify C ABI struct sizes and offsets match Java FFM MemoryLayout
    static_assert(sizeof(LinRtxInitConfig) == 80);
    static_assert(offsetof(LinRtxInitConfig, structSize) == 0);
    static_assert(offsetof(LinRtxInitConfig, enableValidation) == 4);
    static_assert(offsetof(LinRtxInitConfig, appId) == 8);
    static_assert(offsetof(LinRtxInitConfig, windowHandle) == 16);
    static_assert(offsetof(LinRtxInitConfig, nativeDisplayPtr) == 24);
    static_assert(offsetof(LinRtxInitConfig, nativeWindowHandle) == 32);
    static_assert(offsetof(LinRtxInitConfig, isWayland) == 40);
    static_assert(offsetof(LinRtxInitConfig, ngxLibDir) == 48);
    static_assert(offsetof(LinRtxInitConfig, trueHdrSearchDirs) == 56);
    static_assert(offsetof(LinRtxInitConfig, logDir) == 64);
    static_assert(offsetof(LinRtxInitConfig, neuralSearchDirs) == 72);

    static_assert(sizeof(LinRtxFrameConfig) == 672);
    static_assert(offsetof(LinRtxFrameConfig, colorInTexGlId) == 108);
    static_assert(offsetof(LinRtxFrameConfig, viewToClip) == 208);
    static_assert(offsetof(LinRtxFrameConfig, prevClipToClip) == 400);
    static_assert(offsetof(LinRtxFrameConfig, denoiseMode) == 464);
    static_assert(offsetof(LinRtxFrameConfig, diffuseAlbedoInTexGlId) == 496);
    static_assert(offsetof(LinRtxFrameConfig, worldToView) == 532);
    static_assert(offsetof(LinRtxFrameConfig, neuralMode) == 600);
    static_assert(offsetof(LinRtxFrameConfig, neuralWorkingScale) == 624);
    static_assert(offsetof(LinRtxFrameConfig, neuralSkinStructureStrength) == 640);
    static_assert(offsetof(LinRtxFrameConfig, denoiseNoiseThreshold) == 648);
    static_assert(offsetof(LinRtxFrameConfig, autoStopEnabled) == 652);
    static_assert(offsetof(LinRtxFrameConfig, autoStopFrames) == 656);
    static_assert(offsetof(LinRtxFrameConfig, autoStopSensitivity) == 660);
    static_assert(offsetof(LinRtxFrameConfig, optixBlendFactor) == 664);
    static_assert(offsetof(LinRtxFrameConfig, optixFlowTrustEnabled) == 668);

    static_assert(sizeof(LinRtxDenoiseConfig) == 560);
    static_assert(offsetof(LinRtxDenoiseConfig, rrMode) == 96);
    static_assert(offsetof(LinRtxDenoiseConfig, inputsTopLeftVk) == 108);
    static_assert(offsetof(LinRtxDenoiseConfig, f1AccumActive) == 112);
    static_assert(offsetof(LinRtxDenoiseConfig, f1FadeSamples) == 116);
    static_assert(offsetof(LinRtxDenoiseConfig, viewToClip) == 184);
    static_assert(offsetof(LinRtxDenoiseConfig, worldToView) == 440);
    static_assert(offsetof(LinRtxDenoiseConfig, frameTimeMs) == 504);
    static_assert(offsetof(LinRtxDenoiseConfig, noiseThreshold) == 508);
    static_assert(offsetof(LinRtxDenoiseConfig, cameraStatic) == 512);
    static_assert(offsetof(LinRtxDenoiseConfig, autoStopEnabled) == 516);
    static_assert(offsetof(LinRtxDenoiseConfig, autoStopFrames) == 520);
    static_assert(offsetof(LinRtxDenoiseConfig, flags) == 524);
    static_assert(offsetof(LinRtxDenoiseConfig, materialTexGlId) == 528);
    static_assert(offsetof(LinRtxDenoiseConfig, materialFormatGl) == 532);
    static_assert(offsetof(LinRtxDenoiseConfig, optixBlendFactor) == 536);
    static_assert(offsetof(LinRtxDenoiseConfig, optixFlowTrustEnabled) == 540);
    static_assert(offsetof(LinRtxDenoiseConfig, specGuideTexGlId) == 544);
    static_assert(offsetof(LinRtxDenoiseConfig, specGuideFormatGl) == 548);
    static_assert(offsetof(LinRtxDenoiseConfig, enableRtReflGuides) == 552);
    static_assert(offsetof(LinRtxDenoiseConfig, _padRtGuide) == 556);

    static_assert(sizeof(LinRtxRtReflectionConfig) == 104);
    static_assert(offsetof(LinRtxRtReflectionConfig, controlSsboGlId) == 16);
    static_assert(offsetof(LinRtxRtReflectionConfig, depthTexGlId) == 32);
    static_assert(offsetof(LinRtxRtReflectionConfig, outHitDirTexGlId) == 48);
    static_assert(offsetof(LinRtxRtReflectionConfig, controlSsboBytes) == 84);
    static_assert(offsetof(LinRtxRtReflectionConfig, maxDistance) == 100);

    static_assert(sizeof(LinRtxStatus) == 1520);
    static_assert(offsetof(LinRtxStatus, gpuName) == 64);
    static_assert(offsetof(LinRtxStatus, lastErrorMsg) == 640);
    static_assert(offsetof(LinRtxStatus, dlssdSupported) == 896);
    static_assert(offsetof(LinRtxStatus, dlssdVersion) == 912);
    static_assert(offsetof(LinRtxStatus, denoiserStatus) == 976);
    static_assert(offsetof(LinRtxStatus, dlssnrNgxLoaded) == 1104);
    static_assert(offsetof(LinRtxStatus, gpuArchName) == 1128);
    static_assert(offsetof(LinRtxStatus, dlssnrVersion) == 1160);
    static_assert(offsetof(LinRtxStatus, dlssnrStatus) == 1224);
    static_assert(offsetof(LinRtxStatus, staticAccumFrozen) == 1352);
    static_assert(offsetof(LinRtxStatus, staticStableFrames) == 1356);
    static_assert(offsetof(LinRtxStatus, lastSceneDelta) == 1360);
    static_assert(offsetof(LinRtxStatus, flashbackExportActive) == 1364);
    static_assert(offsetof(LinRtxStatus, optixSupported) == 1368);
    static_assert(offsetof(LinRtxStatus, optixActive) == 1372);
    static_assert(offsetof(LinRtxStatus, optixVersion) == 1376);
    static_assert(offsetof(LinRtxStatus, rtRayQuerySupported) == 1440);
    static_assert(offsetof(LinRtxStatus, rtReflActive) == 1444);
    static_assert(offsetof(LinRtxStatus, rtStaticQuadCount) == 1448);
    static_assert(offsetof(LinRtxStatus, rtDynamicQuadCount) == 1452);
    static_assert(offsetof(LinRtxStatus, rtStatusDetail) == 1456);

    std::printf("LinRtxInitConfig sizeof=%zu logDir_off=%zu\n",
                sizeof(LinRtxInitConfig), offsetof(LinRtxInitConfig, logDir));
    std::printf("LinRtxFrameConfig sizeof=%zu denoiseMode_off=%zu worldToView_off=%zu\n",
                sizeof(LinRtxFrameConfig),
                offsetof(LinRtxFrameConfig, denoiseMode),
                offsetof(LinRtxFrameConfig, worldToView));
    std::printf("LinRtxDenoiseConfig sizeof=%zu\n", sizeof(LinRtxDenoiseConfig));
    std::printf("LinRtxStatus sizeof=%zu dlssdSupported_off=%zu denoiserStatus_off=%zu\n",
                sizeof(LinRtxStatus),
                offsetof(LinRtxStatus, dlssdSupported),
                offsetof(LinRtxStatus, denoiserStatus));

    // Print critical offsets so Java FFM MemoryLayout stays 100% locked
    std::printf("FrameConfig offsets: displayWidth=%zu sharpness=%zu hdrContrast=%zu colorIn=%zu cameraNear=%zu viewToClip=%zu prevClipToClip=%zu\n",
                offsetof(LinRtxFrameConfig, displayWidth),
                offsetof(LinRtxFrameConfig, sharpness),
                offsetof(LinRtxFrameConfig, hdrContrast),
                offsetof(LinRtxFrameConfig, colorInTexGlId),
                offsetof(LinRtxFrameConfig, cameraNear),
                offsetof(LinRtxFrameConfig, viewToClip),
                offsetof(LinRtxFrameConfig, prevClipToClip));

    // 2. Verify invalid init struct guard returns clean error without crashing
    LinRtxInitConfig bad{};
    bad.structSize = 12;
    assert(linrtx_init(&bad) == -10);

    // 3. Verify analytical optimal resolution calculation (works even without NVIDIA Vulkan ICD)
    uint32_t rw = 0, rh = 0;
    float sharp = -1.0f;
    int32_t scaleRc = linrtx_get_optimal_scale(LINRTX_DLSS_QUALITY, 2560, 1440, &rw, &rh, &sharp);
    assert(scaleRc == 0 || scaleRc == 1);
    assert(rw > 0 && rw < 2560);
    assert(rh > 0 && rh < 1440);
    assert((rw & 1u) == 0u && (rh & 1u) == 0u);
    std::printf("DLSS Quality 1440p -> %ux%u (rc=%d)\n", rw, rh, scaleRc);

    rw = rh = 0;
    linrtx_get_optimal_scale(LINRTX_DLSS_DLAA, 1920, 1080, &rw, &rh, &sharp);
    assert(rw == 1920 && rh == 1080);

    rw = rh = 0;
    linrtx_get_optimal_scale(LINRTX_DLSS_ULTRA_PERFORMANCE, 3840, 2160, &rw, &rh, &sharp);
    assert(rw >= 1278 && rw <= 1282 && rh >= 718 && rh <= 722);

    // 4. Verify status readout & safe shutdown without prior successful GPU init
    LinRtxStatus st{};
    linrtx_get_status(&st);
    assert(st.structSize == sizeof(LinRtxStatus));
    linrtx_shutdown();

    std::printf("PASS: test_linrtx_abi\n");
    return 0;
}
