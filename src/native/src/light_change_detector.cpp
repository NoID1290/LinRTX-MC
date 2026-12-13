#include "light_change_detector.hpp"

#include "light_change_spv.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace linrtx {

LightJumpResult evaluateLightJumpStats(const float* tileRgbaStats,
                                       uint32_t tileCount,
                                       bool flashbackExport) {
    LightJumpResult res{};
    if (!tileRgbaStats || tileCount == 0u) {
        return res;
    }

    // Thresholds calibrated for raw-vs-raw 144-tap (12x12) tile signed shifts:
    //  - Steady 1-SPP noise (even extreme fireflies) is symmetric: netDir < 0.08, |meanSigned| < 0.04.
    //  - Real redstone lamp / room lighting switches shift 25-95% of tiles in the SAME direction
    //    (netDir >= 0.28, |meanSigned| >= 0.25, dominant/opposite >> 3x).
    const float perTileShiftThresh = flashbackExport ? 0.30f : 0.34f;
    const float perTileAbsThresh = flashbackExport ? 0.016f : 0.020f;
    const float netDirThresh = flashbackExport ? 0.18f : 0.24f;
    const float domToOppMin = flashbackExport ? 2.5f : 3.0f;
    const float meanShiftThresh = flashbackExport ? 0.14f : 0.16f;
    const float strongMeanThresh = flashbackExport ? 0.24f : 0.30f;
    const float strongNetDirThresh = flashbackExport ? 0.12f : 0.16f;

    uint32_t valid = 0u;
    uint32_t posChanged = 0u;
    uint32_t negChanged = 0u;
    double sumSigned = 0.0;

    for (uint32_t i = 0u; i < tileCount; ++i) {
        const float signedRel = tileRgbaStats[i * 4u + 0u];
        const float absDelta = tileRgbaStats[i * 4u + 1u];
        const float validFlag = tileRgbaStats[i * 4u + 3u];
        if (validFlag < 0.5f || !std::isfinite(signedRel) || !std::isfinite(absDelta)) {
            continue;
        }
        ++valid;
        const float clamped = std::clamp(signedRel, -2.0f, 2.0f);
        sumSigned += static_cast<double>(clamped);
        if (absDelta > perTileAbsThresh) {
            if (clamped > perTileShiftThresh) {
                ++posChanged;
            } else if (clamped < -perTileShiftThresh) {
                ++negChanged;
            }
        }
    }

    res.validTiles = valid;
    if (valid >= 16u) {
        const float posRatio = static_cast<float>(posChanged) / static_cast<float>(valid);
        const float negRatio = static_cast<float>(negChanged) / static_cast<float>(valid);
        const float domRatio = std::max(posRatio, negRatio);
        const float oppRatio = std::min(posRatio, negRatio);
        const float netDirRatio = domRatio - oppRatio;
        const float absMeanSigned = static_cast<float>(std::abs(sumSigned / static_cast<double>(valid)));
        res.changedRatio = netDirRatio;
        res.meanShift = absMeanSigned;
        const bool directionalJump =
            (netDirRatio >= netDirThresh) &&
            (domRatio >= oppRatio * domToOppMin) &&
            (absMeanSigned >= meanShiftThresh);
        const bool strongGlobalJump =
            (absMeanSigned >= strongMeanThresh) &&
            (netDirRatio >= strongNetDirThresh);
        res.shouldReset = directionalJump || strongGlobalJump;
    }
    return res;
}

