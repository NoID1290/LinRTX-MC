#include "rt_reflections.hpp"

#include "native_log.hpp"
#include "ngx_worker.hpp"
#include "quad_to_tri_spv.h"
#include "rt_reflections_spv.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

namespace linrtx {

namespace {

constexpr uint32_t kRtMagic = 0x52545246u; // 'RTRF'
constexpr VkDeviceSize kQuadGeomStride = 48;
constexpr VkDeviceSize kQuadAttrStride = 32;
constexpr VkDeviceSize kCtrlBufferBytes = 1024;

constexpr VkImageUsageFlags kRtSrvUsage =
    VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
constexpr VkImageUsageFlags kRtStorageUsage =
    VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
    VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;

struct alignas(16) QuadToTriPush {
    uint32_t quadBase;
    uint32_t quadCount;
    uint32_t maxQuads;
    uint32_t totalSlots;
};
static_assert(sizeof(QuadToTriPush) == 16);

struct alignas(16) RtTracePush {
    uint32_t width;
    uint32_t height;
    uint32_t hwRtActive;
    uint32_t frameIndex;
    float roughnessCutoff;
    float maxDistance;
    uint32_t expectedHashLo;
    uint32_t expectedHashHi;
};
static_assert(sizeof(RtTracePush) == 32);

void mapRtGlFormat(GLenum glFmt, VkFormat fallbackVk, GLenum fallbackGl, VkFormat& outVk, GLenum& outGl) {
    switch (glFmt) {
        case 0x8814: // GL_RGBA32F
            outVk = VK_FORMAT_R32G32B32A32_SFLOAT;
            outGl = 0x8814;
            return;
        case 0x881A: // GL_RGBA16F
            outVk = VK_FORMAT_R16G16B16A16_SFLOAT;
            outGl = 0x881A;
            return;
        case 0x805B: // GL_RGBA16
            outVk = VK_FORMAT_R16G16B16A16_UNORM;
            outGl = 0x805B;
            return;
        case 0x8058: // GL_RGBA8
        case 0x8C43: // GL_SRGB8_ALPHA8
            outVk = VK_FORMAT_R8G8B8A8_UNORM;
            outGl = 0x8058;
            return;
        case 0x822E: // GL_R32F
            outVk = VK_FORMAT_R32_SFLOAT;
            outGl = 0x822E;
            return;
        default:
            outVk = fallbackVk;
            outGl = fallbackGl;
            return;
    }
}

uint32_t nextPow2AtLeast(uint32_t v, uint32_t minVal) {
    uint32_t r = std::max(v, minVal);
    --r;
    r |= r >> 1u;
    r |= r >> 2u;
    r |= r >> 4u;
    r |= r >> 8u;
    r |= r >> 16u;
    return r + 1u;
}

uint32_t readU32LE(const uint8_t* ptr, size_t off) {
    uint32_t v = 0;
    std::memcpy(&v, ptr + off, sizeof(v));
    return v;
}

int32_t readI32LE(const uint8_t* ptr, size_t off) {
    int32_t v = 0;
    std::memcpy(&v, ptr + off, sizeof(v));
    return v;
}

bool ensureTexDims(VkNgxContext& ctx,
                   SharedTexture& tex,
                   uint32_t w,
                   uint32_t h,
                   VkFormat vkFmt,
                   VkImageUsageFlags usage,
                   GLenum glFmt,
                   bool exportToGl) {
    if (tex.valid() && tex.width == w && tex.height == h && tex.vkFormat == vkFmt &&
        ((tex.glTex != 0) == exportToGl)) {
        return true;
    }
    return ctx.createSharedTexture(tex, w, h, vkFmt, usage, glFmt, exportToGl);
}

uint32_t queryGlBufferBytes(const GlDispatch& gl, GLuint bufId) {
    if (!bufId || !gl.pBindBuffer || !gl.pGetBufferParameteriv) return 0;
    GLint prev = 0;
    if (gl.pGetIntegerv) {
        gl.pGetIntegerv(kGlCopyReadBuffer, &prev);
    }
    GLint sz = 0;
    gl.pBindBuffer(kGlCopyReadBuffer, bufId);
    gl.pGetBufferParameteriv(kGlCopyReadBuffer, kGlBufferSize, &sz);
    gl.pBindBuffer(kGlCopyReadBuffer, static_cast<GLuint>(prev));
    return sz > 0 ? static_cast<uint32_t>(sz) : 0u;
}

void queryGlTexInfo(const GlDispatch& gl, GLuint texId, uint32_t& outW, uint32_t& outH, GLenum& outFmt) {
    outW = 0;
    outH = 0;
    outFmt = 0;
    if (!texId || !gl.pBindTexture || !gl.pGetTexLevelParameteriv) return;
    GLint prev = 0;
    if (gl.pGetIntegerv) {
        gl.pGetIntegerv(0x8069 /* GL_TEXTURE_BINDING_2D */, &prev);
    }
    GLint w = 0, h = 0, fmt = 0;
    gl.pBindTexture(kGlTexture2D, texId);
    gl.pGetTexLevelParameteriv(kGlTexture2D, 0, kGlTextureWidth, &w);
    gl.pGetTexLevelParameteriv(kGlTexture2D, 0, kGlTextureHeight, &h);
    gl.pGetTexLevelParameteriv(kGlTexture2D, 0, kGlTextureInternalFormat, &fmt);
    gl.pBindTexture(kGlTexture2D, static_cast<GLuint>(prev));
    if (w > 0 && h > 0) {
        outW = static_cast<uint32_t>(w);
        outH = static_cast<uint32_t>(h);
        outFmt = static_cast<GLenum>(fmt);
    }
}

} // namespace

bool RtReflectionEngine::initTraceDescriptorPipeline(VkNgxContext& ctx, std::string& outError) {
    VkSamplerCreateInfo sci{};
    sci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sci.magFilter = VK_FILTER_NEAREST;
    sci.minFilter = VK_FILTER_NEAREST;
    sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (vkCreateSampler(ctx.device, &sci, nullptr, &linearSampler_) != VK_SUCCESS) {
        outError = "Failed to create RT reflection sampler";
        return false;
    }

    // Bindings:
    //  0: accelerationStructureEXT uTlas
    //  1..5: combined image samplers (depth, normal, material, albedo, blockAtlas)
    //  6..7: storage images (outHitDir, outHitData)
    //  8..9: storage buffers (ControlSSBO, QuadAttrSSBO)
    std::array<VkDescriptorSetLayoutBinding, 10> bindings{};
    bindings[0].binding = 0;
    bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
    bindings[0].descriptorCount = 1;
    bindings[0].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

    for (uint32_t i = 1; i <= 5; ++i) {
        bindings[i].binding = i;
        bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    for (uint32_t i = 6; i <= 7; ++i) {
        bindings[i].binding = i;
        bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    for (uint32_t i = 8; i <= 9; ++i) {
        bindings[i].binding = i;
        bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }

    VkDescriptorSetLayoutCreateInfo dslci{};
    dslci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    dslci.bindingCount = static_cast<uint32_t>(bindings.size());
    dslci.pBindings = bindings.data();
    if (vkCreateDescriptorSetLayout(ctx.device, &dslci, nullptr, &rtSetLayout_) != VK_SUCCESS) {
        outError = "Failed to create RT reflection descriptor set layout";
        return false;
    }

    VkPushConstantRange pcr{};
    pcr.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    pcr.offset = 0;
    pcr.size = sizeof(RtTracePush);

    VkPipelineLayoutCreateInfo plci{};
    plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    plci.setLayoutCount = 1;
    plci.pSetLayouts = &rtSetLayout_;
    plci.pushConstantRangeCount = 1;
    plci.pPushConstantRanges = &pcr;
    if (vkCreatePipelineLayout(ctx.device, &plci, nullptr, &rtPipeLayout_) != VK_SUCCESS) {
        outError = "Failed to create RT reflection pipeline layout";
        return false;
    }

    VkShaderModuleCreateInfo smci{};
    smci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    smci.codeSize = sizeof(kRtReflectionsSpv);
    smci.pCode = kRtReflectionsSpv;
    VkShaderModule mod = VK_NULL_HANDLE;
    if (vkCreateShaderModule(ctx.device, &smci, nullptr, &mod) != VK_SUCCESS) {
        outError = "Failed to create rt_reflections shader module";
        return false;
    }

    VkComputePipelineCreateInfo cpci{};
    cpci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    cpci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cpci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cpci.stage.module = mod;
    cpci.stage.pName = "main";
    cpci.layout = rtPipeLayout_;
    const VkResult pipeRes = vkCreateComputePipelines(ctx.device, VK_NULL_HANDLE, 1, &cpci, nullptr, &rtPipeline_);
    vkDestroyShaderModule(ctx.device, mod, nullptr);
    if (pipeRes != VK_SUCCESS) {
        outError = "Failed to create rt_reflections compute pipeline";
        return false;
    }

    std::array<VkDescriptorPoolSize, 4> poolSizes{};
    poolSizes[0] = {VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, kMaxDescSets};
    poolSizes[1] = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kMaxDescSets * 5u};
    poolSizes[2] = {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, kMaxDescSets * 2u};
    poolSizes[3] = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kMaxDescSets * 2u};

    VkDescriptorPoolCreateInfo dpci{};
    dpci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dpci.maxSets = kMaxDescSets;
    dpci.poolSizeCount = static_cast<uint32_t>(poolSizes.size());
    dpci.pPoolSizes = poolSizes.data();
    if (vkCreateDescriptorPool(ctx.device, &dpci, nullptr, &rtDescPool_) != VK_SUCCESS) {
        outError = "Failed to create RT reflection descriptor pool";
        return false;
    }

    std::vector<VkDescriptorSetLayout> setLayouts(kMaxDescSets, rtSetLayout_);
    VkDescriptorSetAllocateInfo dsai{};
    dsai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    dsai.descriptorPool = rtDescPool_;
    dsai.descriptorSetCount = kMaxDescSets;
    dsai.pSetLayouts = setLayouts.data();
    if (vkAllocateDescriptorSets(ctx.device, &dsai, rtDescSets_.data()) != VK_SUCCESS) {
        outError = "Failed to allocate RT reflection descriptor sets";
        return false;
    }

    return true;
}

bool RtReflectionEngine::ensureInit(VkNgxContext& ctx, std::string& outError) {
    if (initialized_) return true;
    if (!ctx.vkReady || !ctx.rtRayQuerySupported) {
        outError = "Vulkan VK_KHR_ray_query / acceleration_structure not supported";
        return false;
    }

    if (!quadToTriPass_.initEx(ctx.device, kQuadToTriSpv, sizeof(kQuadToTriSpv),
                                0u, 0u, 5u, sizeof(QuadToTriPush))) {
        outError = "Failed to initialize quad_to_tri compute pass";
        return false;
    }
    if (!initTraceDescriptorPipeline(ctx, outError)) {
        destroy(ctx);
        return false;
    }

    initialized_ = true;
    return true;
}

void RtReflectionEngine::destroyBlas(VkNgxContext& ctx, BlasSlot& slot) {
    if (slot.handle != VK_NULL_HANDLE && ctx.device != VK_NULL_HANDLE && ctx.pfnDestroyAccelerationStructureKHR) {
        ctx.pfnDestroyAccelerationStructureKHR(ctx.device, slot.handle, nullptr);
        slot.handle = VK_NULL_HANDLE;
    }
    ctx.destroySharedBuffer(slot.storage);
    ctx.destroySharedBuffer(slot.verts);
    ctx.destroySharedBuffer(slot.idxOpaque);
    ctx.destroySharedBuffer(slot.idxAlpha);
    slot.deviceAddr = 0;
    slot.capacityQuads = 0;
    slot.builtQuads = 0;
}

bool RtReflectionEngine::ensureReadbackRing(VkNgxContext& ctx) {
    if (ringGlBufs_[0] != 0 && ringMapped_[0] != nullptr) return true;
    if (!ctx.gl.hasPersistentMap) return false;

    GLint prevWrite = 0;
    if (ctx.gl.pGetIntegerv) {
        ctx.gl.pGetIntegerv(kGlCopyWriteBuffer, &prevWrite);
    }
    ctx.gl.pGenBuffers(2, ringGlBufs_.data());
    const uint32_t storageFlags = kGlMapReadBit | kGlMapPersistentBit | kGlMapCoherentBit;
    bool ok = true;
    for (int i = 0; i < 2; ++i) {
        if (ringGlBufs_[i] == 0) {
            ok = false;
            break;
        }
        ctx.gl.pBindBuffer(kGlCopyWriteBuffer, ringGlBufs_[i]);
        ctx.gl.pBufferStorage(kGlCopyWriteBuffer, static_cast<GLsizeiptr>(kCtrlBufferBytes), nullptr, storageFlags);
        ringMapped_[i] = ctx.gl.pMapBufferRange(kGlCopyWriteBuffer, 0, static_cast<GLsizeiptr>(kCtrlBufferBytes), storageFlags);
        if (!ringMapped_[i]) {
            ok = false;
            break;
        }
    }
    ctx.gl.pBindBuffer(kGlCopyWriteBuffer, static_cast<GLuint>(prevWrite));
    if (!ok) {
        destroyReadbackRing(ctx);
        return false;
    }
    return true;
}

void RtReflectionEngine::destroyReadbackRing(VkNgxContext& ctx) {
    for (int i = 0; i < 2; ++i) {
        if (ringSync_[i] && ctx.gl.pDeleteSync) {
            ctx.gl.pDeleteSync(ringSync_[i]);
            ringSync_[i] = nullptr;
        }
        if (ringMapped_[i] && ctx.gl.pBindBuffer && ctx.gl.pUnmapBuffer && ringGlBufs_[i]) {
            GLint prevWrite = 0;
            if (ctx.gl.pGetIntegerv) ctx.gl.pGetIntegerv(kGlCopyWriteBuffer, &prevWrite);
            ctx.gl.pBindBuffer(kGlCopyWriteBuffer, ringGlBufs_[i]);
            ctx.gl.pUnmapBuffer(kGlCopyWriteBuffer);
            ctx.gl.pBindBuffer(kGlCopyWriteBuffer, static_cast<GLuint>(prevWrite));
            ringMapped_[i] = nullptr;
        }
        if (ringGlBufs_[i] && ctx.gl.pDeleteBuffers) {
            ctx.gl.pDeleteBuffers(1, &ringGlBufs_[i]);
            ringGlBufs_[i] = 0;
        }
    }
    hasReadbackOnce_ = false;
    latestCtrl_ = {};
    cachedCtrlGlId_ = 0;
    cachedGeomGlId_ = 0;
    cachedAttrGlId_ = 0;
    staticBlasBuilt_ = false;
    lastDiagState_ = -1;
}

RtReflectionEngine::ControlSnapshot RtReflectionEngine::pollControlSnapshot(
    VkNgxContext& ctx, uint32_t controlSsboGlId, uint32_t copyBytes) {
    if (!ensureReadbackRing(ctx)) {
        return latestCtrl_;
    }

    auto readSlot = [&](uint32_t idx) {
        const auto* p = static_cast<const uint8_t*>(ringMapped_[idx]);
        if (!p) return;
        ControlSnapshot snap{};
        snap.builtTerrainCount = readU32LE(p, 24);
        snap.builtDynamicCount = readU32LE(p, 28);
        snap.builtHashLo = readU32LE(p, 32);
        snap.builtHashHi = readU32LE(p, 36);
        snap.anchorX = readI32LE(p, 48);
        snap.anchorY = readI32LE(p, 52);
        snap.anchorZ = readI32LE(p, 56);
        snap.activeBank = readI32LE(p, 60);
        snap.terrainBankStride = readU32LE(p, 608);
        snap.dynamicQuadBase = readU32LE(p, 612);
        snap.rtFlags = readU32LE(p, 616);
        snap.rtMagic = readU32LE(p, 620);
        snap.valid = (snap.rtMagic == kRtMagic) && (snap.terrainBankStride > 0u);
        latestCtrl_ = snap;
        hasReadbackOnce_ = true;
    };

    const uint32_t prev = (ringIndex_ + 1u) & 1u;
    const uint32_t cur = ringIndex_ & 1u;
    const VkDeviceSize nBytes = std::min<VkDeviceSize>(kCtrlBufferBytes, copyBytes);

    if (!hasReadbackOnce_ && ringSync_[0] == nullptr && ringSync_[1] == nullptr) {
        // First frame bootstrap: copy 1KB header once so frame 0 gets HW RT without a warmup frame
        GLint prevRead = 0, prevWrite = 0;
        if (ctx.gl.pGetIntegerv) {
            ctx.gl.pGetIntegerv(kGlCopyReadBuffer, &prevRead);
            ctx.gl.pGetIntegerv(kGlCopyWriteBuffer, &prevWrite);
        }
        ctx.gl.pBindBuffer(kGlCopyReadBuffer, controlSsboGlId);
        ctx.gl.pBindBuffer(kGlCopyWriteBuffer, ringGlBufs_[cur]);
        ctx.gl.pCopyBufferSubData(kGlCopyReadBuffer, kGlCopyWriteBuffer, 0, 0, static_cast<GLsizeiptr>(nBytes));
        ctx.gl.pMemoryBarrier(kGlClientMappedBufferBarrierBit);
        void* syncObj = ctx.gl.pFenceSync(kGlSyncGpuCommandsComplete, 0);
        ctx.gl.pBindBuffer(kGlCopyReadBuffer, static_cast<GLuint>(prevRead));
        ctx.gl.pBindBuffer(kGlCopyWriteBuffer, static_cast<GLuint>(prevWrite));
        if (syncObj) {
            const GLenum waitRes = ctx.gl.pClientWaitSync(syncObj, kGlSyncFlushCommandsBit, 200000000ull);
            ctx.gl.pDeleteSync(syncObj);
            if (waitRes == kGlAlreadySignaled || waitRes == kGlConditionSatisfied) {
                readSlot(cur);
            }
        }
    } else {
        // Consume older slot first, then newer prev slot (1-frame async latency, never overwriting newer with older)
        for (uint32_t idx : {cur, prev}) {
            if (ringSync_[idx] == nullptr) continue;
            const uint64_t timeoutNs = hasReadbackOnce_ ? 0ull : 100000000ull;
            const GLbitfield flags = hasReadbackOnce_ ? 0u : kGlSyncFlushCommandsBit;
            const GLenum waitRes = ctx.gl.pClientWaitSync(ringSync_[idx], flags, timeoutNs);
            if (waitRes == kGlAlreadySignaled || waitRes == kGlConditionSatisfied) {
                readSlot(idx);
                ctx.gl.pDeleteSync(ringSync_[idx]);
                ringSync_[idx] = nullptr;
            }
        }
    }

    if (ringSync_[cur] == nullptr) {
        GLint prevRead = 0, prevWrite = 0;
        if (ctx.gl.pGetIntegerv) {
            ctx.gl.pGetIntegerv(kGlCopyReadBuffer, &prevRead);
            ctx.gl.pGetIntegerv(kGlCopyWriteBuffer, &prevWrite);
        }
        ctx.gl.pBindBuffer(kGlCopyReadBuffer, controlSsboGlId);
        ctx.gl.pBindBuffer(kGlCopyWriteBuffer, ringGlBufs_[cur]);
        ctx.gl.pCopyBufferSubData(kGlCopyReadBuffer, kGlCopyWriteBuffer, 0, 0, static_cast<GLsizeiptr>(nBytes));
        ctx.gl.pMemoryBarrier(kGlClientMappedBufferBarrierBit);
        ringSync_[cur] = ctx.gl.pFenceSync(kGlSyncGpuCommandsComplete, 0);
        ctx.gl.pBindBuffer(kGlCopyReadBuffer, static_cast<GLuint>(prevRead));
        ctx.gl.pBindBuffer(kGlCopyWriteBuffer, static_cast<GLuint>(prevWrite));
    }

    ++ringIndex_;
    return latestCtrl_;
}

void RtReflectionEngine::destroyGl(VkNgxContext& ctx) {
    destroyReadbackRing(ctx);
    ctx.destroySharedBuffer(ctrlShared_);
    ctx.destroySharedBuffer(geomShared_);
    ctx.destroySharedBuffer(attrShared_);
    ctx.destroySharedTexture(texDepth_);
    ctx.destroySharedTexture(texNormal_);
    ctx.destroySharedTexture(texMaterial_);
    ctx.destroySharedTexture(texAlbedo_);
    ctx.destroySharedTexture(texBlockAtlas_);
    ctx.destroySharedTexture(texOutHitDir_);
    ctx.destroySharedTexture(texOutHitData_);
    cachedCtrlGlId_ = 0;
    cachedGeomGlId_ = 0;
    cachedAttrGlId_ = 0;
    staticBlasBuilt_ = false;
}

void RtReflectionEngine::destroyVk(VkNgxContext& ctx) {
    if (ctx.device != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(ctx.device);
        ctx.destroySharedBuffer(probeBuf_);
        destroyBlas(ctx, staticBlas_);
        destroyBlas(ctx, dynamicBlas_);
        if (tlasHandle_ != VK_NULL_HANDLE && ctx.pfnDestroyAccelerationStructureKHR) {
            ctx.pfnDestroyAccelerationStructureKHR(ctx.device, tlasHandle_, nullptr);
            tlasHandle_ = VK_NULL_HANDLE;
        }
        ctx.destroySharedBuffer(tlasStorage_);
        ctx.destroySharedBuffer(tlasInstances_);
        ctx.destroySharedBuffer(scratchBuf_);

        quadToTriPass_.destroy(ctx.device);
        if (rtDescPool_ != VK_NULL_HANDLE) {
            vkDestroyDescriptorPool(ctx.device, rtDescPool_, nullptr);
            rtDescPool_ = VK_NULL_HANDLE;
        }
        if (rtPipeline_ != VK_NULL_HANDLE) {
            vkDestroyPipeline(ctx.device, rtPipeline_, nullptr);
            rtPipeline_ = VK_NULL_HANDLE;
        }
        if (rtPipeLayout_ != VK_NULL_HANDLE) {
            vkDestroyPipelineLayout(ctx.device, rtPipeLayout_, nullptr);
            rtPipeLayout_ = VK_NULL_HANDLE;
        }
        if (rtSetLayout_ != VK_NULL_HANDLE) {
            vkDestroyDescriptorSetLayout(ctx.device, rtSetLayout_, nullptr);
            rtSetLayout_ = VK_NULL_HANDLE;
        }
        if (linearSampler_ != VK_NULL_HANDLE) {
            vkDestroySampler(ctx.device, linearSampler_, nullptr);
            linearSampler_ = VK_NULL_HANDLE;
        }
    }
    rtDescSets_.fill(VK_NULL_HANDLE);
    nextDescSet_ = 0;
    staticBlasBuilt_ = false;
    cachedStaticCount_ = 0;
    cachedStaticHashLo_ = 0;
    cachedStaticHashHi_ = 0;
    cachedBank_ = -1;
    cachedAnchorX_ = 0;
    cachedAnchorY_ = 0;
    cachedAnchorZ_ = 0;
    cachedBankStride_ = 0;
    initialized_ = false;
}

void RtReflectionEngine::destroy(VkNgxContext& ctx) {
    destroyGl(ctx);
    destroyVk(ctx);
}

bool RtReflectionEngine::ensureScratch(VkNgxContext& ctx, VkDeviceSize requiredBytes) {
    const VkDeviceSize align = std::max<VkDeviceSize>(128u, ctx.minAsScratchAlign);
    const VkDeviceSize totalNeeded = requiredBytes + align;
    if (scratchBuf_.valid() && scratchBuf_.size >= totalNeeded) {
        return true;
    }
    const VkDeviceSize allocBytes = std::max<VkDeviceSize>(totalNeeded, 4u * 1024u * 1024u + align);
    return ctx.createSharedBuffer(
        scratchBuf_,
        allocBytes,
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
        false);
}

VkDeviceAddress RtReflectionEngine::alignedScratchAddr(const VkNgxContext& ctx) const {
    const VkDeviceAddress align = std::max<VkDeviceAddress>(128u, ctx.minAsScratchAlign);
    return (scratchBuf_.deviceAddress + align - 1ull) & ~(align - 1ull);
}

bool RtReflectionEngine::buildBlas(VkNgxContext& ctx,
                                  VkCommandBuffer cmd,
                                  BlasSlot& slot,
                                  const SharedBuffer& geomBuf,
                                  const SharedBuffer& attrBuf,
                                  uint32_t quadBase,
                                  uint32_t quadCount,
                                  std::string& outError) {
    if (quadCount == 0u) return false;

    const uint32_t neededCap = std::max(quadCount, slot.capacityQuads);
    if (!slot.verts.valid() || slot.capacityQuads < quadCount) {
        const uint32_t cap = nextPow2AtLeast(neededCap, 1024u);
        if (slot.handle != VK_NULL_HANDLE && ctx.pfnDestroyAccelerationStructureKHR) {
            ctx.pfnDestroyAccelerationStructureKHR(ctx.device, slot.handle, nullptr);
            slot.handle = VK_NULL_HANDLE;
            slot.deviceAddr = 0;
        }
        ctx.destroySharedBuffer(slot.verts);
        ctx.destroySharedBuffer(slot.idxOpaque);
        ctx.destroySharedBuffer(slot.idxAlpha);

        const VkBufferUsageFlags vUsage =
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
            VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
            VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
        const VkDeviceSize vertBytes = (static_cast<VkDeviceSize>(cap) * 4u + 1u) * 16u;
        const VkDeviceSize idxBytes = static_cast<VkDeviceSize>(cap) * 6u * 4u;
        if (!ctx.createSharedBuffer(slot.verts, vertBytes, vUsage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, false) ||
            !ctx.createSharedBuffer(slot.idxOpaque, idxBytes, vUsage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, false) ||
            !ctx.createSharedBuffer(slot.idxAlpha, idxBytes, vUsage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, false)) {
            outError = "Failed to allocate BLAS triangle buffers";
            return false;
        }
        slot.capacityQuads = cap;
    }

    const VkBuffer q2tBufs[5] = {
        geomBuf.buffer,
        attrBuf.buffer,
        slot.verts.buffer,
        slot.idxOpaque.buffer,
        slot.idxAlpha.buffer,
    };
    QuadToTriPush qpc{quadBase, quadCount, slot.capacityQuads, quadCount};
    quadToTriPass_.dispatchGroupsEx(cmd, ctx.device, nullptr, 0u, nullptr, 0u, q2tBufs, 5u,
                                    (quadCount + 127u) / 128u, 1u, 1u, &qpc, sizeof(qpc));

    VkMemoryBarrier compBarrier{};
    compBarrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    compBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    compBarrier.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                         0, 1, &compBarrier, 0, nullptr, 0, nullptr);

