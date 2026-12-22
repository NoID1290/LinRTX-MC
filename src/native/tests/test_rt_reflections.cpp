#include "linrtx_api.h"
#include "native_log.hpp"
#include "ngx_worker.hpp"
#include "pre_tonemap_helper.hpp"
#include "rt_reflections.hpp"
#include "vk_ngx_context.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

using namespace linrtx;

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

uint16_t floatToHalf(float f) {
    uint32_t x = 0;
    std::memcpy(&x, &f, sizeof(x));
    uint32_t sign = (x >> 16) & 0x8000u;
    int32_t exp = static_cast<int32_t>((x >> 23) & 0xFFu) - 127 + 15;
    uint32_t mant = x & 0x7FFFFFu;
    if (exp <= 0) return static_cast<uint16_t>(sign);
    if (exp >= 31) return static_cast<uint16_t>(sign | 0x7C00u);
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

uint32_t packUnorm2x16(float x, float y) {
    const auto qx = static_cast<uint32_t>(std::lround(std::clamp(x, 0.0f, 1.0f) * 65535.0f));
    const auto qy = static_cast<uint32_t>(std::lround(std::clamp(y, 0.0f, 1.0f) * 65535.0f));
    return (qy << 16u) | qx;
}

void writeU32(uint8_t* p, size_t off, uint32_t v) {
    std::memcpy(p + off, &v, sizeof(v));
}

void writeFloat(uint8_t* p, size_t off, float v) {
    std::memcpy(p + off, &v, sizeof(v));
}

void writeQuad(uint8_t* geomBase, uint8_t* attrBase, uint32_t slot,
               const float p0[3], const float p1[3], const float p2[3], const float p3[3],
               float u0, float u1, uint32_t flags) {
    float* g = reinterpret_cast<float*>(geomBase + slot * 48u);
    g[0] = p0[0]; g[1] = p0[1]; g[2] = p0[2];
    g[3] = p1[0] - p0[0];
    g[4] = p1[1] - p0[1];
    g[5] = p1[2] - p0[2];
    g[6] = p2[0] - p0[0];
    g[7] = p2[1] - p0[1];
    g[8] = p2[2] - p0[2];
    g[9] = p3[0] - p0[0];
    g[10] = p3[1] - p0[1];
    g[11] = p3[2] - p0[2];

    uint32_t* a = reinterpret_cast<uint32_t*>(attrBase + slot * 32u);
    a[0] = packUnorm2x16(u0, 0.5f);
    a[1] = packUnorm2x16(u1, 0.5f);
    a[2] = packUnorm2x16(u1, 0.5f);
    a[3] = packUnorm2x16(u0, 0.5f);
    a[4] = 0xFFFFFFFFu;
    a[5] = (flags & 0xFFu) << 8u;
    a[6] = 0u;
    a[7] = packUnorm2x16(1.0f, 1.0f);
}

bool invertMat4(const float m[16], float invOut[16]) {
    double inv[16]{};
    inv[0] = m[5]  * m[10] * m[15] - m[5]  * m[11] * m[14] - m[9]  * m[6]  * m[15] +
             m[9]  * m[7]  * m[14] + m[13] * m[6]  * m[11] - m[13] * m[7]  * m[10];
    inv[4] = -m[4]  * m[10] * m[15] + m[4]  * m[11] * m[14] + m[8]  * m[6]  * m[15] -
             m[8]  * m[7]  * m[14] - m[12] * m[6]  * m[11] + m[12] * m[7]  * m[10];
    inv[8] = m[4]  * m[9] * m[15] - m[4]  * m[11] * m[13] - m[8]  * m[5] * m[15] +
             m[8]  * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    inv[12] = -m[4]  * m[9] * m[14] + m[4]  * m[10] * m[13] + m[8]  * m[5] * m[14] -
              m[8]  * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    inv[1] = -m[1]  * m[10] * m[15] + m[1]  * m[11] * m[14] + m[9]  * m[2] * m[15] -
             m[9]  * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    inv[5] = m[0]  * m[10] * m[15] - m[0]  * m[11] * m[14] - m[8]  * m[2] * m[15] +
             m[8]  * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    inv[9] = -m[0]  * m[9] * m[15] + m[0]  * m[11] * m[13] + m[8]  * m[1] * m[15] -
             m[8]  * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    inv[13] = m[0]  * m[9] * m[14] - m[0]  * m[10] * m[13] - m[8]  * m[1] * m[14] +
              m[8]  * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    inv[2] = m[1]  * m[6] * m[15] - m[1]  * m[7] * m[14] - m[5]  * m[2] * m[15] +
             m[5]  * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    inv[6] = -m[0]  * m[6] * m[15] + m[0]  * m[7] * m[14] + m[4]  * m[2] * m[15] -
             m[4]  * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    inv[10] = m[0]  * m[5] * m[15] - m[0]  * m[7] * m[13] - m[4]  * m[1] * m[15] +
              m[4]  * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    inv[14] = -m[0]  * m[5] * m[14] + m[0]  * m[6] * m[13] + m[4]  * m[1] * m[14] -
              m[4]  * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] -
             m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] +
             m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] -
              m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] +
              m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];

    double det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
    if (std::abs(det) < 1e-12) return false;
    det = 1.0 / det;
    for (int i = 0; i < 16; ++i) invOut[i] = static_cast<float>(inv[i] * det);
    return true;
}

} // namespace

