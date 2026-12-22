#include "pre_tonemap_helper.hpp"

#include "guide_complete_spv.h"
#include "pre_tonemap_resolve_spv.h"

#include <cstring>

namespace linrtx {

namespace {

constexpr VkImageUsageFlags kInternalImageUsage =
    VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
    VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;

struct GuidePushConstants {
    uint32_t width;
    uint32_t height;
    uint32_t hasAlbedo;
    uint32_t hasNormals;
    uint32_t normalsAreWorld;
    uint32_t normalsPacked01;
    uint32_t reverseZ;
    float nearPlane;
    float farPlane;
    uint32_t hasMaterial;
    uint32_t hasSpecGuide;
    uint32_t enableRtReflGuides;
    float viewRow0[4];
    float viewRow1[4];
    float viewRow2[4];
};
static_assert(sizeof(GuidePushConstants) == 96);

struct ResolvePushConstants {
    uint32_t width;
    uint32_t height;
    uint32_t mode;
    uint32_t flipY;
    uint32_t preserveAlpha;
    uint32_t f1AccumActive;
    float f1FadeSamples;
    float noiseThreshold;
};
static_assert(sizeof(ResolvePushConstants) == 32);

} // namespace

bool PreTonemapHelper::ensureInit(VkNgxContext& ctx, std::string& outError) {
    if (initialized_) {
        return true;
    }
    if (!guideCompletePass_.initEx(ctx.device, kGuideCompleteSpv, sizeof(kGuideCompleteSpv),
                                    7u, 6u, 1u, sizeof(GuidePushConstants))) {
        outError = "Failed to initialize guide_complete compute pass";
        return false;
    }
    if (!ctx.createSharedBuffer(
            guideCamBuf_,
            128u,
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
            false)) {
        guideCompletePass_.destroy(ctx.device);
        outError = "Failed to create guide camera SSBO";
        return false;
    }
    if (!resolvePass_.initMulti(ctx.device, kPreTonemapResolveSpv, sizeof(kPreTonemapResolveSpv),
                                2, 1, sizeof(ResolvePushConstants))) {
        guideCompletePass_.destroy(ctx.device);
        outError = "Failed to initialize pre_tonemap_resolve compute pass";
        return false;
    }
    initialized_ = true;
    return true;
}

void PreTonemapHelper::destroy(VkNgxContext& ctx) {
    guideCompletePass_.destroy(ctx.device);
    resolvePass_.destroy(ctx.device);
    ctx.destroySharedTexture(texPreHdrVk_);
    ctx.destroySharedTexture(texPreHdrOutVk_);
    ctx.destroySharedTexture(texPreHdrTmp_);
    ctx.destroySharedTexture(texGuideAlb_);
    ctx.destroySharedTexture(texGuideSpec_);
    ctx.destroySharedTexture(texGuideNorm_);
    ctx.destroySharedTexture(texGuideRough_);
    ctx.destroySharedTexture(texGuideSpecHitDist_);
    ctx.destroySharedTexture(texGuideSpecMvec_);
    ctx.destroySharedBuffer(guideCamBuf_);
    ctx.destroySharedTexture(fallbackDummy_);
    initialized_ = false;
}

bool PreTonemapHelper::ensureInternalTex(VkNgxContext& ctx,
                                         SharedTexture& tex,
                                         uint32_t w,
                                         uint32_t h,
                                         VkFormat vkFmt,
                                         VkImageUsageFlags usage) {
    if (tex.valid() && tex.width == w && tex.height == h && tex.vkFormat == vkFmt) {
        return true;
    }
    return ctx.createSharedTexture(tex, w, h, vkFmt, usage, 0, false);
}

bool PreTonemapHelper::ensureFallbackDummy(VkNgxContext& ctx, VkCommandBuffer cmd) {
    if (!fallbackDummy_.valid()) {
        if (!ctx.createSharedTexture(fallbackDummy_, 1, 1, VK_FORMAT_R8G8B8A8_UNORM,
                                     VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                                     0, false)) {
            return false;
        }
    }
    if (fallbackDummy_.layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
        ctx.cmdBarrier(cmd, fallbackDummy_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                       0, VK_ACCESS_SHADER_READ_BIT,
                       VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    }
    return true;
}

bool PreTonemapHelper::prepareColorForRr(VkNgxContext& ctx,
                                         VkCommandBuffer cmd,
                                         uint32_t w,
                                         uint32_t h,
                                         bool flipY,
                                         SharedTexture& rawHdrIn,
                                         SharedTexture*& outHdrVkFp16,
                                         std::string& outError) {
    if (!ensureInit(ctx, outError)) {
        return false;
    }
    if (!ensureInternalTex(ctx, texPreHdrVk_, w, h, VK_FORMAT_R16G16B16A16_SFLOAT, kInternalImageUsage)) {
        outError = "Failed to allocate texPreHdrVk";
        return false;
    }

    ctx.cmdBarrier(cmd, rawHdrIn, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                   VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    ctx.cmdBarrier(cmd, texPreHdrVk_, VK_IMAGE_LAYOUT_GENERAL,
                   VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                   VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);

    ResolvePushConstants pc{};
    pc.width = w;
    pc.height = h;
    pc.mode = 0u;
    pc.flipY = flipY ? 1u : 0u;
    pc.preserveAlpha = 0u;
    pc.f1AccumActive = 0u;
    pc.f1FadeSamples = 0.0f;

    const SharedTexture* samplers[2] = {&rawHdrIn, &rawHdrIn};
    const SharedTexture* storages[1] = {&texPreHdrVk_};
    resolvePass_.dispatchMulti(cmd, ctx.device, samplers, 2, storages, 1, w, h, &pc, sizeof(pc));
    outHdrVkFp16 = &texPreHdrVk_;
    return true;
}

bool PreTonemapHelper::completeGuides(VkNgxContext& ctx,
                                      VkCommandBuffer cmd,
                                      uint32_t w,
                                      uint32_t h,
                                      SharedTexture& colorIn,
                                      SharedTexture& depthIn,
                                      SharedTexture* mvecIn,
                                      SharedTexture* explicitAlbedo,
                                      SharedTexture* explicitNormals,
                                      SharedTexture* explicitMaterial,
                                      SharedTexture* explicitSpecGuide,
                                      bool enableRtReflGuides,
                                      bool normalsAreWorld,
                                      bool normalsPacked01,
                                      bool reverseZ,
                                      float nearPlane,
                                      float farPlane,
                                      const float worldToView[16],
                                      const float clipToViewVk[16],
                                      const float viewToClipVk[16],
                                      const float clipToPrevClipVk[16],
                                      SharedTexture*& outAlb,
                                      SharedTexture*& outSpec,
                                      SharedTexture*& outNorm,
                                      SharedTexture*& outRough,
                                      SharedTexture*& outSpecHitDist,
                                      SharedTexture*& outSpecMvec,
                                      std::string& outError) {
    if (!ensureInit(ctx, outError)) {
        return false;
    }
    if (!ensureFallbackDummy(ctx, cmd) ||
        !ensureInternalTex(ctx, texGuideAlb_, w, h, VK_FORMAT_R16G16B16A16_SFLOAT, kInternalImageUsage) ||
        !ensureInternalTex(ctx, texGuideSpec_, w, h, VK_FORMAT_R16G16B16A16_SFLOAT, kInternalImageUsage) ||
        !ensureInternalTex(ctx, texGuideNorm_, w, h, VK_FORMAT_R16G16B16A16_SFLOAT, kInternalImageUsage) ||
        !ensureInternalTex(ctx, texGuideRough_, w, h, VK_FORMAT_R16_SFLOAT, kInternalImageUsage) ||
        !ensureInternalTex(ctx, texGuideSpecHitDist_, w, h, VK_FORMAT_R16_SFLOAT, kInternalImageUsage) ||
        !ensureInternalTex(ctx, texGuideSpecMvec_, w, h, VK_FORMAT_R16G16_SFLOAT, kInternalImageUsage)) {
        outError = "Failed to allocate completed guide textures";
        return false;
    }

    ctx.cmdBarrier(cmd, colorIn, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                   VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    ctx.cmdBarrier(cmd, depthIn, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                   VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    if (mvecIn && mvecIn->valid()) {
        ctx.cmdBarrier(cmd, *mvecIn, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                       VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                       VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    }
    if (explicitAlbedo && explicitAlbedo->valid()) {
        ctx.cmdBarrier(cmd, *explicitAlbedo, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                       VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                       VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    }
    if (explicitNormals && explicitNormals->valid()) {
        ctx.cmdBarrier(cmd, *explicitNormals, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                       VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                       VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    }
    if (explicitMaterial && explicitMaterial->valid()) {
        ctx.cmdBarrier(cmd, *explicitMaterial, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                       VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                       VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    }
    if (explicitSpecGuide && explicitSpecGuide->valid()) {
        ctx.cmdBarrier(cmd, *explicitSpecGuide, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                       VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                       VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    }

    SharedTexture* outs[6] = {
        &texGuideAlb_, &texGuideSpec_, &texGuideNorm_, &texGuideRough_,
        &texGuideSpecHitDist_, &texGuideSpecMvec_
    };
    for (SharedTexture* t : outs) {
        ctx.cmdBarrier(cmd, *t, VK_IMAGE_LAYOUT_GENERAL,
                       VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                       VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    }

    float identityMat[16] = {
        1, 0, 0, 0,
        0, 1, 0, 0,
        0, 0, 1, 0,
        0, 0, 0, 1
    };
    float viewToPrevClipVk[16]{};
    if (clipToPrevClipVk && viewToClipVk) {
        for (int c = 0; c < 4; ++c) {
            for (int r = 0; r < 4; ++r) {
                viewToPrevClipVk[c * 4 + r] =
                    clipToPrevClipVk[0 * 4 + r] * viewToClipVk[c * 4 + 0] +
                    clipToPrevClipVk[1 * 4 + r] * viewToClipVk[c * 4 + 1] +
                    clipToPrevClipVk[2 * 4 + r] * viewToClipVk[c * 4 + 2] +
                    clipToPrevClipVk[3 * 4 + r] * viewToClipVk[c * 4 + 3];
            }
        }
    } else {
        std::memcpy(viewToPrevClipVk, identityMat, sizeof(viewToPrevClipVk));
    }

    if (guideCamBuf_.mappedPtr) {
        auto* dst = static_cast<float*>(guideCamBuf_.mappedPtr);
        std::memcpy(dst, clipToViewVk ? clipToViewVk : identityMat, sizeof(float) * 16);
        std::memcpy(dst + 16, viewToPrevClipVk, sizeof(float) * 16);
    }

    GuidePushConstants pc{};
    pc.width = w;
    pc.height = h;
    pc.hasAlbedo = (explicitAlbedo && explicitAlbedo->valid()) ? 1u : 0u;
    pc.hasNormals = (explicitNormals && explicitNormals->valid()) ? 1u : 0u;
    pc.hasMaterial = (explicitMaterial && explicitMaterial->valid()) ? 1u : 0u;
    pc.hasSpecGuide = (explicitSpecGuide && explicitSpecGuide->valid()) ? 1u : 0u;
    pc.enableRtReflGuides = enableRtReflGuides ? 1u : 0u;
    pc.normalsAreWorld = normalsAreWorld ? 1u : 0u;
    pc.normalsPacked01 = normalsPacked01 ? 1u : 0u;
    pc.reverseZ = reverseZ ? 1u : 0u;
    pc.nearPlane = nearPlane > 0.0f ? nearPlane : 0.05f;
    pc.farPlane = farPlane > pc.nearPlane ? farPlane : 256.0f;

    if (worldToView) {
        std::memcpy(pc.viewRow0, &worldToView[0], sizeof(float) * 4);
        std::memcpy(pc.viewRow1, &worldToView[4], sizeof(float) * 4);
        std::memcpy(pc.viewRow2, &worldToView[8], sizeof(float) * 4);
    } else {
        pc.viewRow0[0] = 1.0f;
        pc.viewRow1[1] = 1.0f;
        pc.viewRow2[2] = 1.0f;
    }

    const SharedTexture* samplers[7] = {
        &colorIn,
        &depthIn,
        pc.hasAlbedo ? explicitAlbedo : &fallbackDummy_,
        pc.hasNormals ? explicitNormals : &fallbackDummy_,
        pc.hasMaterial ? explicitMaterial : &fallbackDummy_,
        (mvecIn && mvecIn->valid()) ? mvecIn : &fallbackDummy_,
        pc.hasSpecGuide ? explicitSpecGuide : &fallbackDummy_
    };
    const SharedTexture* storages[6] = {
        &texGuideAlb_, &texGuideSpec_, &texGuideNorm_, &texGuideRough_,
        &texGuideSpecHitDist_, &texGuideSpecMvec_
    };
    guideCompletePass_.dispatchEx(cmd, ctx.device, samplers, 7u, storages, 6u,
                                  &guideCamBuf_.buffer, 1u, w, h, &pc, sizeof(pc));

    outAlb = &texGuideAlb_;
    outSpec = &texGuideSpec_;
    outNorm = &texGuideNorm_;
    outRough = &texGuideRough_;
    outSpecHitDist = &texGuideSpecHitDist_;
    outSpecMvec = &texGuideSpecMvec_;
    return true;
}

bool PreTonemapHelper::resolvePreTonemap(VkNgxContext& ctx,
                                         VkCommandBuffer cmd,
                                         uint32_t w,
                                         uint32_t h,
                                         SharedTexture& denoisedSrc,
                                         SharedTexture& origRawHdr,
                                         SharedTexture& outFinalHdr,
                                         bool flipSrcY,
                                         bool preserveAlpha,
                                         bool f1AccumActive,
                                         float f1FadeSamples,
                                         float noiseThreshold,
                                         std::string& outError) {
    if (!ensureInit(ctx, outError)) {
        return false;
    }

    ctx.cmdBarrier(cmd, denoisedSrc, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                   VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    ctx.cmdBarrier(cmd, origRawHdr, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                   VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    ctx.cmdBarrier(cmd, outFinalHdr, VK_IMAGE_LAYOUT_GENERAL,
                   VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                   VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);

    ResolvePushConstants pc{};
    pc.width = w;
    pc.height = h;
    pc.mode = 1u;
    pc.flipY = flipSrcY ? 1u : 0u;
    pc.preserveAlpha = preserveAlpha ? 1u : 0u;
    pc.f1AccumActive = f1AccumActive ? 1u : 0u;
    pc.f1FadeSamples = f1FadeSamples;
    pc.noiseThreshold = noiseThreshold > 0.0f ? noiseThreshold : 0.0f;

    const SharedTexture* samplers[2] = {&denoisedSrc, &origRawHdr};
    const SharedTexture* storages[1] = {&outFinalHdr};
    resolvePass_.dispatchMulti(cmd, ctx.device, samplers, 2, storages, 1, w, h, &pc, sizeof(pc));
    return true;
}

bool PreTonemapHelper::ensurePreHdrOutVk(VkNgxContext& ctx,
                                         uint32_t w,
                                         uint32_t h,
                                         SharedTexture*& outTex,
                                         std::string& outError) {
    if (!ensureInternalTex(ctx, texPreHdrOutVk_, w, h, VK_FORMAT_R16G16B16A16_SFLOAT, kInternalImageUsage)) {
        outError = "Failed to allocate texPreHdrOutVk";
        return false;
    }
    outTex = &texPreHdrOutVk_;
    return true;
}

bool PreTonemapHelper::ensureScratchTmp(VkNgxContext& ctx,
                                        uint32_t w,
                                        uint32_t h,
                                        VkFormat vkFmt,
                                        SharedTexture*& outTex,
                                        std::string& outError) {
    if (!ensureInternalTex(ctx, texPreHdrTmp_, w, h, vkFmt, kInternalImageUsage)) {
        outError = "Failed to allocate texPreHdrTmp";
        return false;
    }
    outTex = &texPreHdrTmp_;
    return true;
}

} // namespace linrtx