namespace {

constexpr VkImageUsageFlags kRefCopyUsage =
    VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;

struct alignas(4) LightChangePush {
    uint32_t gridW;
    uint32_t gridH;
    uint32_t imgW;
    uint32_t imgH;
    uint32_t reverseZ;
    float nearPlane;
    float farPlane;
    uint32_t pad0;
};
static_assert(sizeof(LightChangePush) == 32);

void copyImageGpu(VkNgxContext& ctx, VkCommandBuffer cmd, SharedTexture& src, SharedTexture& dst) {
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

void LightChangeDetector::destroy(VkNgxContext& ctx) {
    if (ctx.device != VK_NULL_HANDLE) {
        detectPass_.destroy(ctx.device);
        if (readbackMapped_ && readbackMem_ != VK_NULL_HANDLE) {
            vkUnmapMemory(ctx.device, readbackMem_);
        }
        if (readbackBuf_ != VK_NULL_HANDLE) {
            vkDestroyBuffer(ctx.device, readbackBuf_, nullptr);
        }
        if (readbackMem_ != VK_NULL_HANDLE) {
            vkFreeMemory(ctx.device, readbackMem_, nullptr);
        }
    }
    readbackMapped_ = nullptr;
    readbackBuf_ = VK_NULL_HANDLE;
    readbackMem_ = VK_NULL_HANDLE;
    ctx.destroySharedTexture(prevRawHdr_);
    ctx.destroySharedTexture(prevDepth_);
    ctx.destroySharedTexture(statsTex_);
    width_ = 0;
    height_ = 0;
    format_ = VK_FORMAT_UNDEFINED;
    initialized_ = false;
    hasHistory_ = false;
    readbackValid_ = false;
    cooldownFrames_ = 0;
}

void LightChangeDetector::reset() {
    hasHistory_ = false;
    readbackValid_ = false;
    cooldownFrames_ = 0;
}

bool LightChangeDetector::hasHistoryFor(uint32_t width, uint32_t height, VkFormat fmt) const {
    return hasHistory_ && width_ == width && height_ == height && format_ == fmt &&
           prevRawHdr_.valid() && prevDepth_.valid() && statsTex_.valid() &&
           readbackBuf_ != VK_NULL_HANDLE && readbackMapped_ != nullptr;
}

bool LightChangeDetector::ensureInit(VkNgxContext& ctx, std::string& outError) {
    if (initialized_) return true;
    if (!detectPass_.initMulti(ctx.device, kLightChangeSpv, sizeof(kLightChangeSpv),
                               5u, 1u, sizeof(LightChangePush))) {
        outError = "Failed to initialize light_change compute pass";
        return false;
    }
    initialized_ = true;
    return true;
}

bool LightChangeDetector::ensureResources(VkNgxContext& ctx,
                                          uint32_t width,
                                          uint32_t height,
                                          VkFormat hdrFmt,
                                          std::string& outError) {
    if (width_ == width && height_ == height && format_ == hdrFmt &&
        prevRawHdr_.valid() && prevDepth_.valid() && statsTex_.valid() &&
        readbackBuf_ != VK_NULL_HANDLE && readbackMapped_ != nullptr) {
        return true;
    }

    if (ctx.device != VK_NULL_HANDLE) {
        if (readbackMapped_ && readbackMem_ != VK_NULL_HANDLE) {
            vkUnmapMemory(ctx.device, readbackMem_);
        }
        if (readbackBuf_ != VK_NULL_HANDLE) {
            vkDestroyBuffer(ctx.device, readbackBuf_, nullptr);
        }
        if (readbackMem_ != VK_NULL_HANDLE) {
            vkFreeMemory(ctx.device, readbackMem_, nullptr);
        }
    }
    readbackMapped_ = nullptr;
    readbackBuf_ = VK_NULL_HANDLE;
    readbackMem_ = VK_NULL_HANDLE;
    ctx.destroySharedTexture(prevRawHdr_);
    ctx.destroySharedTexture(prevDepth_);
    ctx.destroySharedTexture(statsTex_);
    hasHistory_ = false;
    readbackValid_ = false;

    if (!ctx.createSharedTexture(prevRawHdr_, width, height, hdrFmt, kRefCopyUsage, 0, false) ||
        !ctx.createSharedTexture(prevDepth_, width, height, VK_FORMAT_R32_SFLOAT, kRefCopyUsage, 0, false) ||
        !ctx.createSharedTexture(statsTex_, kGridW, kGridH, VK_FORMAT_R32G32B32A32_SFLOAT,
                                 VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, 0, false)) {
        outError = "Failed to allocate LightChangeDetector textures";
        return false;
    }

    const VkDeviceSize bufSize = static_cast<VkDeviceSize>(kTileCount) * sizeof(float) * 4u;
    VkBufferCreateInfo bci{};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size = bufSize;
    bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(ctx.device, &bci, nullptr, &readbackBuf_) != VK_SUCCESS) {
        outError = "Failed to create LightChangeDetector readback buffer";
        return false;
    }

    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(ctx.device, readbackBuf_, &req);
    const uint32_t memType = ctx.findMemoryType(
        req.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (memType == UINT32_MAX) {
        outError = "No host-coherent memory type for LightChangeDetector";
        return false;
    }

    VkMemoryAllocateInfo mai{};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = memType;
    if (vkAllocateMemory(ctx.device, &mai, nullptr, &readbackMem_) != VK_SUCCESS ||
        vkBindBufferMemory(ctx.device, readbackBuf_, readbackMem_, 0) != VK_SUCCESS ||
        vkMapMemory(ctx.device, readbackMem_, 0, bufSize, 0, &readbackMapped_) != VK_SUCCESS) {
        outError = "Failed to map LightChangeDetector readback buffer";
        return false;
    }
    std::memset(readbackMapped_, 0, static_cast<size_t>(bufSize));

    width_ = width;
    height_ = height;
    format_ = hdrFmt;
    return true;
}

bool LightChangeDetector::recordDetectPass(VkNgxContext& ctx,
                                           VkCommandBuffer cmd,
                                           SharedTexture& currRawHdr,
                                           SharedTexture& currDepth,
                                           SharedTexture& currMvec,
                                           bool reverseZ,
                                           float nearPlane,
                                           float farPlane,
                                           std::string& outError) {
    if (!ensureInit(ctx, outError)) return false;
    if (!hasHistoryFor(currRawHdr.width, currRawHdr.height, currRawHdr.vkFormat)) {
        readbackValid_ = false;
        return true;
    }

    ctx.cmdBarrier(cmd, currRawHdr, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_ACCESS_SHADER_READ_BIT,
                   VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    ctx.cmdBarrier(cmd, currDepth, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_ACCESS_SHADER_READ_BIT,
                   VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    ctx.cmdBarrier(cmd, currMvec, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_ACCESS_SHADER_READ_BIT,
                   VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    ctx.cmdBarrier(cmd, prevRawHdr_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_ACCESS_SHADER_READ_BIT,
                   VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    ctx.cmdBarrier(cmd, prevDepth_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_ACCESS_SHADER_READ_BIT,
                   VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    ctx.cmdBarrier(cmd, statsTex_, VK_IMAGE_LAYOUT_GENERAL,
                   VK_ACCESS_TRANSFER_READ_BIT,
                   VK_ACCESS_SHADER_WRITE_BIT,
                   VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);

    LightChangePush pc{};
    pc.gridW = kGridW;
    pc.gridH = kGridH;
    pc.imgW = currRawHdr.width;
    pc.imgH = currRawHdr.height;
    pc.reverseZ = reverseZ ? 1u : 0u;
    pc.nearPlane = nearPlane > 0.0f ? nearPlane : 0.05f;
    pc.farPlane = farPlane > pc.nearPlane ? farPlane : 256.0f;

    const SharedTexture* samplers[5] = {
        &currRawHdr, &currDepth, &currMvec, &prevRawHdr_, &prevDepth_
    };
    const SharedTexture* storages[1] = {&statsTex_};
    detectPass_.dispatchMulti(cmd, ctx.device, samplers, 5u, storages, 1u,
                              kGridW, kGridH, &pc, sizeof(pc));

    ctx.cmdBarrier(cmd, statsTex_, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   VK_ACCESS_SHADER_WRITE_BIT,
                   VK_ACCESS_TRANSFER_READ_BIT,
                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                   VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {kGridW, kGridH, 1};
    vkCmdCopyImageToBuffer(cmd, statsTex_.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           readbackBuf_, 1, &region);

    readbackValid_ = true;
    return true;
}

LightJumpResult LightChangeDetector::evaluateReadback(bool flashbackExport) {
    LightJumpResult res{};
    if (!readbackValid_ || !readbackMapped_) {
        return res;
    }
    readbackValid_ = false;

    if (cooldownFrames_ > 0u) {
        --cooldownFrames_;
        return res;
    }

    res = evaluateLightJumpStats(static_cast<const float*>(readbackMapped_), kTileCount, flashbackExport);
    if (res.shouldReset) {
        // 1-frame cooldown on Flashback sync mode so sub-frame 1 converges cleanly;
        // 2-frame cooldown on live pipelined mode to ignore stale in-flight readback.
        cooldownFrames_ = flashbackExport ? 1u : 2u;
    }
    return res;
}

bool LightChangeDetector::recordCapture(VkNgxContext& ctx,
                                        VkCommandBuffer cmd,
                                        SharedTexture& rawHdrIn,
                                        SharedTexture& depthTex,
                                        std::string& outError) {
    if (!ensureInit(ctx, outError)) return false;
    if (!ensureResources(ctx, rawHdrIn.width, rawHdrIn.height, rawHdrIn.vkFormat, outError)) {
        return false;
    }
    copyImageGpu(ctx, cmd, rawHdrIn, prevRawHdr_);
    if (depthTex.width == prevDepth_.width && depthTex.height == prevDepth_.height &&
        depthTex.vkFormat == prevDepth_.vkFormat) {
        copyImageGpu(ctx, cmd, depthTex, prevDepth_);
    }
    hasHistory_ = true;
    return true;
}

} // namespace linrtx