int main() {
    initNativeLog("/tmp/linrtx-rt-test");
    struct Guard {
        ~Guard() { closeNativeLog(); }
    } logGuard;

    LinRtxInitConfig initCfg{};
    initCfg.structSize = sizeof(LinRtxInitConfig);
    initCfg.logDir = "/tmp/linrtx-rt-test";

    VkNgxContext ctx;
    if (!ctx.init(&initCfg) || !ctx.vkReady) {
        std::printf("SKIP: No Vulkan GPU available for test_rt_reflections\n");
        ctx.shutdown();
        ngxWorker().shutdown();
        return 0;
    }
    if (!ctx.rtRayQuerySupported) {
        std::printf("SKIP: VK_KHR_ray_query unavailable on %s\n", ctx.gpuName.c_str());
        ctx.shutdown();
        ngxWorker().shutdown();
        return 0;
    }

    constexpr uint32_t W = 16;
    constexpr uint32_t H = 16;
    constexpr uint32_t N = W * H;
    constexpr uint32_t kBankStride = 8;
    constexpr uint32_t kDynBase = 16;
    constexpr uint32_t kTotalQuads = 24;

    SharedBuffer ctrlBuf, geomBuf, attrBuf;
    const VkMemoryPropertyFlags hostProps = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    if (!ctx.createSharedBuffer(ctrlBuf, 1024u, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, hostProps, false) ||
        !ctx.createSharedBuffer(geomBuf, kTotalQuads * 48u, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, hostProps, false) ||
        !ctx.createSharedBuffer(attrBuf, kTotalQuads * 32u, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, hostProps, false)) {
        std::fprintf(stderr, "FAIL: Failed allocating test Vulkan SSBOs\n");
        return 1;
    }

    // Build Reverse-Z [0,1] OpenGL projection matrix (near=0.05, far=256, fov=90, aspect=1)
    const float nearP = 0.05f;
    const float farP = 256.0f;
    const float proj[16] = {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, nearP / (farP - nearP), -1.0f,
        0.0f, 0.0f, (nearP * farP) / (farP - nearP), 0.0f
    };
    float projInv[16]{};
    invertMat4(proj, projInv);
    const float identity[16] = {
        1, 0, 0, 0,
        0, 1, 0, 0,
        0, 0, 1, 0,
        0, 0, 0, 1
    };

    auto* ctrlBytes = static_cast<uint8_t*>(ctrlBuf.mappedPtr);
    std::memset(ctrlBytes, 0, 1024u);
    writeU32(ctrlBytes, 24, 2u);            // builtTerrainCount = 2
    writeU32(ctrlBytes, 28, 1u);            // builtDynamicCount = 1
    writeU32(ctrlBytes, 32, 0x12345678u);   // builtHashLo
    writeU32(ctrlBytes, 36, 0x9ABCDEF0u);   // builtHashHi
    writeU32(ctrlBytes, 608, kBankStride);  // rtLayoutMeta.x
    writeU32(ctrlBytes, 612, kDynBase);     // rtLayoutMeta.y
    writeU32(ctrlBytes, 616, 1u | 4u);      // rtFlags: RT_ON + ALPHA_TEST
    writeU32(ctrlBytes, 620, 0x52545246u);  // RT_MAGIC
    writeFloat(ctrlBytes, 636, 1.0f);       // frameSeed
    writeFloat(ctrlBytes, 640, 0.65f);      // maxRough
    writeFloat(ctrlBytes, 644, 192.0f);     // maxDist
    writeFloat(ctrlBytes, 648, 1.333f);
    writeFloat(ctrlBytes, 652, 1.50f);
    std::memcpy(ctrlBytes + 656, proj, 64);
    std::memcpy(ctrlBytes + 720, projInv, 64);
    std::memcpy(ctrlBytes + 784, identity, 64);
    writeFloat(ctrlBytes, 848, static_cast<float>(W));
    writeFloat(ctrlBytes, 852, static_cast<float>(H));
    writeFloat(ctrlBytes, 856, farP);
    writeFloat(ctrlBytes, 860, 0.0f);

    auto* geomBytes = static_cast<uint8_t*>(geomBuf.mappedPtr);
    auto* attrBytes = static_cast<uint8_t*>(attrBuf.mappedPtr);
    std::memset(geomBytes, 0, kTotalQuads * 48u);
    std::memset(attrBytes, 0, kTotalQuads * 32u);

    // Static Quad 0: ceiling mirror target at y = +4.0
    const float q0_p0[3] = {-6.0f, 4.0f, -6.0f};
    const float q0_p1[3] = { 6.0f, 4.0f, -6.0f};
    const float q0_p2[3] = { 6.0f, 4.0f,  6.0f};
    const float q0_p3[3] = {-6.0f, 4.0f,  6.0f};
    writeQuad(geomBytes, attrBytes, 0u, q0_p0, q0_p1, q0_p2, q0_p3, 0.6f, 0.9f, 0u);

    // Static Quad 1: alpha-test quad at y = +2.0 (initially in transparent UV u=[0.1, 0.4])
    const float q1_p0[3] = {-6.0f, 2.0f, -6.0f};
    const float q1_p1[3] = { 6.0f, 2.0f, -6.0f};
    const float q1_p2[3] = { 6.0f, 2.0f,  6.0f};
    const float q1_p3[3] = {-6.0f, 2.0f,  6.0f};
    writeQuad(geomBytes, attrBytes, 1u, q1_p0, q1_p1, q1_p2, q1_p3, 0.1f, 0.4f, 1u /*QFLAG_ALPHA_TEST*/);

    // Dynamic Quad 16: block at x in [0.4, 6.0], y = +1.0 (away from center pixel x=0, hits right pixel)
    const float qd_p0[3] = { 0.4f, 1.0f, -6.0f};
    const float qd_p1[3] = { 6.0f, 1.0f, -6.0f};
    const float qd_p2[3] = { 6.0f, 1.0f,  6.0f};
    const float qd_p3[3] = { 0.4f, 1.0f,  6.0f};
    writeQuad(geomBytes, attrBytes, kDynBase, qd_p0, qd_p1, qd_p2, qd_p3, 0.6f, 0.9f, 4u /*QFLAG_DYNAMIC*/);

    SharedTexture depthTex, normTex, matTex, albTex, atlasTex, outDirTex, outDataTex;
    constexpr VkImageUsageFlags kInUsage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    constexpr VkImageUsageFlags kOutUsage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                                            VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;

    if (!ctx.createSharedTexture(depthTex, W, H, VK_FORMAT_R32_SFLOAT, kInUsage, 0, false) ||
        !ctx.createSharedTexture(normTex, W, H, VK_FORMAT_R16G16B16A16_SFLOAT, kInUsage, 0, false) ||
        !ctx.createSharedTexture(matTex, W, H, VK_FORMAT_R16G16B16A16_SFLOAT, kInUsage, 0, false) ||
        !ctx.createSharedTexture(albTex, W, H, VK_FORMAT_R16G16B16A16_SFLOAT, kInUsage, 0, false) ||
        !ctx.createSharedTexture(atlasTex, 2u, 2u, VK_FORMAT_R8G8B8A8_UNORM, kInUsage, 0, false) ||
        !ctx.createSharedTexture(outDirTex, W, H, VK_FORMAT_R32G32B32A32_SFLOAT, kOutUsage, 0, false) ||
        !ctx.createSharedTexture(outDataTex, W, H, VK_FORMAT_R32G32B32A32_SFLOAT, kOutUsage, 0, false)) {
        std::fprintf(stderr, "FAIL: Failed creating RT reflection test textures\n");
        return 1;
    }

    StagingBuf staging;
    if (!staging.init(ctx, N * 16u)) {
        std::fprintf(stderr, "FAIL: Failed creating staging buffer\n");
        return 1;
    }

    // Atlas 2x2: left col (u < 0.5) has alpha=0, right col (u >= 0.5) has alpha=255
    const uint8_t atlasPixels[16] = {
        0, 0, 0, 0,       255, 255, 255, 255,
        0, 0, 0, 0,       255, 255, 255, 255
    };
    const float zHit = (nearP * (farP - 2.0f)) / (2.0f * (farP - nearP));
    std::vector<float> depthData(N, zHit);
    std::vector<uint16_t> normHalf(N * 4u, 0u);
    std::vector<uint16_t> matHalf(N * 4u, 0u);
    std::vector<uint16_t> albHalf(N * 4u, 0u);
    const float nx = 0.0f;
    const float ny = 0.4f;
    const float nz = std::sqrt(1.0f - ny * ny); // ~0.9165 (reflection exits geoN +Z hemisphere)
    const float steepNy = 0.85f;
    const float steepNz = std::sqrt(1.0f - steepNy * steepNy); // ~0.5268 (dot(N,geoN)>0.20, dot(R,geoN)<0 -> -3.0)
    for (uint32_t y = 0; y < H; ++y) {
        for (uint32_t x = 0; x < W; ++x) {
            const uint32_t i = y * W + x;
            // Pixel (8, 6): tilted normal on +Z flat plane forces R.z < 0 -> -3.0 self-mask check
            const bool isMaskedPx = (x == 8u && y == 6u);
            normHalf[i * 4u + 0] = floatToHalf(nx);
            normHalf[i * 4u + 1] = floatToHalf(isMaskedPx ? steepNy : ny);
            normHalf[i * 4u + 2] = floatToHalf(isMaskedPx ? steepNz : nz);
            normHalf[i * 4u + 3] = floatToHalf(1.0f);

            // Pixel (0,0) = rough non-reflective (0.90); others = smooth mirror (0.02)
            const float rough = (x == 0 && y == 0) ? 0.90f : 0.02f;
            matHalf[i * 4u + 0] = floatToHalf(rough);
            matHalf[i * 4u + 1] = floatToHalf(0.95f); // metal
            matHalf[i * 4u + 2] = floatToHalf(0.0f);
            matHalf[i * 4u + 3] = floatToHalf(1.0f);
            albHalf[i * 4u + 0] = floatToHalf(1.0f);
            albHalf[i * 4u + 1] = floatToHalf(1.0f);
            albHalf[i * 4u + 2] = floatToHalf(1.0f);
            albHalf[i * 4u + 3] = floatToHalf(1.0f);
        }
    }
    // Pixel (1,1) sky
    depthData[1u * W + 1u] = 0.0f;

    uploadTexture(ctx, staging, atlasTex, atlasPixels, sizeof(atlasPixels));
    uploadTexture(ctx, staging, depthTex, depthData.data(), depthData.size() * sizeof(float));
    uploadTexture(ctx, staging, normTex, normHalf.data(), normHalf.size() * sizeof(uint16_t));
    uploadTexture(ctx, staging, matTex, matHalf.data(), matHalf.size() * sizeof(uint16_t));
    uploadTexture(ctx, staging, albTex, albHalf.data(), albHalf.size() * sizeof(uint16_t));

    LinRtxRtReflectionConfig rtCfg{};
    rtCfg.width = W;
    rtCfg.height = H;
    rtCfg.frameIndex = 1;
    rtCfg.flags = LINRTX_RT_FLAG_ENABLED;

    RtReflectionEngine rtEngine;
    std::string err;
    const bool pass1 = ngxWorker().run([&]() -> bool {
        return rtEngine.traceRawVulkanTest(
            ctx, rtCfg, ctrlBuf, geomBuf, attrBuf,
            depthTex, normTex, matTex, albTex, atlasTex, outDirTex, outDataTex,
            kBankStride, kDynBase, 0u, 2u, 1u, 0x12345678u, 0x9ABCDEF0u, err);
    });
    if (!pass1) {
        std::fprintf(stderr, "FAIL: traceRawVulkanTest pass 1 failed: %s\n", err.c_str());
        return 1;
    }

    std::vector<float> dirOut(N * 4u, 0.0f);
    std::vector<float> dataOut(N * 4u, 0.0f);
    readbackTexture(ctx, staging, outDirTex, dirOut.data(), dirOut.size() * sizeof(float));
    readbackTexture(ctx, staging, outDataTex, dataOut.data(), dataOut.size() * sizeof(float));

    // Verify (0,0) rough surface -> -1.0
    if (std::abs(dirOut[3] + 1.0f) > 1e-4f) {
        std::fprintf(stderr, "FAIL: rough pixel (0,0) hitT=%f expected -1.0\n", dirOut[3]);
        return 1;
    }
    // Verify (1,1) sky -> -1.0
    if (std::abs(dirOut[(1u * W + 1u) * 4u + 3u] + 1.0f) > 1e-4f) {
        std::fprintf(stderr, "FAIL: sky pixel (1,1) hitT=%f expected -1.0\n", dirOut[(1u * W + 1u) * 4u + 3u]);
        return 1;
    }
    // Verify (8,6) GGX self-masked -> -3.0
    if (std::abs(dirOut[(6u * W + 8u) * 4u + 3u] + 3.0f) > 1e-4f) {
        std::fprintf(stderr, "FAIL: GGX self-masked pixel (8,6) hitT=%f expected -3.0\n", dirOut[(6u * W + 8u) * 4u + 3u]);
        return 1;
    }
    // Center pixel (8,8): passes through transparent cutout Quad 1 and hits ceiling Quad 0 at y=4 (~5.45m)
    const size_t cIdx = (8u * W + 8u) * 4u;
    if (dirOut[cIdx + 3] < 4.5f || dirOut[cIdx + 3] > 6.5f || std::lround(dataOut[cIdx + 0]) != 0L) {
        std::fprintf(stderr, "FAIL: cutout passthrough check (8,8) hitT=%f slot=%f\n",
                     dirOut[cIdx + 3], dataOut[cIdx + 0]);
        return 1;
    }
    // Right pixel (12,8): hits Dynamic Quad 16 at y=1.0 (~1.35m)
    const size_t rIdx = (8u * W + 12u) * 4u;
    if (dirOut[rIdx + 3] < 0.8f || dirOut[rIdx + 3] > 2.2f || std::lround(dataOut[rIdx + 0]) != static_cast<long>(kDynBase)) {
        std::fprintf(stderr, "FAIL: dynamic BLAS check (12,8) hitT=%f slot=%f\n",
                     dirOut[rIdx + 3], dataOut[rIdx + 0]);
        return 1;
    }

    // Pass 2: flip Quad 1 alpha UV into opaque right half (u in [0.6, 0.9]) -> center hits Quad 1 at y=2 (~2.72m)
    writeQuad(geomBytes, attrBytes, 1u, q1_p0, q1_p1, q1_p2, q1_p3, 0.6f, 0.9f, 1u /*QFLAG_ALPHA_TEST*/);
    writeU32(ctrlBytes, 32, 0x12345679u);
    const bool pass2 = ngxWorker().run([&]() -> bool {
        return rtEngine.traceRawVulkanTest(
            ctx, rtCfg, ctrlBuf, geomBuf, attrBuf,
            depthTex, normTex, matTex, albTex, atlasTex, outDirTex, outDataTex,
            kBankStride, kDynBase, 0u, 2u, 1u, 0x12345679u, 0x9ABCDEF0u, err);
    });
    if (!pass2) {
        std::fprintf(stderr, "FAIL: traceRawVulkanTest pass 2 failed: %s\n", err.c_str());
        return 1;
    }
    readbackTexture(ctx, staging, outDirTex, dirOut.data(), dirOut.size() * sizeof(float));
    readbackTexture(ctx, staging, outDataTex, dataOut.data(), dataOut.size() * sizeof(float));
    if (dirOut[cIdx + 3] < 2.1f || dirOut[cIdx + 3] > 3.4f || std::lround(dataOut[cIdx + 0]) != 1L) {
        std::fprintf(stderr, "FAIL: alpha cutout solid hit check (8,8) hitT=%f slot=%f\n",
                     dirOut[cIdx + 3], dataOut[cIdx + 0]);
        return 1;
    }

    // Pass 3: Verify guide_complete.comp SpecularHitDistance + SpecularMvec parallax math
    SharedTexture mvecTex, specGuideTex;
    if (!ctx.createSharedTexture(mvecTex, W, H, VK_FORMAT_R16G16_SFLOAT, kInUsage, 0, false) ||
        !ctx.createSharedTexture(specGuideTex, W, H, VK_FORMAT_R32G32B32A32_SFLOAT, kInUsage, 0, false)) {
        std::fprintf(stderr, "FAIL: Failed allocating guide_complete test textures\n");
        return 1;
    }
    std::vector<uint16_t> mvecIn(N * 2u, 0u);
    std::vector<float> sgIn(N * 4u, 0.0f);
    for (uint32_t i = 0; i < N; ++i) {
        mvecIn[i * 2u + 0] = floatToHalf(0.05f);
        mvecIn[i * 2u + 1] = floatToHalf(-0.02f);
        sgIn[i * 4u + 3] = (i == 8u * W + 8u) ? 20.0f : 0.0f;
    }
    uploadTexture(ctx, staging, mvecTex, mvecIn.data(), mvecIn.size() * sizeof(uint16_t));
    uploadTexture(ctx, staging, specGuideTex, sgIn.data(), sgIn.size() * sizeof(float));

    const float viewToClipVk[16] = {
        1.0f,  0.0f, 0.0f, 0.0f,
        0.0f, -1.0f, 0.0f, 0.0f,
        0.0f,  0.0f, nearP / (farP - nearP), -1.0f,
        0.0f,  0.0f, (nearP * farP) / (farP - nearP), 0.0f
    };
    float clipToViewVk[16]{};
    invertMat4(viewToClipVk, clipToViewVk);
    // Lateral +1.0m camera pan between frames in VK clip space
    float viewToPrev[16]{};
    std::memcpy(viewToPrev, viewToClipVk, sizeof(viewToPrev));
    viewToPrev[12] = 1.0f; // translate X by +1.0 in clip space
    // clipToPrevClipVk = viewToPrev * clipToViewVk
    float clipToPrevClipVk[16]{};
    for (int c = 0; c < 4; ++c) {
        for (int r = 0; r < 4; ++r) {
            clipToPrevClipVk[c * 4 + r] =
                viewToPrev[0 * 4 + r] * clipToViewVk[c * 4 + 0] +
                viewToPrev[1 * 4 + r] * clipToViewVk[c * 4 + 1] +
                viewToPrev[2 * 4 + r] * clipToViewVk[c * 4 + 2] +
                viewToPrev[3 * 4 + r] * clipToViewVk[c * 4 + 3];
        }
    }

    PreTonemapHelper pth;
    SharedTexture* outAlb = nullptr;
    SharedTexture* outSpec = nullptr;
    SharedTexture* outNorm = nullptr;
    SharedTexture* outRough = nullptr;
    SharedTexture* outHitDist = nullptr;
    SharedTexture* outSpecMvec = nullptr;
    const bool guideOk = ngxWorker().run([&]() -> bool {
        if (!ctx.beginCommands(false)) return false;
        if (!pth.completeGuides(ctx, ctx.cmdBuf, W, H, albTex, depthTex, &mvecTex,
                                &albTex, &normTex, &matTex, &specGuideTex, true,
                                true, false, true, nearP, farP,
                                identity, clipToViewVk, viewToClipVk, clipToPrevClipVk,
                                outAlb, outSpec, outNorm, outRough, outHitDist, outSpecMvec, err)) {
            ctx.endAndSubmitCommands(false, true);
            return false;
        }
        return ctx.endAndSubmitCommands(false, true);
    });
    if (!guideOk || !outHitDist || !outSpecMvec) {
        std::fprintf(stderr, "FAIL: completeGuides failed: %s\n", err.c_str());
        return 1;
    }

    std::vector<uint16_t> hitDistRead(N, 0u);
    std::vector<uint16_t> specMvRead(N * 2u, 0u);
    readbackTexture(ctx, staging, *outHitDist, hitDistRead.data(), hitDistRead.size() * sizeof(uint16_t));
    readbackTexture(ctx, staging, *outSpecMvec, specMvRead.data(), specMvRead.size() * sizeof(uint16_t));

    // Pixel (0,0) has specHitDist == 0 -> specMv MUST match surfMv=(0.05, -0.02)
    const float hd0 = halfToFloat(hitDistRead[0]);
    const float mvx0 = halfToFloat(specMvRead[0]);
    const float mvy0 = halfToFloat(specMvRead[1]);
    if (std::abs(hd0) > 1e-4f || std::abs(mvx0 - 0.05f) > 1e-3f || std::abs(mvy0 + 0.02f) > 1e-3f) {
        std::fprintf(stderr, "FAIL: t_refl=0 guide mismatch hd=%f mv=(%f,%f)\n", hd0, mvx0, mvy0);
        return 1;
    }
    // Center pixel (8,8) has specHitDist == 20.0 -> specMv.x MUST differ significantly from 0.05 due to +1.0m parallax
    const uint32_t ci = 8u * W + 8u;
    const float hdC = halfToFloat(hitDistRead[ci]);
    const float mvxC = halfToFloat(specMvRead[ci * 2u + 0]);
    if (std::abs(hdC - 20.0f) > 0.2f || std::abs(mvxC - 0.05f) < 0.05f) {
        std::fprintf(stderr, "FAIL: parallax specMv check hd=%f mvx=%f\n", hdC, mvxC);
        return 1;
    }

    std::printf("PASS: test_rt_reflections (HW RT cutout + dynamic BLAS + SpecularMvec parallax ok: hd=%.1f mvx=%.3f->%.3f)\n",
                hdC, mvx0, mvxC);

    ngxWorker().run([&]() {
        pth.destroy(ctx);
        rtEngine.destroyVk(ctx);
    });
    rtEngine.destroyGl(ctx);
    staging.destroy(ctx);
    ctx.destroySharedTexture(mvecTex);
    ctx.destroySharedTexture(specGuideTex);
    ctx.destroySharedTexture(depthTex);
    ctx.destroySharedTexture(normTex);
    ctx.destroySharedTexture(matTex);
    ctx.destroySharedTexture(albTex);
    ctx.destroySharedTexture(atlasTex);
    ctx.destroySharedTexture(outDirTex);
    ctx.destroySharedTexture(outDataTex);
    ctx.destroySharedBuffer(ctrlBuf);
    ctx.destroySharedBuffer(geomBuf);
    ctx.destroySharedBuffer(attrBuf);
    ctx.shutdown();
    ngxWorker().shutdown();
    return 0;
}
