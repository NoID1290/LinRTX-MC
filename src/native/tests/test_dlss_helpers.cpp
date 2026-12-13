#include "dlss_nr.hpp"
#include "dlss_sr.hpp"
#include "light_change_detector.hpp"

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <vector>

#define CHECK_TRUE(cond)                                                     \
    do {                                                                     \
        if (!(cond)) {                                                       \
            std::fprintf(stderr, "FAIL: %s (%s:%d)\n", #cond, __FILE__, __LINE__); \
            return 1;                                                        \
        }                                                                    \
    } while (0)

int main() {
    using namespace linrtx;

    // 1. Explicit presets pass through unchanged
    assert(resolveNgxPerfQuality(LINRTX_DLSS_ULTRA_PERFORMANCE, 854, 480, 2560, 1440) ==
           NVSDK_NGX_PerfQuality_Value_UltraPerformance);
    assert(resolveNgxPerfQuality(LINRTX_DLSS_PERFORMANCE, 1280, 720, 2560, 1440) ==
           NVSDK_NGX_PerfQuality_Value_MaxPerf);
    assert(resolveNgxPerfQuality(LINRTX_DLSS_BALANCED, 1486, 836, 2560, 1440) ==
           NVSDK_NGX_PerfQuality_Value_Balanced);
    assert(resolveNgxPerfQuality(LINRTX_DLSS_QUALITY, 1708, 960, 2560, 1440) ==
           NVSDK_NGX_PerfQuality_Value_MaxQuality);
    assert(resolveNgxPerfQuality(LINRTX_DLSS_DLAA, 2560, 1440, 2560, 1440) ==
           NVSDK_NGX_PerfQuality_Value_DLAA);

    // 2. Custom mode selects NGX preset matching the actual scale ratio
    assert(resolveNgxPerfQuality(LINRTX_DLSS_CUSTOM, 854, 480, 2560, 1440) ==
           NVSDK_NGX_PerfQuality_Value_UltraPerformance);
    assert(resolveNgxPerfQuality(LINRTX_DLSS_CUSTOM, 1280, 720, 2560, 1440) ==
           NVSDK_NGX_PerfQuality_Value_MaxPerf);
    assert(resolveNgxPerfQuality(LINRTX_DLSS_CUSTOM, 1486, 836, 2560, 1440) ==
           NVSDK_NGX_PerfQuality_Value_Balanced);
    assert(resolveNgxPerfQuality(LINRTX_DLSS_CUSTOM, 1708, 960, 2560, 1440) ==
           NVSDK_NGX_PerfQuality_Value_MaxQuality);
    assert(resolveNgxPerfQuality(LINRTX_DLSS_CUSTOM, 2560, 1440, 2560, 1440) ==
           NVSDK_NGX_PerfQuality_Value_DLAA);

    // Degenerate dimensions must not divide by zero
    (void)resolveNgxPerfQuality(LINRTX_DLSS_CUSTOM, 0, 0, 0, 0);

    // 3. Even dimension rounding and max-bound clamping
    assert((clampEvenDim(855, 2560) & 1u) == 0u);
    assert(clampEvenDim(855, 2560) == 854u);
    assert(clampEvenDim(854, 2560) == 854u);
    assert(clampEvenDim(1487, 2560) == 1486u);
    assert(clampEvenDim(2560, 2560) == 2560u);
    assert(clampEvenDim(3000, 2560) == 2560u);

    // 4. DLSS 5 Neural Engine Filter working scale & preset normalization
    uint32_t ww = 0, wh = 0;
    computeNeuralWorkingSize(2560, 1440, 1.0f, ww, wh);
    CHECK_TRUE(ww == 2560u && wh == 1440u);

    computeNeuralWorkingSize(2560, 1440, 0.50f, ww, wh);
    CHECK_TRUE(ww == 1280u && wh == 720u);

    computeNeuralWorkingSize(1920, 1080, 0.25f, ww, wh); // clamps to 0.50f min
    CHECK_TRUE(ww == 960u && wh == 540u);

    computeNeuralWorkingSize(1920, 1080, 0.75f, ww, wh);
    CHECK_TRUE(ww == 1440u && wh == 810u);

    computeNeuralWorkingSize(0, 0, 0.75f, ww, wh);
    CHECK_TRUE(ww == 0u && wh == 0u);

    CHECK_TRUE(normalizeNeuralPreset(LINRTX_NEURAL_PRESET_AUTO) == 0u);
    CHECK_TRUE(normalizeNeuralPreset(LINRTX_NEURAL_PRESET_QUALITY) == 1u);
    CHECK_TRUE(normalizeNeuralPreset(LINRTX_NEURAL_PRESET_SMALL_FP8) == 2u);
    CHECK_TRUE(normalizeNeuralPreset(999) == 0u);

    // 5. Dynamic-lighting jump detector statistical guardrails (signed raw-vs-raw stats)
    constexpr uint32_t kTiles = LightChangeDetector::kTileCount;
    std::vector<float> stats(kTiles * 4u, 0.0f);

    // Steady 1-SPP noise with heavy symmetric +/-40% outlier tiles -> MUST NOT reset
    for (uint32_t i = 0; i < kTiles; ++i) {
        const float sign = (i % 2u == 0u) ? 1.0f : -1.0f;
        const bool noisy = (i < kTiles / 2u);
        stats[i * 4u + 0u] = noisy ? (sign * 0.40f) : (sign * 0.05f);
        stats[i * 4u + 1u] = noisy ? 0.03f : 0.004f;
        stats[i * 4u + 2u] = 0.15f;
        stats[i * 4u + 3u] = 1.0f;
    }
    LightJumpResult steadyFb = evaluateLightJumpStats(stats.data(), kTiles, true);
    CHECK_TRUE(!steadyFb.shouldReset);
    CHECK_TRUE(steadyFb.validTiles == kTiles);
    CHECK_TRUE(!evaluateLightJumpStats(stats.data(), kTiles, false).shouldReset);

    // Partial room lamp ON: 30% of tiles shift positively by +0.55 -> triggers on Flashback & live
    for (uint32_t i = 0; i < kTiles; ++i) {
        const bool lit = (i < (kTiles * 30u) / 100u);
        stats[i * 4u + 0u] = lit ? 0.55f : 0.02f;
        stats[i * 4u + 1u] = lit ? 0.08f : 0.003f;
        stats[i * 4u + 2u] = lit ? 0.25f : 0.08f;
        stats[i * 4u + 3u] = 1.0f;
    }
    CHECK_TRUE(evaluateLightJumpStats(stats.data(), kTiles, true).shouldReset);
    CHECK_TRUE(evaluateLightJumpStats(stats.data(), kTiles, false).shouldReset);

    // Full room lamp OFF: 85% of tiles shift negatively by -0.75 -> triggers in both live and Flashback
    for (uint32_t i = 0; i < kTiles; ++i) {
        stats[i * 4u + 0u] = (i < (kTiles * 85u) / 100u) ? -0.75f : -0.04f;
        stats[i * 4u + 1u] = 0.10f;
        stats[i * 4u + 2u] = 0.03f;
        stats[i * 4u + 3u] = 1.0f;
    }
    CHECK_TRUE(evaluateLightJumpStats(stats.data(), kTiles, true).shouldReset);
    CHECK_TRUE(evaluateLightJumpStats(stats.data(), kTiles, false).shouldReset);

    // Sky / fully disoccluded frame (<16 valid tiles) -> must NOT falsely reset
    std::fill(stats.begin(), stats.end(), 0.0f);
    for (uint32_t i = 0; i < 10u; ++i) {
        stats[i * 4u + 0u] = 0.90f;
        stats[i * 4u + 1u] = 0.20f;
        stats[i * 4u + 3u] = 1.0f;
    }
    CHECK_TRUE(!evaluateLightJumpStats(stats.data(), kTiles, true).shouldReset);

    std::printf("PASS: test_dlss_helpers\n");
    return 0;
}