    const uint32_t triCount = quadCount * 2u;
    const uint32_t maxVertIndex = slot.capacityQuads * 4u; // includes NaN sentinel at 4 * capacityQuads

    std::array<VkAccelerationStructureGeometryKHR, 2> geoms{};
    geoms[0].sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    geoms[0].geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
    geoms[0].flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
    geoms[0].geometry.triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
    geoms[0].geometry.triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
    geoms[0].geometry.triangles.vertexData.deviceAddress = slot.verts.deviceAddress;
    geoms[0].geometry.triangles.vertexStride = 16;
    geoms[0].geometry.triangles.maxVertex = maxVertIndex;
    geoms[0].geometry.triangles.indexType = VK_INDEX_TYPE_UINT32;
    geoms[0].geometry.triangles.indexData.deviceAddress = slot.idxOpaque.deviceAddress;

    geoms[1].sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    geoms[1].geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
    geoms[1].flags = 0; // Candidate shader filters QFLAG_ALPHA_TEST & QFLAG_OCEAN
    geoms[1].geometry.triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
    geoms[1].geometry.triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
    geoms[1].geometry.triangles.vertexData.deviceAddress = slot.verts.deviceAddress;
    geoms[1].geometry.triangles.vertexStride = 16;
    geoms[1].geometry.triangles.maxVertex = maxVertIndex;
    geoms[1].geometry.triangles.indexType = VK_INDEX_TYPE_UINT32;
    geoms[1].geometry.triangles.indexData.deviceAddress = slot.idxAlpha.deviceAddress;

