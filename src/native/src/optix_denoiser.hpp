#pragma once

#include "compute_pipeline.hpp"
#include "vk_ngx_context.hpp"

#include <cstddef>
#include <cstdint>
#include <string>

namespace linrtx {

/**
 * NVIDIA OptiX AI-Accelerated Denoiser running via zero-copy Vulkan <-> CUDA
 * external memory & semaphore interop (dynamically loading libcuda.so.1 and
 * libnvoptix.so.1 at runtime with zero compile-time CUDA/OptiX SDK dependency).
 *
 * Supports two independent temporal history banks:
 *   - Bank 0: Stage-1 World
 *   - Bank 1: Iris Pre-Tonemap linear HDR (e.g. CineX colortex5)
 */
class OptixDenoiser {
public:
    struct Params {
        uint32_t width = 0;
        uint32_t height = 0;
        bool resetHistory = false;
        bool temporal = true;
        bool useGuides = true;
        bool useFlowTrust = true;
        bool flipColorY = false;
        bool inputIsSrgb = false;
        bool depthIsTopLeft = true;
        bool reverseZ = true;
        bool normalsAreWorld = true;
        bool normalsPacked01 = false;
        float nearPlane = 0.05f;
        float farPlane = 256.0f;
        float blendFactor = 0.0f;
        float jitterX = 0.0f;
        float jitterY = 0.0f;
        const float* worldToView = nullptr;
        uint32_t bankIndex = 0; // 0 = Stage-1, 1 = Pre-Tonemap Iris HDR
    };

    bool init(VkNgxContext& ctx);
    void destroy(VkNgxContext& ctx);

    bool isSupported() const { return supported_; }
    const std::string& versionString() const { return versionStr_; }

    void resetHistory(uint32_t bankIndex);

    bool runPrepassAndDenoise(VkNgxContext& ctx,
                              const Params& params,
                              SharedTexture& colorIn,
                              SharedTexture& depthIn,
                              SharedTexture& mvecIn,
                              SharedTexture* albedoOpt,
                              SharedTexture* normalsOpt,
                              SharedTexture* materialOpt,
                              VkSemaphore waitGlSem,
                              VkSemaphore& outReadyVkSem,
                              bool& outConsumedWaitSem,
                              std::string& outError);

    bool recordUnpack(VkNgxContext& ctx,
                      VkCommandBuffer cmd,
                      uint32_t bankIndex,
                      SharedTexture& colorOut,
                      bool outputIsSrgb,
                      std::string& outError);

private:
    struct InteropBuffer {
        VkBuffer vkBuf = VK_NULL_HANDLE;
        VkDeviceMemory vkMem = VK_NULL_HANDLE;
        VkDeviceSize size = 0;
        void* cuExtMem = nullptr;
        uint64_t cuPtr = 0;
    };

    struct HistoryBank {
        void* denoiser = nullptr; // OptixDenoiser
        uint32_t width = 0;
        uint32_t height = 0;
        bool temporal = false;
        bool useGuides = false;
        bool useFlowTrust = false;

        InteropBuffer beautyBuf;
        InteropBuffer albedoBuf;
        InteropBuffer normalBuf;
        InteropBuffer flowBuf;
        InteropBuffer flowTrustBuf;
        InteropBuffer outBuf[2];

        SharedTexture geoTex[2];
        uint32_t geoIdx = 0;
        bool hasValidGeo = false;

        uint64_t stateBuf = 0;
        size_t stateSize = 0;
        uint64_t scratchBuf = 0;
        size_t scratchSize = 0;
        uint64_t avgColorBuf = 0;
        uint64_t internalGuideBuf[2]{};
        size_t internalGuideBytes = 0;
        size_t internalGuidePixelBytes = 0;

        uint32_t currIdx = 0;
        uint32_t lastOutIdx = 0;
        bool hasValidHistory = false;
        float prevJitterX = 0.0f;
        float prevJitterY = 0.0f;
        bool hasPrevJitter = false;
    };

    bool ensureBank(VkNgxContext& ctx, HistoryBank& bank, const Params& p, std::string& outError);
    void destroyBank(VkNgxContext& ctx, HistoryBank& bank);
    bool createInteropBuffer(VkNgxContext& ctx, size_t sizeBytes, InteropBuffer& outBuf, std::string& outError);
    void destroyInteropBuffer(VkNgxContext& ctx, InteropBuffer& buf);

    struct DynApi;
    DynApi* api_ = nullptr;

    void* cudaLib_ = nullptr;
    void* optixLib_ = nullptr;
    int cuDev_ = -1;
    void* cuCtx_ = nullptr;
    void* cuStream_ = nullptr;
    void* optixCtx_ = nullptr;

    VkCommandBuffer prepCmdBuf_ = VK_NULL_HANDLE;
    VkFence prepFence_ = VK_NULL_HANDLE;
    VkSemaphore vkToCudaSem_ = VK_NULL_HANDLE;
    VkSemaphore cudaToVkSem_ = VK_NULL_HANDLE;
    void* vkToCudaCudaSem_ = nullptr;
    void* cudaToVkCudaSem_ = nullptr;

    ComputePass prepPass_;
    ComputePass unpackPass_;
    SharedTexture dummyTex_;
    VkBuffer dummyVkBuf_ = VK_NULL_HANDLE;
    VkDeviceMemory dummyVkMem_ = VK_NULL_HANDLE;

    HistoryBank banks_[2]{};
    bool supported_ = false;
    std::string versionStr_ = "Unavailable";
};

} // namespace linrtx
