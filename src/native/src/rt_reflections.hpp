#pragma once

#include "compute_pipeline.hpp"
#include "vk_ngx_context.hpp"

#include <array>
#include <cstdint>
#include <string>

namespace linrtx {

/**
 * Hardware-accelerated Vulkan ray query reflection tracer (VK_KHR_acceleration_structure
 * + VK_KHR_ray_query). Imports CineX ControlSSBO / QuadGeomSSBO / QuadAttrSSBO and G-buffers
 * via GL_EXT_memory_object_fd, builds/caches static + dynamic triangle BLAS/TLAS, and writes
 * primary specular reflection hit metadata to GL colortex12/colortex13.
 */
class RtReflectionEngine {
public:
    bool ensureInit(VkNgxContext& ctx, std::string& outError);
    void destroyGl(VkNgxContext& ctx);
    void destroyVk(VkNgxContext& ctx);
    void destroy(VkNgxContext& ctx);

    bool trace(VkNgxContext& ctx,
               const LinRtxRtReflectionConfig& cfg,
               int32_t& outStaticQuads,
               int32_t& outDynamicQuads,
               std::string& outError);

    // Pure Vulkan unit-test entry point operating directly on Vulkan buffers and textures.
    bool traceRawVulkanTest(VkNgxContext& ctx,
                            const LinRtxRtReflectionConfig& cfg,
                            const SharedBuffer& ctrlBuf,
                            const SharedBuffer& geomBuf,
                            const SharedBuffer& attrBuf,
                            SharedTexture& depthTex,
                            SharedTexture& normalTex,
                            SharedTexture& materialTex,
                            SharedTexture& albedoTex,
                            SharedTexture& blockAtlasTex,
                            SharedTexture& outHitDirTex,
                            SharedTexture& outHitDataTex,
                            uint32_t terrainBankStride,
                            uint32_t dynamicQuadBase,
                            uint32_t activeBank,
                            uint32_t staticCount,
                            uint32_t dynamicCount,
                            uint32_t hashLo,
                            uint32_t hashHi,
                            std::string& outError);

private:
    struct BlasSlot {
        VkAccelerationStructureKHR handle = VK_NULL_HANDLE;
        SharedBuffer storage;
        SharedBuffer verts;
        SharedBuffer idxOpaque;
        SharedBuffer idxAlpha;
        VkDeviceAddress deviceAddr = 0;
        uint32_t capacityQuads = 0;
        uint32_t builtQuads = 0;
    };

    struct ControlSnapshot {
        uint32_t builtTerrainCount = 0;
        uint32_t builtDynamicCount = 0;
        uint32_t builtHashLo = 0;
        uint32_t builtHashHi = 0;
        int32_t anchorX = 0;
        int32_t anchorY = 0;
        int32_t anchorZ = 0;
        int32_t activeBank = 0;
        uint32_t terrainBankStride = 0;
        uint32_t dynamicQuadBase = 0;
        uint32_t rtFlags = 0;
        uint32_t rtMagic = 0;
        bool valid = false;
    };

    bool initTraceDescriptorPipeline(VkNgxContext& ctx, std::string& outError);
    bool ensureReadbackRing(VkNgxContext& ctx);
    void destroyReadbackRing(VkNgxContext& ctx);
    ControlSnapshot pollControlSnapshot(VkNgxContext& ctx, uint32_t controlSsboGlId, uint32_t copyBytes);

    bool ensureScratch(VkNgxContext& ctx, VkDeviceSize requiredBytes);
    VkDeviceAddress alignedScratchAddr(const VkNgxContext& ctx) const;
    bool buildBlas(VkNgxContext& ctx,
                   VkCommandBuffer cmd,
                   BlasSlot& slot,
                   const SharedBuffer& geomBuf,
                   const SharedBuffer& attrBuf,
                   uint32_t quadBase,
                   uint32_t quadCount,
                   std::string& outError);
    bool buildTlas(VkNgxContext& ctx,
                   VkCommandBuffer cmd,
                   bool includeStatic,
                   bool includeDynamic,
                   std::string& outError);
    void destroyBlas(VkNgxContext& ctx, BlasSlot& slot);

    bool dispatchTrace(VkNgxContext& ctx,
                       VkCommandBuffer cmd,
                       const SharedBuffer& ctrlBuf,
                       const SharedBuffer& attrBuf,
                       SharedTexture& depthTex,
                       SharedTexture& normalTex,
                       SharedTexture& materialTex,
                       SharedTexture& albedoTex,
                       SharedTexture& blockAtlasTex,
                       SharedTexture& outHitDirTex,
                       SharedTexture& outHitDataTex,
                       uint32_t width,
                       uint32_t height,
                       bool hwRtActive,
                       uint32_t frameIndex,
                       float roughnessCutoff,
                       float maxDistance,
                       uint32_t expectedHashLo,
                       uint32_t expectedHashHi);

    ComputePass quadToTriPass_;
    bool initialized_ = false;

    VkSampler linearSampler_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout rtSetLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout rtPipeLayout_ = VK_NULL_HANDLE;
    VkPipeline rtPipeline_ = VK_NULL_HANDLE;
    VkDescriptorPool rtDescPool_ = VK_NULL_HANDLE;
    static constexpr uint32_t kMaxDescSets = 8;
    std::array<VkDescriptorSet, kMaxDescSets> rtDescSets_{};
    uint32_t nextDescSet_ = 0;

    // Interop SSBOs and G-buffer textures for OpenGL path
    SharedBuffer ctrlShared_;
    SharedBuffer geomShared_;
    SharedBuffer attrShared_;
    SharedTexture texDepth_;
    SharedTexture texNormal_;
    SharedTexture texMaterial_;
    SharedTexture texAlbedo_;
    SharedTexture texBlockAtlas_;
    SharedTexture texOutHitDir_;
    SharedTexture texOutHitData_;

    // 2-slot persistent-mapped fence-polled GL ControlSSBO readback ring
    std::array<GLuint, 2> ringGlBufs_{0, 0};
    std::array<void*, 2> ringMapped_{nullptr, nullptr};
    std::array<void*, 2> ringSync_{nullptr, nullptr};
    uint32_t ringIndex_ = 0;
    bool hasReadbackOnce_ = false;
    ControlSnapshot latestCtrl_{};

    // BLAS / TLAS acceleration structures
    BlasSlot staticBlas_;
    BlasSlot dynamicBlas_;
    SharedBuffer tlasStorage_;
    SharedBuffer tlasInstances_;
    SharedBuffer scratchBuf_;
    VkAccelerationStructureKHR tlasHandle_ = VK_NULL_HANDLE;

    // Diagnostic probe buffer (only copied on infrequent state-change log frames)
    SharedBuffer probeBuf_;
    uint32_t cachedCtrlGlId_ = 0;
    uint32_t cachedGeomGlId_ = 0;
    uint32_t cachedAttrGlId_ = 0;
    uint32_t cachedStaticCount_ = 0;
    uint32_t cachedStaticHashLo_ = 0;
    uint32_t cachedStaticHashHi_ = 0;
    int32_t cachedBank_ = -1;
    int32_t cachedAnchorX_ = 0;
    int32_t cachedAnchorY_ = 0;
    int32_t cachedAnchorZ_ = 0;
    uint32_t cachedBankStride_ = 0;
    bool staticBlasBuilt_ = false;
    int32_t lastDiagState_ = -1;
    uint32_t diagLogCount_ = 0;
};

} // namespace linrtx