    VkAccelerationStructureBuildGeometryInfoKHR bgi{};
    bgi.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    bgi.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    bgi.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    bgi.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    bgi.geometryCount = static_cast<uint32_t>(geoms.size());
    bgi.pGeometries = geoms.data();

    const uint32_t maxPrims[2] = {triCount, triCount};
    VkAccelerationStructureBuildSizesInfoKHR sizeInfo{};
    sizeInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
    ctx.pfnGetAccelerationStructureBuildSizesKHR(
        ctx.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &bgi, maxPrims, &sizeInfo);

    if (!slot.storage.valid() || slot.storage.size < sizeInfo.accelerationStructureSize) {
        if (slot.handle != VK_NULL_HANDLE) {
            ctx.pfnDestroyAccelerationStructureKHR(ctx.device, slot.handle, nullptr);
            slot.handle = VK_NULL_HANDLE;
            slot.deviceAddr = 0;
        }
        const VkDeviceSize storageAlloc = std::max<VkDeviceSize>(sizeInfo.accelerationStructureSize, 1024u * 1024u);
        if (!ctx.createSharedBuffer(
                slot.storage,
                storageAlloc,
                VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                false)) {
            outError = "Failed to allocate BLAS storage buffer";
            return false;
        }
    }

    if (slot.handle != VK_NULL_HANDLE) {
        ctx.pfnDestroyAccelerationStructureKHR(ctx.device, slot.handle, nullptr);
        slot.handle = VK_NULL_HANDLE;
        slot.deviceAddr = 0;
    }

