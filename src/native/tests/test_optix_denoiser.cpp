#include "linrtx_api.h"
#include "native_log.hpp"
#include "ngx_worker.hpp"
#include "optix_denoiser.hpp"
#include "vk_ngx_context.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <vector>

namespace {

using namespace linrtx;

uint16_t floatToHalf(float f) {
    uint32_t x = 0;
    std::memcpy(&x, &f, sizeof(x));
    uint32_t sign = (x >> 16) & 0x8000u;
    int32_t exp = static_cast<int32_t>((x >> 23) & 0xFFu) - 127 + 15;
    uint32_t mant = x & 0x7FFFFFu;
    if (exp <= 0) {
        return static_cast<uint16_t>(sign);
    }
    if (exp >= 31) {
        return static_cast<uint16_t>(sign | 0x7C00u);
    }
    return static_cast<uint16_t>(sign | (static_cast<uint32_t>(exp) << 10) | (mant >> 13));
}

float halfToFloat(uint16_t h) {
    uint32_t sign = (static_cast<uint32_t>(h) & 0x8000u) << 16;
    uint32_t exp = (static_cast<uint32_t>(h) >> 10) & 0x1Fu;
    uint32_t mant = static_cast<uint32_t>(h) & 0x3FFu;
    uint32_t out = 0;
    if (exp == 0) {
        if (mant == 0) {
            out = sign;
        } else {
            exp = 1;
            while ((mant & 0x400u) == 0) {
                mant <<= 1;
                --exp;
            }
            mant &= 0x3FFu;
            out = sign | ((exp + (127 - 15)) << 23) | (mant << 13);
        }
    } else if (exp == 31) {
        out = sign | 0x7F800000u | (mant << 13);
    } else {
        out = sign | ((exp + (127 - 15)) << 23) | (mant << 13);
    }
    float f = 0.0f;
    std::memcpy(&f, &out, sizeof(f));
    return f;
}

struct StagingBuf {
    VkBuffer buf = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    void* mapped = nullptr;
    size_t size = 0;

    bool init(VkNgxContext& ctx, size_t bytes) {
        VkBufferCreateInfo bci{};
        bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bci.size = bytes;
        bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vkCreateBuffer(ctx.device, &bci, nullptr, &buf) != VK_SUCCESS) return false;
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(ctx.device, buf, &req);
        uint32_t mt = ctx.findMemoryType(req.memoryTypeBits,
                                         VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (mt == UINT32_MAX) return false;
        VkMemoryAllocateInfo mai{};
        mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = mt;
        if (vkAllocateMemory(ctx.device, &mai, nullptr, &mem) != VK_SUCCESS) return false;
        if (vkBindBufferMemory(ctx.device, buf, mem, 0) != VK_SUCCESS) return false;
        if (vkMapMemory(ctx.device, mem, 0, bytes, 0, &mapped) != VK_SUCCESS) return false;
        size = bytes;
        return true;
    }

