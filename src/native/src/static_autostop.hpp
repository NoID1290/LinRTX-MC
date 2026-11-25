#pragma once

#include "compute_pipeline.hpp"
#include "vk_ngx_context.hpp"

#include <cstdint>
#include <string>

namespace linrtx {

/**
 * GPU-assisted static-picture detector & accumulation auto-stop controller.
 *
 * Monitors both camera stillness (from CameraStateTracker) and actual GPU
 * 32x18 tiled radiance/depth deltas via a zero-stall 1-frame-pipelined readback.
 * When a static picture converges for `stopAfterFrames`, it locks the converged
 * denoised output to stop temporal accumulation/drift, and wakes up immediately
 * on the first frame any camera, block, mob, or dynamic light changes.
 */
class StaticAutoStop {
public:
    static constexpr uint32_t kGridW = 32;
    static constexpr uint32_t kGridH = 18;
    static constexpr uint32_t kTileCount = kGridW * kGridH;

    struct Decision {
        bool useFrozenOutput = false;   // Skip live accumulation; reuse frozen output
        bool captureFrozenThisFrame = false; // Run live denoise this frame, then freeze its output
        uint32_t stableFrames = 0;
        float sceneDelta = 0.0f;
    };

    void destroy(VkNgxContext& ctx);
    void resetBank(uint32_t bankIndex);

    /**
     * Evaluates previous frame's zero-stall GPU readback (must be called after
     * waitGpuIdleFence) and decides whether this frame stays locked or runs live.
     */
    Decision evaluateDecision(uint32_t bankIndex,
                              bool enabled,
                              uint32_t stopAfterFrames,
                              float sensitivity,
                              bool cameraStatic,
                              bool resetRequested,
                              uint32_t width,
                              uint32_t height,
                              VkFormat frozenFormat);

    /**
     * Dispatches the 32x18 tiled GPU change detector comparing current input vs reference
     * and schedules an async DMA copy into the bank's host-coherent readback buffer.
     */
    bool recordDetectPass(VkNgxContext& ctx,
                          VkCommandBuffer cmd,
                          uint32_t bankIndex,
                          SharedTexture& currColor,
                          SharedTexture& currDepth,
                          bool currIsHdr,
                          bool reverseZ,
                          float nearPlane,
                          float farPlane,
                          float sensitivity,
                          bool flipCurrY,
                          std::string& outError);

    /**
     * Snapshots current frame's converged output + depth into reference buffers
     * (and into frozenOutputTex when locking).
     */
    bool recordCapture(VkNgxContext& ctx,
                       VkCommandBuffer cmd,
                       uint32_t bankIndex,
                       SharedTexture& convergedColor,
                       SharedTexture& depthTex,
                       bool lockFrozenOutput,
                       std::string& outError);

    SharedTexture* frozenTexture(uint32_t bankIndex);
    bool isFrozen(uint32_t bankIndex) const;
    uint32_t stableFrames(uint32_t bankIndex) const;
    float lastSceneDelta(uint32_t bankIndex) const;

private:
    struct Bank {
        SharedTexture frozenOutput;
        SharedTexture refColor;
        SharedTexture refDepth;
        SharedTexture statsTex;

        VkBuffer readbackBuf = VK_NULL_HANDLE;
        VkDeviceMemory readbackMem = VK_NULL_HANDLE;
        void* readbackMapped = nullptr;

        uint32_t width = 0;
        uint32_t height = 0;
        VkFormat format = VK_FORMAT_UNDEFINED;

        bool hasReference = false;
        bool readbackValid = false;
        bool frozen = false;
        uint32_t stableFrames = 0;
        float lastSceneDelta = 0.0f;

        void destroy(VkNgxContext& ctx);
    };

    bool ensureInit(VkNgxContext& ctx, std::string& outError);
    bool ensureBankResources(VkNgxContext& ctx,
                             Bank& bank,
                             uint32_t colorW,
                             uint32_t colorH,
                             VkFormat colorFmt,
                             uint32_t depthW,
                             uint32_t depthH,
                             std::string& outError);

    ComputePass detectPass_;
    Bank banks_[2]{};
    bool initialized_ = false;
};

} // namespace linrtx