    VkAccelerationStructureCreateInfoKHR asci{};
    asci.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
    asci.buffer = slot.storage.buffer;
    asci.offset = 0;
    asci.size = sizeInfo.accelerationStructureSize;
    asci.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    if (ctx.pfnCreateAccelerationStructureKHR(ctx.device, &asci, nullptr, &slot.handle) != VK_SUCCESS) {
        outError = "vkCreateAccelerationStructureKHR (BLAS) failed";
        return false;
    }

    VkAccelerationStructureDeviceAddressInfoKHR adai{};
    adai.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
    adai.accelerationStructure = slot.handle;
    slot.deviceAddr = ctx.pfnGetAccelerationStructureDeviceAddressKHR(ctx.device, &adai);

    if (!ensureScratch(ctx, sizeInfo.buildScratchSize)) {
        outError = "Failed to allocate BLAS scratch buffer";
        return false;
    }

    bgi.dstAccelerationStructure = slot.handle;
    bgi.scratchData.deviceAddress = alignedScratchAddr(ctx);

    std::array<VkAccelerationStructureBuildRangeInfoKHR, 2> ranges{};
    ranges[0].primitiveCount = triCount;
    ranges[1].primitiveCount = triCount;
    const VkAccelerationStructureBuildRangeInfoKHR* pRanges = ranges.data();
    ctx.pfnCmdBuildAccelerationStructuresKHR(cmd, 1, &bgi, &pRanges);

    VkMemoryBarrier asBarrier{};
    asBarrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    asBarrier.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
    asBarrier.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
    vkCmdPipelineBarrier(cmd,
                         VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                         VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 1, &asBarrier, 0, nullptr, 0, nullptr);

    slot.builtQuads = quadCount;
    return true;
}