    void destroy(VkNgxContext& ctx) {
        if (ctx.device != VK_NULL_HANDLE) {
            if (mapped && mem != VK_NULL_HANDLE) vkUnmapMemory(ctx.device, mem);
            if (buf != VK_NULL_HANDLE) vkDestroyBuffer(ctx.device, buf, nullptr);
            if (mem != VK_NULL_HANDLE) vkFreeMemory(ctx.device, mem, nullptr);
        }
        mapped = nullptr;
        buf = VK_NULL_HANDLE;
        mem = VK_NULL_HANDLE;
        size = 0;
    }
};

bool uploadTexture(VkNgxContext& ctx, StagingBuf& staging, SharedTexture& tex, const void* data, size_t bytes) {
    if (bytes > staging.size) return false;
    std::memcpy(staging.mapped, data, bytes);
    return ngxWorker().run([&]() -> bool {
        if (!ctx.beginCommands(false)) return false;
        ctx.cmdBarrier(ctx.cmdBuf, tex, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                       0, VK_ACCESS_TRANSFER_WRITE_BIT,
                       VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {tex.width, tex.height, 1};
        vkCmdCopyBufferToImage(ctx.cmdBuf, staging.buf, tex.image,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
        return ctx.endAndSubmitCommands(false, true);
    });
}

bool readbackTexture(VkNgxContext& ctx, StagingBuf& staging, SharedTexture& tex, void* outData, size_t bytes) {
    if (bytes > staging.size) return false;
    const bool ok = ngxWorker().run([&]() -> bool {
        if (!ctx.beginCommands(false)) return false;
        ctx.cmdBarrier(ctx.cmdBuf, tex, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                       VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {tex.width, tex.height, 1};
        vkCmdCopyImageToBuffer(ctx.cmdBuf, tex.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                               staging.buf, 1, &region);
        return ctx.endAndSubmitCommands(false, true);
    });
    if (ok) {
        std::memcpy(outData, staging.mapped, bytes);
    }
    return ok;
}

uint32_t pcgHash(uint32_t v) {
    uint32_t state = v * 747796405u + 2891336453u;
    uint32_t word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

} // namespace

int main() {
    initNativeLog("/tmp/linrtx-optix-test");
    struct NativeLogGuard {
        ~NativeLogGuard() { closeNativeLog(); }
    } logGuard;

    LinRtxInitConfig cfg{};
    cfg.structSize = sizeof(LinRtxInitConfig);
    cfg.logDir = "/tmp/linrtx-optix-test";

    VkNgxContext ctx;
    if (!ctx.init(&cfg) || !ctx.vkReady || ctx.pciVendorId != 0x10DE) {
        std::printf("SKIP: No NVIDIA Vulkan GPU available for test_optix_denoiser\n");
        ctx.shutdown();
        ngxWorker().shutdown();
        return 0;
    }

    OptixDenoiser denoiser;
    if (!denoiser.init(ctx)) {
        void* probeOptix = dlopen("libnvoptix.so.1", RTLD_LAZY);
        void* probeCuda = dlopen("libcuda.so.1", RTLD_LAZY);
        const bool hasDrivers = (probeOptix != nullptr && probeCuda != nullptr);
        if (probeOptix) dlclose(probeOptix);
        if (probeCuda) dlclose(probeCuda);
        if (hasDrivers) {
            std::fprintf(stderr, "FAIL: OptixDenoiser::init failed despite libnvoptix.so.1 & libcuda.so.1 present\n");
            ctx.shutdown();
            ngxWorker().shutdown();
            return 1;
        }
        std::printf("SKIP: OptiX/CUDA runtime unavailable\n");
        ctx.shutdown();
        ngxWorker().shutdown();
        return 0;
    }

    constexpr uint32_t W = 256;
    constexpr uint32_t H = 256;
    constexpr uint32_t N = W * H;

    SharedTexture colorIn, depthIn, mvecIn, albedoIn, normalsIn, colorOut;
    constexpr VkImageUsageFlags kInUsage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    constexpr VkImageUsageFlags kOutUsage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                                            VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;

    if (!ctx.createSharedTexture(colorIn, W, H, VK_FORMAT_R16G16B16A16_SFLOAT, kInUsage, 0, false) ||
        !ctx.createSharedTexture(depthIn, W, H, VK_FORMAT_R32_SFLOAT, kInUsage, 0, false) ||
        !ctx.createSharedTexture(mvecIn, W, H, VK_FORMAT_R16G16_SFLOAT, kInUsage, 0, false) ||
        !ctx.createSharedTexture(albedoIn, W, H, VK_FORMAT_R8G8B8A8_UNORM, kInUsage, 0, false) ||
        !ctx.createSharedTexture(normalsIn, W, H, VK_FORMAT_R16G16B16A16_SFLOAT, kInUsage, 0, false) ||
        !ctx.createSharedTexture(colorOut, W, H, VK_FORMAT_R16G16B16A16_SFLOAT, kOutUsage, 0, false)) {
        std::fprintf(stderr, "FAIL: Failed allocating test Vulkan textures\n");
        return 1;
    }

    StagingBuf staging;
    if (!staging.init(ctx, N * 8u)) {
        std::fprintf(stderr, "FAIL: Failed allocating staging buffer\n");
        return 1;
    }

    std::vector<uint16_t> colorHalf(N * 4u);
    std::vector<float> cleanRef(N * 3u);
    std::vector<float> noisyIn(N * 3u);
    std::vector<float> depthBuf(N);
    std::vector<uint16_t> mvecHalf(N * 2u);
    std::vector<uint8_t> albedoU8(N * 4u);
    std::vector<uint16_t> normalsHalf(N * 4u);

    auto prepareFrameInputs = [&](uint32_t frameIdx, float shiftPxX) {
        const float mvX = (frameIdx > 0) ? (-shiftPxX / static_cast<float>(W)) : 0.0f;
        for (uint32_t y = 0; y < H; ++y) {
            for (uint32_t x = 0; x < W; ++x) {
                const uint32_t idx = y * W + x;
                const bool sky = (y < 32u);
                const float worldX = static_cast<float>(x) - static_cast<float>(frameIdx) * shiftPxX;

                float albR = 0.2f, albG = 0.2f, albB = 0.2f;
                float cleanR = 0.35f, cleanG = 0.50f, cleanB = 0.75f;
                if (!sky) {
                    const bool checker = ((static_cast<int>(std::floor(worldX / 16.0f)) + static_cast<int>(y / 16u)) & 1) == 0;
                    albR = checker ? 0.75f : 0.32f;
                    albG = checker ? 0.65f : 0.48f;
                    albB = checker ? 0.55f : 0.30f;

                    const float light = 0.85f + 0.55f * (static_cast<float>(y) / static_cast<float>(H));
                    cleanR = albR * light;
                    cleanG = albG * light;
                    cleanB = albB * light;
                }

                cleanRef[idx * 3 + 0] = cleanR;
                cleanRef[idx * 3 + 1] = cleanG;
                cleanRef[idx * 3 + 2] = cleanB;

                // Multiplicative unbiased Monte Carlo noise (mean 1.0, heavy variance) on ground
                float r = cleanR, g = cleanG, b = cleanB;
                if (!sky) {
                    float u1 = static_cast<float>(pcgHash(idx + frameIdx * 100003u) & 0xFFFFu) / 65535.0f;
                    float u2 = static_cast<float>(pcgHash(idx * 3u + 17u + frameIdx * 100019u) & 0xFFFFu) / 65535.0f;
                    float nScale = 0.10f + 1.80f * u1; // mean = 1.0
                    float nChroma = 0.80f + 0.40f * u2;
                    r = cleanR * nScale * nChroma;
                    g = cleanG * nScale;
                    b = cleanB * nScale * (2.0f - nChroma);
                }

                noisyIn[idx * 3 + 0] = r;
                noisyIn[idx * 3 + 1] = g;
                noisyIn[idx * 3 + 2] = b;

                colorHalf[idx * 4 + 0] = floatToHalf(r);
                colorHalf[idx * 4 + 1] = floatToHalf(g);
                colorHalf[idx * 4 + 2] = floatToHalf(b);
                colorHalf[idx * 4 + 3] = floatToHalf(1.0f);

                depthBuf[idx] = sky ? 0.0f : 0.5f;
                mvecHalf[idx * 2 + 0] = floatToHalf(sky ? 0.0f : mvX);
                mvecHalf[idx * 2 + 1] = floatToHalf(0.0f);

                albedoU8[idx * 4 + 0] = static_cast<uint8_t>(albR * 255.0f);
                albedoU8[idx * 4 + 1] = static_cast<uint8_t>(albG * 255.0f);
                albedoU8[idx * 4 + 2] = static_cast<uint8_t>(albB * 255.0f);
                albedoU8[idx * 4 + 3] = 255u;

                normalsHalf[idx * 4 + 0] = floatToHalf(0.0f);
                normalsHalf[idx * 4 + 1] = floatToHalf(sky ? 0.0f : 1.0f);
                normalsHalf[idx * 4 + 2] = floatToHalf(0.0f);
                normalsHalf[idx * 4 + 3] = floatToHalf(sky ? 0.0f : 1.0f);
            }
        }
    };

    auto runModeTest = [&](bool temporal, uint32_t bankIdx, uint32_t numFrames, const char* tag) -> bool {
        float lastNoisyRmse = 0.0f;
        float lastDenoisedRmse = 0.0f;
        float lastMeanRatio = 0.0f;

        for (uint32_t f = 0; f < numFrames; ++f) {
            prepareFrameInputs(f, temporal ? 1.5f : 0.0f);
            if (!uploadTexture(ctx, staging, colorIn, colorHalf.data(), colorHalf.size() * sizeof(uint16_t)) ||
                !uploadTexture(ctx, staging, depthIn, depthBuf.data(), depthBuf.size() * sizeof(float)) ||
                !uploadTexture(ctx, staging, mvecIn, mvecHalf.data(), mvecHalf.size() * sizeof(uint16_t)) ||
                !uploadTexture(ctx, staging, albedoIn, albedoU8.data(), albedoU8.size() * sizeof(uint8_t)) ||
                !uploadTexture(ctx, staging, normalsIn, normalsHalf.data(), normalsHalf.size() * sizeof(uint16_t))) {
                std::fprintf(stderr, "FAIL(%s): texture upload failed\n", tag);
                return false;
            }

            std::string err;
            const bool ok = ngxWorker().run([&]() -> bool {
                OptixDenoiser::Params p{};
                p.width = W;
                p.height = H;
                p.resetHistory = (f == 0);
                p.temporal = temporal;
                p.useGuides = true;
                p.useFlowTrust = temporal;
                p.flipColorY = false;
                p.inputIsSrgb = false;
                p.depthIsTopLeft = true;
                p.reverseZ = true;
                p.normalsAreWorld = true;
                p.normalsPacked01 = false;
                p.nearPlane = 0.05f;
                p.farPlane = 256.0f;
                p.blendFactor = 0.0f;
                p.bankIndex = bankIdx;

                VkSemaphore readySem = VK_NULL_HANDLE;
                bool consumed = false;
                if (!denoiser.runPrepassAndDenoise(
                        ctx, p, colorIn, depthIn, mvecIn, &albedoIn, &normalsIn, nullptr,
                        VK_NULL_HANDLE, readySem, consumed, err)) {
                    return false;
                }
                if (!ctx.beginCommandsWithSemaphore(readySem)) {
                    err = "beginCommandsWithSemaphore failed";
                    return false;
                }
                if (!denoiser.recordUnpack(ctx, ctx.cmdBuf, bankIdx, colorOut, false, err)) {
                    ctx.endAndSubmitCommands(false, true);
                    return false;
                }
                return ctx.endAndSubmitCommands(false, true);
            });
            if (!ok) {
                std::fprintf(stderr, "FAIL(%s): frame %u denoise error: %s\n", tag, f, err.c_str());
                return false;
            }
        }

        std::vector<uint16_t> outHalf(N * 4u);
        if (!readbackTexture(ctx, staging, colorOut, outHalf.data(), outHalf.size() * sizeof(uint16_t))) {
            std::fprintf(stderr, "FAIL(%s): readback failed\n", tag);
            return false;
        }

        double noisySq = 0.0, denSq = 0.0, refSum = 0.0, denSum = 0.0, skySum = 0.0;
        uint32_t groundCount = 0, skyCount = 0;
        for (uint32_t y = 0; y < H; ++y) {
            for (uint32_t x = 0; x < W; ++x) {
                const uint32_t idx = y * W + x;
                for (uint32_t c = 0; c < 3; ++c) {
                    float v = halfToFloat(outHalf[idx * 4 + c]);
                    if (std::isnan(v) || std::isinf(v) || v < 0.0f) {
                        std::fprintf(stderr, "FAIL(%s): invalid pixel (%u,%u,%u) val=%f\n", tag, x, y, c, v);
                        return false;
                    }
                    if (y >= 40u) {
                        float ref = cleanRef[idx * 3 + c];
                        float nsy = noisyIn[idx * 3 + c];
                        noisySq += (nsy - ref) * (nsy - ref);
                        denSq += (v - ref) * (v - ref);
                        refSum += ref;
                        denSum += v;
                        ++groundCount;
                    } else if (y < 24u) {
                        skySum += v;
                        ++skyCount;
                    }
                }
            }
        }
        lastNoisyRmse = static_cast<float>(std::sqrt(noisySq / groundCount));
        lastDenoisedRmse = static_cast<float>(std::sqrt(denSq / groundCount));
        lastMeanRatio = static_cast<float>(denSum / refSum);
        float skyMean = static_cast<float>(skySum / skyCount);
        std::printf("%s: noisyRMSE=%.4f denoisedRMSE=%.4f reduction=%.2fx meanRatio=%.3f skyMean=%.3f\n",
                    tag, lastNoisyRmse, lastDenoisedRmse, lastNoisyRmse / std::max(lastDenoisedRmse, 1e-5f),
                    lastMeanRatio, skyMean);

        if (lastDenoisedRmse >= lastNoisyRmse * 0.35f) {
            std::fprintf(stderr, "FAIL(%s): insufficient noise reduction\n", tag);
            return false;
        }
        if (lastMeanRatio < 0.85f || lastMeanRatio > 1.15f) {
            std::fprintf(stderr, "FAIL(%s): radiance mean drifted too far (%.3f)\n", tag, lastMeanRatio);
            return false;
        }
        if (skyMean < 0.35f || skyMean > 0.75f) {
            std::fprintf(stderr, "FAIL(%s): sky radiance corrupted (%.3f)\n", tag, skyMean);
            return false;
        }
        return true;
    };

    const bool okTemp = runModeTest(true, 0u, 4u, "OptiX_Temporal_AOV");
    const bool okSpat = runModeTest(false, 1u, 1u, "OptiX_Spatial_AOV");

    ngxWorker().run([&]() {
        denoiser.destroy(ctx);
    });
    staging.destroy(ctx);
    ctx.destroySharedTexture(colorIn);
    ctx.destroySharedTexture(depthIn);
    ctx.destroySharedTexture(mvecIn);
    ctx.destroySharedTexture(albedoIn);
    ctx.destroySharedTexture(normalsIn);
    ctx.destroySharedTexture(colorOut);
    ctx.shutdown();
    ngxWorker().shutdown();

    if (!okTemp || !okSpat) {
        return 1;
    }
    std::printf("PASS: test_optix_denoiser (%s)\n", denoiser.versionString().c_str());
    return 0;
}
