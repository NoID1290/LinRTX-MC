#include "static_autostop.hpp"

#include "static_detect_spv.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace linrtx {
namespace {

constexpr VkImageUsageFlags kInternalCopyUsage =
    VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT |
    VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;

struct alignas(4) StaticDetectPush {
    uint32_t gridW;
    uint32_t gridH;
    uint32_t imgW;
    uint32_t imgH;
    uint32_t currIsHdr;
    uint32_t reverseZ;
    uint32_t flipCurrY;
    uint32_t flipRefY;
    float nearPlane;
    float farPlane;
    float sensitivity;
    float pad;
};
static_assert(sizeof(StaticDetectPush) == 48);

void copyTexGpu(VkNgxContext& ctx, VkCommandBuffer cmd, SharedTexture& src, SharedTexture& dst) {
    ctx.cmdBarrier(cmd, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_ACCESS_TRANSFER_READ_BIT,
                   VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                   VK_PIPELINE_STAGE_TRANSFER_BIT);
    ctx.cmdBarrier(cmd, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                   VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT,
                   VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                   VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkImageCopy region{};
    region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.extent = {src.width, src.height, 1};
    vkCmdCopyImage(cmd,
                   src.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   dst.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                   1, &region);
}

} // namespace

void StaticAutoStop::Bank::destroy(VkNgxContext& ctx) {
    if (ctx.device != VK_NULL_HANDLE) {
        if (readbackMapped && readbackMem != VK_NULL_HANDLE) {
            vkUnmapMemory(ctx.device, readbackMem);
        }
        if (readbackBuf != VK_NULL_HANDLE) {
            vkDestroyBuffer(ctx.device, readbackBuf, nullptr);
        }
        if (readbackMem != VK_NULL_HANDLE) {
            vkFreeMemory(ctx.device, readbackMem, nullptr);
        }
    }
    readbackMapped = nullptr;
    readbackBuf = VK_NULL_HANDLE;
    readbackMem = VK_NULL_HANDLE;
    ctx.destroySharedTexture(frozenOutput);
    ctx.destroySharedTexture(refColor);
    ctx.destroySharedTexture(refDepth);
    ctx.destroySharedTexture(statsTex);
    width = 0;
    height = 0;
    format = VK_FORMAT_UNDEFINED;
    hasReference = false;
    readbackValid = false;
    frozen = false;
    stableFrames = 0;
    lastSceneDelta = 0.0f;
}

bool StaticAutoStop::ensureInit(VkNgxContext& ctx, std::string& outError) {
    if (initialized_) return true;
    if (!detectPass_.initMulti(ctx.device, kStaticDetectSpv, sizeof(kStaticDetectSpv),
                               4u, 1u, sizeof(StaticDetectPush))) {
        outError = "Failed to initialize static_detect compute pipeline";
        return false;
    }
    initialized_ = true;
    return true;
}

bool StaticAutoStop::ensureBankResources(VkNgxContext& ctx,
                                         Bank& bank,
                                         uint32_t colorW,
                                         uint32_t colorH,
                                         VkFormat colorFmt,
                                         uint32_t depthW,
                                         uint32_t depthH,
                                         std::string& outError) {
    if (bank.width == colorW && bank.height == colorH && bank.format == colorFmt &&
        bank.frozenOutput.valid() && bank.refColor.valid() &&
        bank.refDepth.valid() && bank.refDepth.width == depthW && bank.refDepth.height == depthH &&
        bank.statsTex.valid() && bank.readbackBuf != VK_NULL_HANDLE && bank.readbackMapped) {
        return true;
    }

    bank.destroy(ctx);
    if (!ctx.createSharedTexture(bank.frozenOutput, colorW, colorH, colorFmt, kInternalCopyUsage, 0, false) ||
        !ctx.createSharedTexture(bank.refColor, colorW, colorH, colorFmt, kInternalCopyUsage, 0, false) ||
        !ctx.createSharedTexture(bank.refDepth, depthW, depthH, VK_FORMAT_R32_SFLOAT, kInternalCopyUsage, 0, false) ||
        !ctx.createSharedTexture(bank.statsTex, kGridW, kGridH, VK_FORMAT_R32G32B32A32_SFLOAT,
                                 VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, 0, false)) {
        bank.destroy(ctx);
        outError = "Failed to allocate StaticAutoStop Vulkan textures";
        return false;
    }

    const VkDeviceSize bufSize = static_cast<VkDeviceSize>(kTileCount) * sizeof(float) * 4u;
    VkBufferCreateInfo bci{};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size = bufSize;
    bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(ctx.device, &bci, nullptr, &bank.readbackBuf) != VK_SUCCESS) {
        bank.destroy(ctx);
        outError = "Failed to create StaticAutoStop readback buffer";
        return false;
    }

    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(ctx.device, bank.readbackBuf, &req);
    const uint32_t memType = ctx.findMemoryType(
        req.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (memType == UINT32_MAX) {
        bank.destroy(ctx);
        outError = "No host-coherent memory type for StaticAutoStop readback";
        return false;
    }
    VkMemoryAllocateInfo mai{};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = memType;
    if (vkAllocateMemory(ctx.device, &mai, nullptr, &bank.readbackMem) != VK_SUCCESS ||
        vkBindBufferMemory(ctx.device, bank.readbackBuf, bank.readbackMem, 0) != VK_SUCCESS ||
        vkMapMemory(ctx.device, bank.readbackMem, 0, bufSize, 0, &bank.readbackMapped) != VK_SUCCESS) {
        bank.destroy(ctx);
        outError = "Failed to map StaticAutoStop readback memory";
        return false;
    }
    std::memset(bank.readbackMapped, 0, static_cast<size_t>(bufSize));

    bank.width = colorW;
    bank.height = colorH;
    bank.format = colorFmt;
    return true;
}

void StaticAutoStop::destroy(VkNgxContext& ctx) {
    if (ctx.device != VK_NULL_HANDLE) {
        detectPass_.destroy(ctx.device);
    }
    banks_[0].destroy(ctx);
    banks_[1].destroy(ctx);
    initialized_ = false;
}

void StaticAutoStop::resetBank(uint32_t bankIndex) {
    Bank& bank = banks_[bankIndex < 2u ? bankIndex : 0u];
    bank.hasReference = false;
    bank.readbackValid = false;
    bank.frozen = false;
    bank.stableFrames = 0;
    bank.lastSceneDelta = 0.0f;
}

StaticAutoStop::Decision StaticAutoStop::evaluateDecision(uint32_t bankIndex,
                                                          bool enabled,
                                                          uint32_t stopAfterFrames,
                                                          float sensitivity,
                                                          bool cameraStatic,
                                                          bool resetRequested,
                                                          uint32_t width,
                                                          uint32_t height,
                                                          VkFormat frozenFormat) {
    Bank& bank = banks_[bankIndex < 2u ? bankIndex : 0u];
    Decision d{};

    if (!enabled || !cameraStatic || resetRequested ||
        bank.width != width || bank.height != height || bank.format != frozenFormat) {
        bank.frozen = false;
        bank.stableFrames = 0;
        bank.hasReference = false;
        bank.readbackValid = false;
        bank.lastSceneDelta = cameraStatic ? 0.0f : 1.0f;
        d.sceneDelta = bank.lastSceneDelta;
        return d;
    }

    const uint32_t targetFrames = std::clamp(stopAfterFrames, 8u, 256u);
    float changedColorRatio = 0.0f;
    float changedDepthRatio = 0.0f;
    float meanColorDiff = 0.0f;

    if (bank.readbackValid && bank.readbackMapped) {
        const float* stats = static_cast<const float*>(bank.readbackMapped);
        uint32_t colorHits = 0;
        uint32_t depthHits = 0;
        double sumDiff = 0.0;
        for (uint32_t i = 0; i < kTileCount; ++i) {
            const float cDiff = stats[i * 4u + 0u];
            const float cHit = stats[i * 4u + 2u];
            const float dHit = stats[i * 4u + 3u];
            if (std::isfinite(cDiff)) {
                sumDiff += std::min(cDiff, 4.0f);
            }
            if (cHit > 0.5f) ++colorHits;
            if (dHit > 0.5f) ++depthHits;
        }
        changedColorRatio = static_cast<float>(colorHits) / static_cast<float>(kTileCount);
        changedDepthRatio = static_cast<float>(depthHits) / static_cast<float>(kTileCount);
        meanColorDiff = static_cast<float>(sumDiff / static_cast<double>(kTileCount));
        bank.lastSceneDelta = std::max(changedColorRatio, changedDepthRatio);
    }

    // Dynamic lighting / entity / block motion thresholds:
    // Tighter while locking; slightly relaxed once locked against 1-SPP raw comparison noise.
    const float wakeColorRatio = bank.frozen ? 0.022f : 0.015f;
    const float wakeDepthRatio = 0.005f;
    const float wakeMeanDiff = std::max(0.015f, sensitivity * (bank.frozen ? 1.45f : 1.0f));
    const bool sceneChanged = bank.readbackValid &&
                              (changedColorRatio > wakeColorRatio ||
                               changedDepthRatio > wakeDepthRatio ||
                               meanColorDiff > wakeMeanDiff);

    if (sceneChanged) {
        bank.frozen = false;
        bank.stableFrames = 0;
        d.useFrozenOutput = false;
        d.captureFrozenThisFrame = false;
        d.stableFrames = 0;
        d.sceneDelta = bank.lastSceneDelta;
        return d;
    }

    if (bank.frozen && bank.frozenOutput.valid()) {
        bank.stableFrames = std::min(bank.stableFrames + 1u, 9999u);
        d.useFrozenOutput = true;
        d.stableFrames = bank.stableFrames;
        d.sceneDelta = bank.lastSceneDelta;
        return d;
    }

    // Scene and camera are static; advance convergence counter
    bank.stableFrames = std::min(bank.stableFrames + 1u, 9999u);
    if (bank.stableFrames >= targetFrames) {
        d.captureFrozenThisFrame = true;
        bank.frozen = true;
    }
    d.stableFrames = bank.stableFrames;
    d.sceneDelta = bank.lastSceneDelta;
    return d;
}

bool StaticAutoStop::recordDetectPass(VkNgxContext& ctx,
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
                                      std::string& outError) {
    Bank& bank = banks_[bankIndex < 2u ? bankIndex : 0u];
    if (!ensureInit(ctx, outError)) return false;
    if (!bank.hasReference || !bank.refColor.valid() || !bank.refDepth.valid() ||
        !bank.statsTex.valid() || bank.readbackBuf == VK_NULL_HANDLE) {
        bank.readbackValid = false;
        return true;
    }

    ctx.cmdBarrier(cmd, currColor, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_ACCESS_SHADER_READ_BIT,
                   VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    ctx.cmdBarrier(cmd, currDepth, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_ACCESS_SHADER_READ_BIT,
                   VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    ctx.cmdBarrier(cmd, bank.refColor, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                   VK_ACCESS_SHADER_READ_BIT,
                   VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    ctx.cmdBarrier(cmd, bank.refDepth, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                   VK_ACCESS_SHADER_READ_BIT,
                   VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    ctx.cmdBarrier(cmd, bank.statsTex, VK_IMAGE_LAYOUT_GENERAL,
                   VK_ACCESS_TRANSFER_READ_BIT,
                   VK_ACCESS_SHADER_WRITE_BIT,
                   VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);

    StaticDetectPush pc{};
    pc.gridW = kGridW;
    pc.gridH = kGridH;
    pc.imgW = currColor.width;
    pc.imgH = currColor.height;
    pc.currIsHdr = currIsHdr ? 1u : 0u;
    pc.reverseZ = reverseZ ? 1u : 0u;
    pc.flipCurrY = flipCurrY ? 1u : 0u;
    pc.flipRefY = 0u;
    pc.nearPlane = nearPlane > 0.0f ? nearPlane : 0.05f;
    pc.farPlane = farPlane > pc.nearPlane ? farPlane : 256.0f;
    // Slightly higher tile threshold when frozen (comparing raw 1-SPP tile mean vs denoised ref)
    pc.sensitivity = std::clamp(sensitivity, 0.008f, 0.25f) * (bank.frozen ? 1.85f : 1.0f);

    const SharedTexture* samplers[4] = {&currColor, &currDepth, &bank.refColor, &bank.refDepth};
    const SharedTexture* storages[1] = {&bank.statsTex};
    detectPass_.dispatchMulti(cmd, ctx.device, samplers, 4u, storages, 1u,
                              kGridW, kGridH, &pc, sizeof(pc));

    ctx.cmdBarrier(cmd, bank.statsTex, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   VK_ACCESS_SHADER_WRITE_BIT,
                   VK_ACCESS_TRANSFER_READ_BIT,
                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                   VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {kGridW, kGridH, 1};
    vkCmdCopyImageToBuffer(cmd, bank.statsTex.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           bank.readbackBuf, 1, &region);

    bank.readbackValid = true;
    return true;
}

bool StaticAutoStop::recordCapture(VkNgxContext& ctx,
                                   VkCommandBuffer cmd,
                                   uint32_t bankIndex,
                                   SharedTexture& convergedColor,
                                   SharedTexture& depthTex,
                                   bool lockFrozenOutput,
                                   std::string& outError) {
    Bank& bank = banks_[bankIndex < 2u ? bankIndex : 0u];
    if (!ensureInit(ctx, outError)) return false;
    if (!ensureBankResources(ctx, bank, convergedColor.width, convergedColor.height,
                             convergedColor.vkFormat, depthTex.width, depthTex.height, outError)) {
        return false;
    }

    copyTexGpu(ctx, cmd, convergedColor, bank.refColor);
    if (depthTex.width == bank.refDepth.width && depthTex.height == bank.refDepth.height &&
        depthTex.vkFormat == bank.refDepth.vkFormat) {
        copyTexGpu(ctx, cmd, depthTex, bank.refDepth);
    }
    if (lockFrozenOutput) {
        copyTexGpu(ctx, cmd, convergedColor, bank.frozenOutput);
        bank.frozen = true;
    }
    bank.hasReference = true;
    return true;
}

SharedTexture* StaticAutoStop::frozenTexture(uint32_t bankIndex) {
    Bank& bank = banks_[bankIndex < 2u ? bankIndex : 0u];
    return (bank.frozen && bank.frozenOutput.valid()) ? &bank.frozenOutput : nullptr;
}

bool StaticAutoStop::isFrozen(uint32_t bankIndex) const {
    return banks_[bankIndex < 2u ? bankIndex : 0u].frozen;
}

uint32_t StaticAutoStop::stableFrames(uint32_t bankIndex) const {
    return banks_[bankIndex < 2u ? bankIndex : 0u].stableFrames;
}

float StaticAutoStop::lastSceneDelta(uint32_t bankIndex) const {
    return banks_[bankIndex < 2u ? bankIndex : 0u].lastSceneDelta;
}

} // namespace linrtx