bool RtReflectionEngine::buildTlas(VkNgxContext& ctx,
                                  VkCommandBuffer cmd,
                                  bool includeStatic,
                                  bool includeDynamic,
                                  std::string& outError) {
    if (!includeStatic && !includeDynamic) return false;

    if (!tlasInstances_.valid()) {
        const VkBufferUsageFlags instUsage =
            VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
            VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
        if (!ctx.createSharedBuffer(
                tlasInstances_,
                sizeof(VkAccelerationStructureInstanceKHR) * 2u,
                instUsage,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                false)) {
            outError = "Failed to create TLAS instance buffer";
            return false;
        }
    }

    auto makeInstance = [](uint32_t customIdx, VkDeviceAddress blasAddr) {
        VkAccelerationStructureInstanceKHR inst{};
        inst.transform.matrix[0][0] = 1.0f;
        inst.transform.matrix[1][1] = 1.0f;
        inst.transform.matrix[2][2] = 1.0f;
        inst.instanceCustomIndex = customIdx;
        inst.mask = 0xFFu;
        inst.instanceShaderBindingTableRecordOffset = 0u;
        inst.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
        inst.accelerationStructureReference = blasAddr;
        return inst;
    };

    VkAccelerationStructureInstanceKHR instances[2]{};
    uint32_t instCount = 0u;
    if (includeStatic && staticBlas_.handle != VK_NULL_HANDLE && staticBlas_.deviceAddr != 0) {
        instances[instCount++] = makeInstance(0u, staticBlas_.deviceAddr);
    }
    if (includeDynamic && dynamicBlas_.handle != VK_NULL_HANDLE && dynamicBlas_.deviceAddr != 0) {
        instances[instCount++] = makeInstance(1u, dynamicBlas_.deviceAddr);
    }
    if (instCount == 0u) return false;

    std::memcpy(tlasInstances_.mappedPtr, instances, sizeof(VkAccelerationStructureInstanceKHR) * instCount);

    VkAccelerationStructureGeometryKHR tlasGeom{};
    tlasGeom.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    tlasGeom.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    tlasGeom.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
    tlasGeom.geometry.instances.arrayOfPointers = VK_FALSE;
    tlasGeom.geometry.instances.data.deviceAddress = tlasInstances_.deviceAddress;

    VkAccelerationStructureBuildGeometryInfoKHR bgi{};
    bgi.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    bgi.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    bgi.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    bgi.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    bgi.geometryCount = 1;
    bgi.pGeometries = &tlasGeom;

    VkAccelerationStructureBuildSizesInfoKHR sizeInfo{};
    sizeInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
    ctx.pfnGetAccelerationStructureBuildSizesKHR(
        ctx.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &bgi, &instCount, &sizeInfo);

    if (!tlasStorage_.valid() || tlasStorage_.size < sizeInfo.accelerationStructureSize) {
        if (tlasHandle_ != VK_NULL_HANDLE) {
            ctx.pfnDestroyAccelerationStructureKHR(ctx.device, tlasHandle_, nullptr);
            tlasHandle_ = VK_NULL_HANDLE;
        }
        if (!ctx.createSharedBuffer(
                tlasStorage_,
                std::max<VkDeviceSize>(sizeInfo.accelerationStructureSize, 262144u),
                VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                false)) {
            outError = "Failed to create TLAS storage buffer";
            return false;
        }
    }

    if (tlasHandle_ != VK_NULL_HANDLE) {
        ctx.pfnDestroyAccelerationStructureKHR(ctx.device, tlasHandle_, nullptr);
        tlasHandle_ = VK_NULL_HANDLE;
    }

    VkAccelerationStructureCreateInfoKHR asci{};
    asci.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
    asci.buffer = tlasStorage_.buffer;
    asci.offset = 0;
    asci.size = sizeInfo.accelerationStructureSize;
    asci.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    if (ctx.pfnCreateAccelerationStructureKHR(ctx.device, &asci, nullptr, &tlasHandle_) != VK_SUCCESS) {
        outError = "vkCreateAccelerationStructureKHR (TLAS) failed";
        return false;
    }

    if (!ensureScratch(ctx, sizeInfo.buildScratchSize)) {
        outError = "Failed to allocate TLAS scratch buffer";
        return false;
    }

    bgi.dstAccelerationStructure = tlasHandle_;
    bgi.scratchData.deviceAddress = alignedScratchAddr(ctx);

    VkAccelerationStructureBuildRangeInfoKHR range{};
    range.primitiveCount = instCount;
    const VkAccelerationStructureBuildRangeInfoKHR* pRange = &range;
    ctx.pfnCmdBuildAccelerationStructuresKHR(cmd, 1, &bgi, &pRange);

    VkMemoryBarrier tlasBarrier{};
    tlasBarrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    tlasBarrier.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
    tlasBarrier.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR;
    vkCmdPipelineBarrier(cmd,
                         VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 1, &tlasBarrier, 0, nullptr, 0, nullptr);
    return true;
}

