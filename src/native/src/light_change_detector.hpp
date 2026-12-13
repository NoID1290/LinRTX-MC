#pragma once

#include "compute_pipeline.hpp"
#include "vk_ngx_context.hpp"

#include <cstdint>
#include <string>

namespace linrtx {

struct LightJumpResult {
    bool shouldReset = false;
    uint32_t validTiles = 0;
    float changedRatio = 0.0f;
    float meanShift = 0.0f;
};

/**
 * Pure statistical evaluator over 16x9 tiled signed lighting-shift stats (unit-tested).
 * Each tile stores (signedRelShift, absDelta, currLuma, validFlag).
 */
LightJumpResult evaluateLightJumpStats(const float* tileRgbaStats,
                                       uint32_t tileCount,
                                       bool flashbackExport);

/**
 * GPU motion-compensated tiled dynamic-lighting step detector for Pre-Tonemap
 * DLSS-RR & Stage-1 DLSS-SR. Compares current raw 1-SPP linear HDR against
 * previous raw 1-SPP linear HDR (zero Jensen bias) to detect abrupt room-wide
 * illumination switches (such as redstone lamps snapping ON/OFF) while ignoring
 * camera motion, moving geometry disocclusions, and steady 1-SPP noise.
 */
class LightChangeDetector {
public:
    static constexpr uint32_t kGridW = 16;
    static constexpr uint32_t kGridH = 9;
    static constexpr uint32_t kTileCount = kGridW * kGridH;

    void destroy(VkNgxContext& ctx);
    void reset();

    bool hasHistoryFor(uint32_t width, uint32_t height, VkFormat fmt) const;

    /**
     * Dispatches the 16x9 motion-reprojected lighting-change pass comparing
     * current raw linear HDR against previous raw linear HDR and copies stats
     * into host-coherent memory.
     */
    bool recordDetectPass(VkNgxContext& ctx,
                          VkCommandBuffer cmd,
                          SharedTexture& currRawHdr,
                          SharedTexture& currDepth,
                          SharedTexture& currMvec,
                          bool reverseZ,
                          float nearPlane,
                          float farPlane,
                          std::string& outError);

    /**
     * Evaluates the host-coherent tile stats after the GPU fence completes.
     * Enforces a brief post-reset cooldown to prevent back-to-back double resets.
     */
    LightJumpResult evaluateReadback(bool flashbackExport);

    /**
     * Captures the current raw 1-SPP linear HDR input and depth as next frame's reference.
     */
    bool recordCapture(VkNgxContext& ctx,
                       VkCommandBuffer cmd,
                       SharedTexture& rawHdrIn,
                       SharedTexture& depthTex,
                       std::string& outError);

    bool readbackReady() const { return readbackValid_; }

private:
    bool ensureInit(VkNgxContext& ctx, std::string& outError);
    bool ensureResources(VkNgxContext& ctx,
                         uint32_t width,
                         uint32_t height,
                         VkFormat hdrFmt,
                         std::string& outError);

    ComputePass detectPass_;
    SharedTexture prevRawHdr_;
    SharedTexture prevDepth_;
    SharedTexture statsTex_;

    VkBuffer readbackBuf_ = VK_NULL_HANDLE;
    VkDeviceMemory readbackMem_ = VK_NULL_HANDLE;
    void* readbackMapped_ = nullptr;

    uint32_t width_ = 0;
    uint32_t height_ = 0;
    VkFormat format_ = VK_FORMAT_UNDEFINED;

    bool initialized_ = false;
    bool hasHistory_ = false;
    bool readbackValid_ = false;
    uint32_t cooldownFrames_ = 0;
};

} // namespace linrtx