bool RtReflectionEngine::dispatchTrace(VkNgxContext& ctx,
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
                                       uint32_t expectedHashHi) {
    ctx.cmdBarrier(cmd, depthTex, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                   VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    ctx.cmdBarrier(cmd, normalTex, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                   VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    ctx.cmdBarrier(cmd, materialTex, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                   VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    ctx.cmdBarrier(cmd, albedoTex, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                   VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    ctx.cmdBarrier(cmd, blockAtlasTex, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                   VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);

    ctx.cmdBarrier(cmd, outHitDirTex, VK_IMAGE_LAYOUT_GENERAL,
                   VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                   VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    ctx.cmdBarrier(cmd, outHitDataTex, VK_IMAGE_LAYOUT_GENERAL,
                   VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                   VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);

    VkDescriptorSet set = rtDescSets_[nextDescSet_];
    nextDescSet_ = (nextDescSet_ + 1u) % kMaxDescSets;

    VkAccelerationStructureKHR tlasToBind = tlasHandle_;
    VkWriteDescriptorSetAccelerationStructureKHR asWrite{};
    asWrite.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
    asWrite.accelerationStructureCount = (hwRtActive && tlasToBind != VK_NULL_HANDLE) ? 1u : 0u;
    asWrite.pAccelerationStructures = &tlasToBind;

    const SharedTexture* samplers[5] = {&depthTex, &normalTex, &materialTex, &albedoTex, &blockAtlasTex};
    VkDescriptorImageInfo imgInfos[7]{};
    for (uint32_t i = 0; i < 5u; ++i) {
        imgInfos[i].sampler = linearSampler_;
        imgInfos[i].imageView = samplers[i]->view;
        imgInfos[i].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }
    imgInfos[5].imageView = outHitDirTex.view;
    imgInfos[5].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    imgInfos[6].imageView = outHitDataTex.view;
    imgInfos[6].imageLayout = VK_IMAGE_LAYOUT_GENERAL;

    VkDescriptorBufferInfo bufInfos[2]{};
    bufInfos[0].buffer = ctrlBuf.buffer;
    bufInfos[0].offset = 0;
    bufInfos[0].range = VK_WHOLE_SIZE;
    bufInfos[1].buffer = attrBuf.buffer;
    bufInfos[1].offset = 0;
    bufInfos[1].range = VK_WHOLE_SIZE;

    std::vector<VkWriteDescriptorSet> writes;
    writes.reserve(10);
    if (asWrite.accelerationStructureCount > 0u) {
        VkWriteDescriptorSet w{};
        w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w.pNext = &asWrite;
        w.dstSet = set;
        w.dstBinding = 0;
        w.descriptorCount = 1;
        w.descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
        writes.push_back(w);
    }
    for (uint32_t i = 0; i < 5u; ++i) {
        VkWriteDescriptorSet w{};
        w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w.dstSet = set;
        w.dstBinding = 1u + i;
        w.descriptorCount = 1;
        w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        w.pImageInfo = &imgInfos[i];
        writes.push_back(w);
    }
    for (uint32_t i = 0; i < 2u; ++i) {
        VkWriteDescriptorSet w{};
        w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w.dstSet = set;
        w.dstBinding = 6u + i;
        w.descriptorCount = 1;
        w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        w.pImageInfo = &imgInfos[5u + i];
        writes.push_back(w);
    }
    for (uint32_t i = 0; i < 2u; ++i) {
        VkWriteDescriptorSet w{};
        w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w.dstSet = set;
        w.dstBinding = 8u + i;
        w.descriptorCount = 1;
        w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        w.pBufferInfo = &bufInfos[i];
        writes.push_back(w);
    }
    vkUpdateDescriptorSets(ctx.device, static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);

    RtTracePush pc{};
    pc.width = width;
    pc.height = height;
    pc.hwRtActive = (hwRtActive && tlasHandle_ != VK_NULL_HANDLE) ? 1u : 0u;
    pc.frameIndex = frameIndex;
    pc.roughnessCutoff = roughnessCutoff;
    pc.maxDistance = maxDistance;
    pc.expectedHashLo = expectedHashLo;
    pc.expectedHashHi = expectedHashHi;

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, rtPipeline_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, rtPipeLayout_, 0, 1, &set, 0, nullptr);
    vkCmdPushConstants(cmd, rtPipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
    vkCmdDispatch(cmd, (width + 7u) / 8u, (height + 7u) / 8u, 1u);

    return true;
}

bool RtReflectionEngine::trace(VkNgxContext& ctx,
                               const LinRtxRtReflectionConfig& cfg,
                               int32_t& outStaticQuads,
                               int32_t& outDynamicQuads,
                               std::string& outError) {
    outStaticQuads = static_cast<int32_t>(cachedStaticCount_);
    outDynamicQuads = 0;

    if (!ctx.gl.hasBufferMemInterop || !ctx.gl.hasCopyImage) {
        outError = "GL_EXT_memory_object_fd buffer/image interop unavailable";
        return false;
    }
    if (!ctx.vkReady || !ctx.rtRayQuerySupported) {
        outError = "Vulkan VK_KHR_ray_query / acceleration_structure not supported";
        return false;
    }

    if (cfg.width == 0 || cfg.height == 0 || !cfg.controlSsboGlId || !cfg.quadGeomSsboGlId ||
        !cfg.quadAttrSsboGlId || !cfg.blockAtlasTexGlId || !cfg.depthTexGlId || !cfg.normalTexGlId ||
        !cfg.materialTexGlId || !cfg.albedoTexGlId || !cfg.outHitDirTexGlId || !cfg.outHitDataTexGlId) {
        outError = "Missing GL texture or SSBO ID in LinRtxRtReflectionConfig";
        return false;
    }

    uint32_t ctrlBytes = cfg.controlSsboBytes ? cfg.controlSsboBytes : queryGlBufferBytes(ctx.gl, cfg.controlSsboGlId);
    uint32_t geomBytes = cfg.quadGeomSsboBytes ? cfg.quadGeomSsboBytes : queryGlBufferBytes(ctx.gl, cfg.quadGeomSsboGlId);
    uint32_t attrBytes = cfg.quadAttrSsboBytes ? cfg.quadAttrSsboBytes : queryGlBufferBytes(ctx.gl, cfg.quadAttrSsboGlId);
    if (ctrlBytes < 864u || geomBytes < kQuadGeomStride || attrBytes < kQuadAttrStride) {
        outError = "CineX SSBO buffer size too small";
        return false;
    }
    ctrlBytes = std::min<uint32_t>(ctrlBytes, static_cast<uint32_t>(kCtrlBufferBytes));

    uint32_t atlasW = 0, atlasH = 0;
    GLenum atlasGlFmt = cfg.blockAtlasFormatGl;
    queryGlTexInfo(ctx.gl, cfg.blockAtlasTexGlId, atlasW, atlasH, atlasGlFmt);
    if (atlasW == 0 || atlasH == 0) {
        outError = "Failed to query blockAtlas texture dimensions";
        return false;
    }

    ctx.waitGpuIdleFence();

    // Ensure CineX compute writes have flushed to GL memory before async readback / interop copy
    if (ctx.gl.pMemoryBarrier) {
        ctx.gl.pMemoryBarrier(kGlShaderStorageBarrierBit | kGlBufferUpdateBarrierBit);
    }

    if (cfg.controlSsboGlId != cachedCtrlGlId_) {
        for (int i = 0; i < 2; ++i) {
            if (ringSync_[i] && ctx.gl.pDeleteSync) {
                ctx.gl.pDeleteSync(ringSync_[i]);
                ringSync_[i] = nullptr;
            }
        }
        hasReadbackOnce_ = false;
        latestCtrl_ = {};
        cachedCtrlGlId_ = cfg.controlSsboGlId;
        lastDiagState_ = -1;
    }

    const ControlSnapshot snap = pollControlSnapshot(ctx, cfg.controlSsboGlId, ctrlBytes);

    constexpr VkBufferUsageFlags kSharedSsboUsage =
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;

    bool allocOk = true;
    if (!ctrlShared_.valid() || ctrlShared_.size < kCtrlBufferBytes) {
        allocOk &= ctx.createSharedBuffer(ctrlShared_, kCtrlBufferBytes, kSharedSsboUsage,
                                          VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, true);
    }
    bool geomReallocated = false;
    if (allocOk && (!geomShared_.valid() || geomShared_.size < geomBytes)) {
        allocOk &= ctx.createSharedBuffer(geomShared_, geomBytes, kSharedSsboUsage,
                                          VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, true);
        geomReallocated = true;
    }
    bool attrReallocated = false;
    if (allocOk && (!attrShared_.valid() || attrShared_.size < attrBytes)) {
        allocOk &= ctx.createSharedBuffer(attrShared_, attrBytes, kSharedSsboUsage,
                                          VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, true);
        attrReallocated = true;
    }

    VkFormat depthVk = VK_FORMAT_R32_SFLOAT, normVk = VK_FORMAT_R16G16B16A16_SFLOAT;
    VkFormat matVk = VK_FORMAT_R16G16B16A16_SFLOAT, albVk = VK_FORMAT_R16G16B16A16_SFLOAT;
    VkFormat atlasVk = VK_FORMAT_R8G8B8A8_UNORM, hitDirVk = VK_FORMAT_R32G32B32A32_SFLOAT, hitDataVk = VK_FORMAT_R32G32B32A32_SFLOAT;
    GLenum depthGl = 0x822E, normGl = 0x881A, matGl = 0x881A, albGl = 0x881A, atlasGl = 0x8058, hitDirGl = 0x8814, hitDataGl = 0x8814;

    mapRtGlFormat(cfg.depthFormatGl, VK_FORMAT_R32_SFLOAT, 0x822E, depthVk, depthGl);
    mapRtGlFormat(cfg.normalFormatGl, VK_FORMAT_R16G16B16A16_SFLOAT, 0x881A, normVk, normGl);
    mapRtGlFormat(cfg.materialFormatGl, VK_FORMAT_R16G16B16A16_SFLOAT, 0x881A, matVk, matGl);
    mapRtGlFormat(cfg.albedoFormatGl, VK_FORMAT_R16G16B16A16_SFLOAT, 0x881A, albVk, albGl);
    mapRtGlFormat(atlasGlFmt, VK_FORMAT_R8G8B8A8_UNORM, 0x8058, atlasVk, atlasGl);
    mapRtGlFormat(cfg.outHitDirFormatGl, VK_FORMAT_R32G32B32A32_SFLOAT, 0x8814, hitDirVk, hitDirGl);
    mapRtGlFormat(cfg.outHitDataFormatGl, VK_FORMAT_R32G32B32A32_SFLOAT, 0x8814, hitDataVk, hitDataGl);

    allocOk &=
        ensureTexDims(ctx, texDepth_, cfg.width, cfg.height, depthVk, kRtSrvUsage, depthGl, true) &&
        ensureTexDims(ctx, texNormal_, cfg.width, cfg.height, normVk, kRtSrvUsage, normGl, true) &&
        ensureTexDims(ctx, texMaterial_, cfg.width, cfg.height, matVk, kRtSrvUsage, matGl, true) &&
        ensureTexDims(ctx, texAlbedo_, cfg.width, cfg.height, albVk, kRtSrvUsage, albGl, true) &&
        ensureTexDims(ctx, texBlockAtlas_, atlasW, atlasH, atlasVk, kRtSrvUsage, atlasGl, true) &&
        ensureTexDims(ctx, texOutHitDir_, cfg.width, cfg.height, hitDirVk, kRtStorageUsage, hitDirGl, true) &&
        ensureTexDims(ctx, texOutHitData_, cfg.width, cfg.height, hitDataVk, kRtStorageUsage, hitDataGl, true);

    if (!allocOk) {
        outError = "Failed to allocate Vulkan/GL interop resources for RT reflections";
        return false;
    }

    // Clamp counts against actual SSBO byte capacity
    const uint32_t maxGeomQuads = static_cast<uint32_t>(geomBytes / kQuadGeomStride);
    const uint32_t maxAttrQuads = static_cast<uint32_t>(attrBytes / kQuadAttrStride);
    const uint32_t totalSsboQuads = std::min(maxGeomQuads, maxAttrQuads);

    uint32_t staticBase = 0u, staticCount = 0u;
    uint32_t dynBase = 0u, dynCount = 0u;
    bool staticDirty = false;
    bool canTraceHw = snap.valid && ((cfg.flags & LINRTX_RT_FLAG_ENABLED) != 0u) && ((snap.rtFlags & 1u) != 0u);

    if (canTraceHw) {
        const uint32_t bank = static_cast<uint32_t>(std::max(0, snap.activeBank));
        const VkDeviceSize sBase64 = static_cast<VkDeviceSize>(bank) * snap.terrainBankStride;
        if (sBase64 < totalSsboQuads) {
            staticBase = static_cast<uint32_t>(sBase64);
            staticCount = std::min(snap.builtTerrainCount, totalSsboQuads - staticBase);
        }
        if (snap.dynamicQuadBase < totalSsboQuads) {
            dynBase = snap.dynamicQuadBase;
            dynCount = std::min(snap.builtDynamicCount, totalSsboQuads - dynBase);
        }

        staticDirty = !staticBlasBuilt_ ||
                      geomReallocated ||
                      attrReallocated ||
                      (cfg.quadGeomSsboGlId != cachedGeomGlId_) ||
                      (cfg.quadAttrSsboGlId != cachedAttrGlId_) ||
                      (staticCount != cachedStaticCount_) ||
                      (snap.builtHashLo != cachedStaticHashLo_) ||
                      (snap.builtHashHi != cachedStaticHashHi_) ||
                      (snap.activeBank != cachedBank_) ||
                      (snap.anchorX != cachedAnchorX_) ||
                      (snap.anchorY != cachedAnchorY_) ||
                      (snap.anchorZ != cachedAnchorZ_) ||
                      (snap.terrainBankStride != cachedBankStride_);
        if (staticDirty) {
            cachedGeomGlId_ = cfg.quadGeomSsboGlId;
            cachedAttrGlId_ = cfg.quadAttrSsboGlId;
        }
    }

    // Copy ControlSSBO + changed slices of QuadGeom / QuadAttr + input G-buffers
    ctx.copyGlToSharedBuffer(cfg.controlSsboGlId, ctrlShared_, 0, 0, ctrlBytes);
    if (canTraceHw && staticCount > 0u && staticDirty) {
        ctx.copyGlToSharedBuffer(cfg.quadGeomSsboGlId, geomShared_,
                                 static_cast<VkDeviceSize>(staticBase) * kQuadGeomStride,
                                 static_cast<VkDeviceSize>(staticBase) * kQuadGeomStride,
                                 static_cast<VkDeviceSize>(staticCount) * kQuadGeomStride);
        ctx.copyGlToSharedBuffer(cfg.quadAttrSsboGlId, attrShared_,
                                 static_cast<VkDeviceSize>(staticBase) * kQuadAttrStride,
                                 static_cast<VkDeviceSize>(staticBase) * kQuadAttrStride,
                                 static_cast<VkDeviceSize>(staticCount) * kQuadAttrStride);
    }
    if (canTraceHw && dynCount > 0u) {
        ctx.copyGlToSharedBuffer(cfg.quadGeomSsboGlId, geomShared_,
                                 static_cast<VkDeviceSize>(dynBase) * kQuadGeomStride,
                                 static_cast<VkDeviceSize>(dynBase) * kQuadGeomStride,
                                 static_cast<VkDeviceSize>(dynCount) * kQuadGeomStride);
        ctx.copyGlToSharedBuffer(cfg.quadAttrSsboGlId, attrShared_,
                                 static_cast<VkDeviceSize>(dynBase) * kQuadAttrStride,
                                 static_cast<VkDeviceSize>(dynBase) * kQuadAttrStride,
                                 static_cast<VkDeviceSize>(dynCount) * kQuadAttrStride);
    }

    ctx.copyGlToShared(cfg.depthTexGlId, texDepth_, cfg.width, cfg.height);
    ctx.copyGlToShared(cfg.normalTexGlId, texNormal_, cfg.width, cfg.height);
    ctx.copyGlToShared(cfg.materialTexGlId, texMaterial_, cfg.width, cfg.height);
    ctx.copyGlToShared(cfg.albedoTexGlId, texAlbedo_, cfg.width, cfg.height);
    ctx.copyGlToShared(cfg.blockAtlasTexGlId, texBlockAtlas_, atlasW, atlasH);

    SharedBuffer* glBufs[3] = {&ctrlShared_, &geomShared_, &attrShared_};
    SharedTexture* glTexs[5] = {&texDepth_, &texNormal_, &texMaterial_, &texAlbedo_, &texBlockAtlas_};
    const bool glSignaled = ctx.signalGlToVkSemaphoreEx(glBufs, 3u, glTexs, 5u);

    const int32_t preState =
        (snap.valid ? 1 : 0) | (canTraceHw ? 2 : 0) | ((staticCount > 0u) ? 4 : 0) | ((dynCount > 0u) ? 8 : 0);
    const bool logDiagThisFrame = (diagLogCount_ < 5u) || (preState != lastDiagState_);

    bool vkSignaledGl = false;
    bool hwBuiltOk = false;
    bool traceOk = ngxWorker().run([&]() -> bool {
        if (!ensureInit(ctx, outError)) return false;
        if (!ctx.beginCommands(glSignaled)) {
            outError = "beginCommands failed in RtReflectionEngine::trace";
            return false;
        }

        hwBuiltOk = false;
        if (canTraceHw && (staticCount > 0u || dynCount > 0u)) {
            bool staticOk = (staticCount == 0u);
            if (staticCount > 0u) {
                if (staticDirty) {
                    staticOk = buildBlas(ctx, ctx.cmdBuf, staticBlas_, geomShared_, attrShared_,
                                         staticBase, staticCount, outError);
                    if (staticOk) {
                        staticBlasBuilt_ = true;
                        cachedStaticCount_ = staticCount;
                        cachedStaticHashLo_ = snap.builtHashLo;
                        cachedStaticHashHi_ = snap.builtHashHi;
                        cachedBank_ = snap.activeBank;
                        cachedAnchorX_ = snap.anchorX;
                        cachedAnchorY_ = snap.anchorY;
                        cachedAnchorZ_ = snap.anchorZ;
                        cachedBankStride_ = snap.terrainBankStride;
                    }
                } else {
                    staticOk = (staticBlas_.handle != VK_NULL_HANDLE);
                }
            }

            bool dynOk = (dynCount == 0u);
            if (dynCount > 0u) {
                dynOk = buildBlas(ctx, ctx.cmdBuf, dynamicBlas_, geomShared_, attrShared_,
                                  dynBase, dynCount, outError);
            }

            if ((staticOk && staticCount > 0u) || (dynOk && dynCount > 0u)) {
                hwBuiltOk = buildTlas(ctx, ctx.cmdBuf,
                                      staticOk && (staticCount > 0u),
                                      dynOk && (dynCount > 0u),
                                      outError);
            }
        }

        if (!hwBuiltOk) {
            staticBlasBuilt_ = false;
        }

        bool ok = false;
        if (hwBuiltOk && tlasHandle_ != VK_NULL_HANDLE) {
            ok = dispatchTrace(
                ctx, ctx.cmdBuf, ctrlShared_, attrShared_,
                texDepth_, texNormal_, texMaterial_, texAlbedo_, texBlockAtlas_,
                texOutHitDir_, texOutHitData_,
                cfg.width, cfg.height,
                true,
                cfg.frameIndex,
                cfg.roughnessCutoff,
                cfg.maxDistance,
                snap.builtHashLo,
                snap.builtHashHi);
        } else {
            ctx.cmdBarrier(ctx.cmdBuf, texOutHitDir_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                           VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                           VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
            ctx.cmdBarrier(ctx.cmdBuf, texOutHitData_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                           VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                           VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
            const VkImageSubresourceRange clearRange{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            const VkClearColorValue clearDir{{0.0f, 0.0f, 0.0f, -2.0f}};
            const VkClearColorValue clearData{{-1.0f, -1.0f, -1.0f, -1.0f}};
            vkCmdClearColorImage(ctx.cmdBuf, texOutHitDir_.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                 &clearDir, 1, &clearRange);
            vkCmdClearColorImage(ctx.cmdBuf, texOutHitData_.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                 &clearData, 1, &clearRange);
            ok = true;
        }

        ctx.cmdBarrier(ctx.cmdBuf, texOutHitDir_, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                       VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        ctx.cmdBarrier(ctx.cmdBuf, texOutHitData_, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                       VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);

        bool doProbe = false;
        if (logDiagThisFrame && ok) {
            if (!probeBuf_.valid()) {
                ctx.createSharedBuffer(
                    probeBuf_, kCtrlBufferBytes + 32u,
                    VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                    false);
            }
            if (probeBuf_.valid() && probeBuf_.mappedPtr) {
                VkBufferCopy bc{0, 0, kCtrlBufferBytes};
                vkCmdCopyBuffer(ctx.cmdBuf, ctrlShared_.buffer, probeBuf_.buffer, 1, &bc);
                VkBufferImageCopy regions[2]{};
                regions[0].bufferOffset = kCtrlBufferBytes;
                regions[0].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                regions[0].imageOffset = {static_cast<int32_t>(cfg.width / 2u), static_cast<int32_t>(cfg.height / 4u), 0};
                regions[0].imageExtent = {1, 1, 1};
                regions[1].bufferOffset = kCtrlBufferBytes + 16u;
                regions[1].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                regions[1].imageOffset = {static_cast<int32_t>(cfg.width / 2u), static_cast<int32_t>((cfg.height * 3u) / 4u), 0};
                regions[1].imageExtent = {1, 1, 1};
                vkCmdCopyImageToBuffer(ctx.cmdBuf, texOutHitDir_.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                       probeBuf_.buffer, 2, regions);
                doProbe = true;
            }
        }

        ok = ctx.endAndSubmitCommands(true, doProbe, &vkSignaledGl) && ok;
        outStaticQuads = hwBuiltOk ? static_cast<int32_t>(staticCount) : 0;
        outDynamicQuads = hwBuiltOk ? static_cast<int32_t>(dynCount) : 0;

        if (doProbe && ok) {
            const auto* gp = static_cast<const uint8_t*>(probeBuf_.mappedPtr);
            const uint32_t gpuTerrain = readU32LE(gp, 24);
            const uint32_t gpuHashLo = readU32LE(gp, 32);
            const uint32_t gpuHashHi = readU32LE(gp, 36);
            const uint32_t gpuFlags = readU32LE(gp, 616);
            const uint32_t gpuMagic = readU32LE(gp, 620);
            float pixLo[4]{}, pixHi[4]{};
            std::memcpy(pixLo, gp + kCtrlBufferBytes, sizeof(pixLo));
            std::memcpy(pixHi, gp + kCtrlBufferBytes + 16u, sizeof(pixHi));
            logNative(
                "rtRefl diag: can=%d valid=%d hwBuilt=%d magic=0x%08x(gpu=0x%08x) flags=0x%x(gpu=0x%x) static=%u(gpu=%u) dyn=%u hash=%08x:%08x(gpu=%08x:%08x) pxLoT=%.3f pxHiT=%.3f glSig=%d vkSig=%d outTex=%u",
                canTraceHw ? 1 : 0, snap.valid ? 1 : 0, hwBuiltOk ? 1 : 0,
                snap.rtMagic, gpuMagic, snap.rtFlags, gpuFlags,
                staticCount, gpuTerrain, dynCount,
                snap.builtHashLo, snap.builtHashHi, gpuHashLo, gpuHashHi,
                pixLo[3], pixHi[3], glSignaled ? 1 : 0, vkSignaledGl ? 1 : 0,
                cfg.outHitDirTexGlId);
            lastDiagState_ = preState;
            ++diagLogCount_;
        } else if (logDiagThisFrame) {
            logNative(
                "rtRefl diag: traceFail can=%d valid=%d hwBuilt=%d static=%u dyn=%u err='%s'",
                canTraceHw ? 1 : 0, snap.valid ? 1 : 0, hwBuiltOk ? 1 : 0,
                staticCount, dynCount, outError.c_str());
            lastDiagState_ = preState;
            ++diagLogCount_;
        }
        return ok;
    });

    if (vkSignaledGl) {
        const SharedTexture* outTexs[2] = {&texOutHitDir_, &texOutHitData_};
        ctx.waitVkToGlSemaphore(outTexs, 2u);
    } else {
        ctx.waitGpuIdleFence();
    }

    if (traceOk) {
        ctx.copySharedToGl(texOutHitDir_, cfg.outHitDirTexGlId, cfg.width, cfg.height);
        ctx.copySharedToGl(texOutHitData_, cfg.outHitDataTexGlId, cfg.width, cfg.height);
    }
    return traceOk;
}

bool RtReflectionEngine::traceRawVulkanTest(VkNgxContext& ctx,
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
                                              std::string& outError) {
    if (!ensureInit(ctx, outError)) return false;

    ctx.waitGpuIdleFence();
    if (!ctx.beginCommands(false)) {
        outError = "beginCommands failed in traceRawVulkanTest";
        return false;
    }

    bool staticOk = (staticCount == 0u);
    if (staticCount > 0u) {
        staticOk = buildBlas(ctx, ctx.cmdBuf, staticBlas_, geomBuf, attrBuf,
                             activeBank * terrainBankStride, staticCount, outError);
    }
    bool dynOk = (dynamicCount == 0u);
    if (dynamicCount > 0u) {
        dynOk = buildBlas(ctx, ctx.cmdBuf, dynamicBlas_, geomBuf, attrBuf,
                          dynamicQuadBase, dynamicCount, outError);
    }

    bool hwOk = ((staticOk && staticCount > 0u) || (dynOk && dynamicCount > 0u)) &&
                buildTlas(ctx, ctx.cmdBuf, staticOk && (staticCount > 0u), dynOk && (dynamicCount > 0u), outError);

    bool dispOk = false;
    if (hwOk && tlasHandle_ != VK_NULL_HANDLE) {
        dispOk = dispatchTrace(
            ctx, ctx.cmdBuf, ctrlBuf, attrBuf,
            depthTex, normalTex, materialTex, albedoTex, blockAtlasTex,
            outHitDirTex, outHitDataTex,
            cfg.width, cfg.height,
            true,
            cfg.frameIndex,
            cfg.roughnessCutoff,
            cfg.maxDistance,
            hashLo,
            hashHi);
    } else {
        ctx.cmdBarrier(ctx.cmdBuf, outHitDirTex, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                       VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                       VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        ctx.cmdBarrier(ctx.cmdBuf, outHitDataTex, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                       VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                       VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        const VkImageSubresourceRange clearRange{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        const VkClearColorValue clearDir{{0.0f, 0.0f, 0.0f, -2.0f}};
        const VkClearColorValue clearData{{-1.0f, -1.0f, -1.0f, -1.0f}};
        vkCmdClearColorImage(ctx.cmdBuf, outHitDirTex.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                             &clearDir, 1, &clearRange);
        vkCmdClearColorImage(ctx.cmdBuf, outHitDataTex.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                             &clearData, 1, &clearRange);
    }

    ctx.cmdBarrier(ctx.cmdBuf, outHitDirTex, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    ctx.cmdBarrier(ctx.cmdBuf, outHitDataTex, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);

    if (!ctx.endAndSubmitCommands(false, true)) {
        outError = "endAndSubmitCommands failed in traceRawVulkanTest";
        return false;
    }
    return hwOk && dispOk;
}

} // namespace linrtx
