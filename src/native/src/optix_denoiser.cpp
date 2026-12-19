#include "optix_denoiser.hpp"

#include "native_log.hpp"
#include "ngx_worker.hpp"
#include "optix_prep_spv.h"
#include "optix_unpack_spv.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <filesystem>
#include <unistd.h>

namespace linrtx {
namespace {

// ============================================================================
// Minimal Dynamic CUDA Driver API (LP64 Linux x86_64)
// ============================================================================
using CUresult = int;
using CUdevice = int;
using CUcontext = void*;
using CUstream = void*;
using CUdeviceptr = uint64_t;
using CUexternalMemory = void*;
using CUexternalSemaphore = void*;

constexpr CUresult kCudaSuccess = 0;
constexpr uint32_t kCuExtMemOpaqueFd = 1;
constexpr uint32_t kCudaExtMemDedicated = 0x1;
constexpr uint32_t kCuExtSemOpaqueFd = 1;

struct CUuuid {
    char bytes[16];
};

struct CudaExtMemHandleDesc {
    uint32_t type;
    union {
        int fd;
        struct {
            void* handle;
            const void* name;
        } win32;
        const void* nvSciBufObject;
    } handle;
    uint64_t size;
    uint32_t flags;
    uint32_t reserved[16];
};
static_assert(sizeof(CudaExtMemHandleDesc) == 104);

struct CudaExtMemBufferDesc {
    uint64_t offset;
    uint64_t size;
    uint32_t flags;
    uint32_t reserved[16];
};
static_assert(sizeof(CudaExtMemBufferDesc) == 88);

struct CudaExtSemHandleDesc {
    uint32_t type;
    union {
        int fd;
        struct {
            void* handle;
            const void* name;
        } win32;
        const void* nvSciSyncObj;
    } handle;
    uint32_t flags;
    uint32_t reserved[16];
};
static_assert(sizeof(CudaExtSemHandleDesc) == 96);

struct CudaExtSemSignalParams {
    struct {
        struct {
            uint64_t value;
        } fence;
        union {
            void* fence;
            uint64_t reserved;
        } nvSciSync;
        struct {
            uint64_t key;
            uint32_t timeoutMs;
        } keyedMutex;
        uint32_t reserved[10];
    } params;
    uint32_t flags;
    uint32_t reserved[16];
};
static_assert(sizeof(CudaExtSemSignalParams) == 144);
using CudaExtSemWaitParams = CudaExtSemSignalParams;

// ============================================================================
// Minimal Dynamic OptiX 8.0 ABI 87 Types & Function Table
// ============================================================================
constexpr int kOptixAbiVersion = 87;

using OptixResult = int;
using OptixDeviceContext = void*;
using OptixDenoiserHandle = void*;
constexpr OptixResult kOptixSuccess = 0;

using OptixLogCallback = void (*)(unsigned int level, const char* tag, const char* message, void* cbdata);

enum OptixPixelFormat : uint32_t {
    OPTIX_PIXEL_FORMAT_HALF1 = 0x220a,
    OPTIX_PIXEL_FORMAT_HALF2 = 0x2207,
    OPTIX_PIXEL_FORMAT_HALF4 = 0x2202,
    OPTIX_PIXEL_FORMAT_FLOAT1 = 0x220b,
    OPTIX_PIXEL_FORMAT_INTERNAL_GUIDE_LAYER = 0x2209
};

enum OptixDenoiserModelKind : uint32_t {
    OPTIX_DENOISER_MODEL_KIND_AOV = 0x2324,
    OPTIX_DENOISER_MODEL_KIND_TEMPORAL_AOV = 0x2326
};

enum OptixDenoiserAlphaMode : uint32_t {
    OPTIX_DENOISER_ALPHA_MODE_COPY = 0,
    OPTIX_DENOISER_ALPHA_MODE_DENOISE = 1
};

enum OptixDenoiserAOVType : uint32_t {
    OPTIX_DENOISER_AOV_TYPE_NONE = 0,
    OPTIX_DENOISER_AOV_TYPE_BEAUTY = 0x7000
};

struct OptixDeviceContextOptions {
    OptixLogCallback logCallbackFunction;
    void* logCallbackData;
    int logCallbackLevel;
    uint32_t validationMode;
};

struct OptixImage2D {
    CUdeviceptr data;
    unsigned int width;
    unsigned int height;
    unsigned int rowStrideInBytes;
    unsigned int pixelStrideInBytes;
    OptixPixelFormat format;
};

struct OptixDenoiserOptions {
    unsigned int guideAlbedo;
    unsigned int guideNormal;
    OptixDenoiserAlphaMode denoiseAlpha;
};

struct OptixDenoiserGuideLayer {
    OptixImage2D albedo;
    OptixImage2D normal;
    OptixImage2D flow;
    OptixImage2D previousOutputInternalGuideLayer;
    OptixImage2D outputInternalGuideLayer;
    OptixImage2D flowTrustworthiness;
};

struct OptixDenoiserLayer {
    OptixImage2D input;
    OptixImage2D previousOutput;
    OptixImage2D output;
    OptixDenoiserAOVType type;
};

struct OptixDenoiserParams {
    CUdeviceptr hdrIntensity;
    float blendFactor;
    CUdeviceptr hdrAverageColor;
    unsigned int temporalModeUsePreviousLayers;
};

struct OptixDenoiserSizes {
    size_t stateSizeInBytes;
    size_t withOverlapScratchSizeInBytes;
    size_t withoutOverlapScratchSizeInBytes;
    unsigned int overlapWindowSizeInPixels;
    size_t computeAverageColorSizeInBytes;
    size_t computeIntensitySizeInBytes;
    size_t internalGuideLayerPixelSizeInBytes;
};

struct OptixFunctionTableAbi87 {
    const char* (*optixGetErrorName)(OptixResult result);
    const char* (*optixGetErrorString)(OptixResult result);
    OptixResult (*optixDeviceContextCreate)(CUcontext fromContext, const OptixDeviceContextOptions* options, OptixDeviceContext* context);
    OptixResult (*optixDeviceContextDestroy)(OptixDeviceContext context);
    OptixResult (*optixDeviceContextGetProperty)(OptixDeviceContext context, uint32_t property, void* value, size_t sizeInBytes);
    OptixResult (*optixDeviceContextSetLogCallback)(OptixDeviceContext context, OptixLogCallback callbackFunction, void* callbackData, unsigned int callbackLevel);
    void* reserved[34]; // slots 6..39 (cache, modules, pipelines, accels, micromaps, launch)
    OptixResult (*optixDenoiserCreate)(OptixDeviceContext context, OptixDenoiserModelKind modelKind, const OptixDenoiserOptions* options, OptixDenoiserHandle* returnHandle);
    OptixResult (*optixDenoiserDestroy)(OptixDenoiserHandle handle);
    OptixResult (*optixDenoiserComputeMemoryResources)(OptixDenoiserHandle handle, unsigned int maximumInputWidth, unsigned int maximumInputHeight, OptixDenoiserSizes* returnSizes);
    OptixResult (*optixDenoiserSetup)(OptixDenoiserHandle denoiser, CUstream stream, unsigned int inputWidth, unsigned int inputHeight, CUdeviceptr state, size_t stateSizeInBytes, CUdeviceptr scratch, size_t scratchSizeInBytes);
    OptixResult (*optixDenoiserInvoke)(OptixDenoiserHandle denoiser, CUstream stream, const OptixDenoiserParams* params, CUdeviceptr denoiserState, size_t denoiserStateSizeInBytes, const OptixDenoiserGuideLayer* guideLayer, const OptixDenoiserLayer* layers, unsigned int numLayers, unsigned int inputOffsetX, unsigned int inputOffsetY, CUdeviceptr scratch, size_t scratchSizeInBytes);
    OptixResult (*optixDenoiserComputeIntensity)(OptixDenoiserHandle handle, CUstream stream, const OptixImage2D* inputImage, CUdeviceptr outputIntensity, CUdeviceptr scratch, size_t scratchSizeInBytes);
    OptixResult (*optixDenoiserComputeAverageColor)(OptixDenoiserHandle handle, CUstream stream, const OptixImage2D* inputImage, CUdeviceptr outputAverageColor, CUdeviceptr scratch, size_t scratchSizeInBytes);
    OptixResult (*optixDenoiserCreateWithUserModel)(OptixDeviceContext context, const void* data, size_t dataSizeInBytes, OptixDenoiserHandle* returnHandle);
};
static_assert(sizeof(OptixFunctionTableAbi87) == 48u * sizeof(void*));

// ============================================================================
// Push Constants & Helpers
// ============================================================================
struct alignas(16) OptixPrepPush {
    uint32_t width;
    uint32_t height;
    uint32_t flipColorY;
    uint32_t inputIsSrgb;
    uint32_t hasAlbedo;
    uint32_t hasNormals;
    uint32_t hasMaterial;
    uint32_t normalsAreWorld;
    uint32_t normalsPacked01;
    uint32_t reverseZ;
    uint32_t depthIsTopLeft;
    uint32_t hasPrevGeo;
    uint32_t flowTrustEnabled;
    uint32_t writeGuides;
    uint32_t pad1;
    uint32_t pad2;
    float nearPlane;
    float farPlane;
    float jitterDeltaX;
    float jitterDeltaY;
    float viewRow0[4];
    float viewRow1[4];
    float viewRow2[4];
};
static_assert(sizeof(OptixPrepPush) == 128);

struct alignas(16) OptixUnpackPush {
    uint32_t width;
    uint32_t height;
    uint32_t outputIsSrgb;
    uint32_t pad0;
};
static_assert(sizeof(OptixUnpackPush) == 16);

void optixLogCallback(unsigned int level, const char* tag, const char* message, void*) {
    if (level <= 3u) {
        logNative("OptiX[lvl=%u %s]: %s", level, tag ? tag : "?", message ? message : "");
    }
}

template <typename Fn>
bool loadSym(void* lib, const char* primary, const char* fallback, Fn& out) {
    void* sym = dlsym(lib, primary);
    if (!sym && fallback) {
        sym = dlsym(lib, fallback);
    }
    out = reinterpret_cast<Fn>(sym);
    return out != nullptr;
}

void* openOptixLibrary() {
    namespace fs = std::filesystem;

    // On standard Linux hosts, libnvoptix finds /usr/share/nvidia/nvoptix.bin directly.
    if (access("/usr/share/nvidia/nvoptix.bin", R_OK) == 0) {
        return dlopen("libnvoptix.so.1", RTLD_LAZY);
    }

    // Flatpak's org.freedesktop.Platform.GL.nvidia splits lib/libnvoptix.so.1 and
    // share/nvidia/nvoptix.bin while exposing no /usr/share/nvidia mount. Because
    // libnvoptix locates nvoptix.bin via dirname(dladdr(self).dli_fname) + "/nvoptix.bin",
    // co-locating symlinks in a writable runtime directory lets optixDenoiserCreate load it.
    std::error_code ec;
    const fs::path glRoot("/usr/lib/x86_64-linux-gnu/GL");
    if (fs::is_directory(glRoot, ec)) {
        fs::path extDir;
        fs::path fallbackDir;
        for (const auto& entry : fs::directory_iterator(glRoot, ec)) {
            if (!entry.is_directory(ec)) continue;
            const std::string name = entry.path().filename().string();
            const fs::path candLib = entry.path() / "lib" / "libnvoptix.so.1";
            const fs::path candBin = entry.path() / "share" / "nvidia" / "nvoptix.bin";
            const fs::path colocated = entry.path() / "lib" / "nvoptix.bin";
            if (access(candLib.c_str(), R_OK) == 0 &&
                access(candBin.c_str(), R_OK) == 0 &&
                access(colocated.c_str(), R_OK) != 0) {
                if (name.rfind("nvidia-", 0) == 0) {
                    extDir = entry.path();
                    break;
                }
                if (name == "default" && fallbackDir.empty()) {
                    fallbackDir = entry.path();
                }
            }
        }
        if (extDir.empty()) extDir = fallbackDir;

        if (!extDir.empty()) {
            const char* xdg = std::getenv("XDG_RUNTIME_DIR");
            fs::path base = (xdg && *xdg && access(xdg, W_OK | X_OK) == 0) ? fs::path(xdg) : fs::path("/tmp");
            fs::path stageDir = base / ("linrtx-optix-" + std::to_string(static_cast<unsigned long>(geteuid())));
            fs::create_directories(stageDir, ec);
            if (!ec) {
                const fs::path linkLib = stageDir / "libnvoptix.so.1";
                const fs::path linkBin = stageDir / "nvoptix.bin";
                fs::remove(linkLib, ec);
                fs::remove(linkBin, ec);
                fs::create_symlink(extDir / "lib" / "libnvoptix.so.1", linkLib, ec);
                std::error_code ec2;
                fs::create_symlink(extDir / "share" / "nvidia" / "nvoptix.bin", linkBin, ec2);
                if (!ec && !ec2) {
                    logNative("optixDenoiser.init: Flatpak NVIDIA GL layout detected; staging libnvoptix.so.1 + nvoptix.bin in %s",
                              stageDir.c_str());
                    if (void* lib = dlopen(linkLib.c_str(), RTLD_LAZY)) {
                        return lib;
                    }
                }
            }
        }
    }

    return dlopen("libnvoptix.so.1", RTLD_LAZY);
}

} // namespace

struct OptixDenoiser::DynApi {
    CUresult (*cuInit)(unsigned int Flags) = nullptr;
    CUresult (*cuDriverGetVersion)(int* driverVersion) = nullptr;
    CUresult (*cuDeviceGetCount)(int* count) = nullptr;
    CUresult (*cuDeviceGet)(CUdevice* device, int ordinal) = nullptr;
    CUresult (*cuDeviceGetUuid)(CUuuid* uuid, CUdevice dev) = nullptr;
    CUresult (*cuDevicePrimaryCtxRetain)(CUcontext* pctx, CUdevice dev) = nullptr;
    CUresult (*cuDevicePrimaryCtxRelease)(CUdevice dev) = nullptr;
    CUresult (*cuCtxPushCurrent)(CUcontext ctx) = nullptr;
    CUresult (*cuCtxPopCurrent)(CUcontext* pctx) = nullptr;
    CUresult (*cuStreamCreate)(CUstream* phStream, unsigned int Flags) = nullptr;
    CUresult (*cuStreamDestroy)(CUstream hStream) = nullptr;
    CUresult (*cuStreamSynchronize)(CUstream hStream) = nullptr;
    CUresult (*cuMemAlloc)(CUdeviceptr* dptr, size_t bytesize) = nullptr;
    CUresult (*cuMemFree)(CUdeviceptr dptr) = nullptr;
    CUresult (*cuMemsetD8)(CUdeviceptr dstDevice, unsigned char uc, size_t N) = nullptr;
    CUresult (*cuMemsetD8Async)(CUdeviceptr dstDevice, unsigned char uc, size_t N, CUstream hStream) = nullptr;
    CUresult (*cuImportExternalMemory)(CUexternalMemory* extMemOut, const CudaExtMemHandleDesc* memHandleDesc) = nullptr;
    CUresult (*cuExternalMemoryGetMappedBuffer)(CUdeviceptr* devPtr, CUexternalMemory extMem, const CudaExtMemBufferDesc* bufferDesc) = nullptr;
    CUresult (*cuDestroyExternalMemory)(CUexternalMemory extMem) = nullptr;
    CUresult (*cuImportExternalSemaphore)(CUexternalSemaphore* extSemOut, const CudaExtSemHandleDesc* semHandleDesc) = nullptr;
    CUresult (*cuSignalExternalSemaphoresAsync)(const CUexternalSemaphore* extSemArray, const CudaExtSemSignalParams* paramsArray, unsigned int numExtSems, CUstream stream) = nullptr;
    CUresult (*cuWaitExternalSemaphoresAsync)(const CUexternalSemaphore* extSemArray, const CudaExtSemWaitParams* paramsArray, unsigned int numExtSems, CUstream stream) = nullptr;
    CUresult (*cuDestroyExternalSemaphore)(CUexternalSemaphore extSem) = nullptr;
    CUresult (*cuGetErrorName)(CUresult error, const char** pStr) = nullptr;
    CUresult (*cuGetErrorString)(CUresult error, const char** pStr) = nullptr;

    OptixResult (*optixQueryFunctionTable)(int abiId, unsigned int numOptions, void* optionKeys, const void** optionValues, void* functionTable, size_t sizeOfTable) = nullptr;
    OptixFunctionTableAbi87 optix{};

    bool loadCuda(void* lib) {
        return loadSym(lib, "cuInit", nullptr, cuInit) &&
               loadSym(lib, "cuDriverGetVersion", nullptr, cuDriverGetVersion) &&
               loadSym(lib, "cuDeviceGetCount", nullptr, cuDeviceGetCount) &&
               loadSym(lib, "cuDeviceGet", nullptr, cuDeviceGet) &&
               loadSym(lib, "cuDeviceGetUuid_v2", "cuDeviceGetUuid", cuDeviceGetUuid) &&
               loadSym(lib, "cuDevicePrimaryCtxRetain", nullptr, cuDevicePrimaryCtxRetain) &&
               loadSym(lib, "cuDevicePrimaryCtxRelease_v2", "cuDevicePrimaryCtxRelease", cuDevicePrimaryCtxRelease) &&
               loadSym(lib, "cuCtxPushCurrent_v2", "cuCtxPushCurrent", cuCtxPushCurrent) &&
               loadSym(lib, "cuCtxPopCurrent_v2", "cuCtxPopCurrent", cuCtxPopCurrent) &&
               loadSym(lib, "cuStreamCreate", nullptr, cuStreamCreate) &&
               loadSym(lib, "cuStreamDestroy_v2", "cuStreamDestroy", cuStreamDestroy) &&
               loadSym(lib, "cuStreamSynchronize", nullptr, cuStreamSynchronize) &&
               loadSym(lib, "cuMemAlloc_v2", "cuMemAlloc", cuMemAlloc) &&
               loadSym(lib, "cuMemFree_v2", "cuMemFree", cuMemFree) &&
               loadSym(lib, "cuMemsetD8_v2", "cuMemsetD8", cuMemsetD8) &&
               loadSym(lib, "cuMemsetD8Async", nullptr, cuMemsetD8Async) &&
               loadSym(lib, "cuImportExternalMemory", nullptr, cuImportExternalMemory) &&
               loadSym(lib, "cuExternalMemoryGetMappedBuffer", nullptr, cuExternalMemoryGetMappedBuffer) &&
               loadSym(lib, "cuDestroyExternalMemory", nullptr, cuDestroyExternalMemory) &&
               loadSym(lib, "cuImportExternalSemaphore", nullptr, cuImportExternalSemaphore) &&
               loadSym(lib, "cuSignalExternalSemaphoresAsync", nullptr, cuSignalExternalSemaphoresAsync) &&
               loadSym(lib, "cuWaitExternalSemaphoresAsync", nullptr, cuWaitExternalSemaphoresAsync) &&
               loadSym(lib, "cuDestroyExternalSemaphore", nullptr, cuDestroyExternalSemaphore) &&
               loadSym(lib, "cuGetErrorName", nullptr, cuGetErrorName) &&
               loadSym(lib, "cuGetErrorString", nullptr, cuGetErrorString);
    }

    std::string cudaErrStr(CUresult rc) const {
        const char* name = nullptr;
        const char* desc = nullptr;
        if (cuGetErrorName) cuGetErrorName(rc, &name);
        if (cuGetErrorString) cuGetErrorString(rc, &desc);
        char buf[192];
        std::snprintf(buf, sizeof(buf), "%s (%d): %s",
                      name ? name : "CUDA_ERROR", rc, desc ? desc : "unknown");
        return buf;
    }

    struct ScopedCtx {
        const DynApi* api = nullptr;
        bool pushed = false;
        ScopedCtx(const DynApi* a, CUcontext ctx) : api(a) {
            if (api && ctx && api->cuCtxPushCurrent && api->cuCtxPushCurrent(ctx) == kCudaSuccess) {
                pushed = true;
            }
        }
        ~ScopedCtx() {
            if (pushed && api && api->cuCtxPopCurrent) {
                CUcontext dummy = nullptr;
                api->cuCtxPopCurrent(&dummy);
            }
        }
        bool ok() const { return pushed; }
    };

    std::string optixErrStr(OptixResult rc) const {
        const char* name = optix.optixGetErrorName ? optix.optixGetErrorName(rc) : nullptr;
        const char* desc = optix.optixGetErrorString ? optix.optixGetErrorString(rc) : nullptr;
        char buf[192];
        std::snprintf(buf, sizeof(buf), "%s (%d): %s",
                      name ? name : "OPTIX_ERROR", rc, desc ? desc : "unknown");
        return buf;
    }
};

bool OptixDenoiser::init(VkNgxContext& ctx) {
    destroy(ctx);
    if (!ctx.vkReady || !ctx.pfnGetMemoryFdKHR || !ctx.pfnGetSemaphoreFdKHR || ctx.pciVendorId != 0x10DE) {
        versionStr_ = "Unavailable";
        return false;
    }

    return ngxWorker().run([&]() -> bool {
        api_ = new DynApi();

        cudaLib_ = dlopen("libcuda.so.1", RTLD_LAZY);
        if (!cudaLib_ || !api_->loadCuda(cudaLib_)) {
            logNative("optixDenoiser.init: libcuda.so.1 unavailable or missing symbols");
            destroy(ctx);
            return false;
        }

        optixLib_ = openOptixLibrary();
        if (!optixLib_) {
            logNative("optixDenoiser.init: libnvoptix.so.1 unavailable (%s)", dlerror() ? dlerror() : "");
            destroy(ctx);
            return false;
        }
        if (!loadSym(optixLib_, "optixQueryFunctionTable", nullptr, api_->optixQueryFunctionTable)) {
            logNative("optixDenoiser.init: missing optixQueryFunctionTable");
            destroy(ctx);
            return false;
        }

        OptixResult optRc = api_->optixQueryFunctionTable(
            kOptixAbiVersion, 0u, nullptr, nullptr, &api_->optix, sizeof(api_->optix));
        if (optRc != kOptixSuccess) {
            logNative("optixDenoiser.init: optixQueryFunctionTable(ABI=%d) failed rc=%d", kOptixAbiVersion, optRc);
            destroy(ctx);
            return false;
        }

        CUresult cuRc = api_->cuInit(0u);
        if (cuRc != kCudaSuccess) {
            logNative("optixDenoiser.init: cuInit failed: %s", api_->cudaErrStr(cuRc).c_str());
            destroy(ctx);
            return false;
        }

        int drvVer = 0;
        if (api_->cuDriverGetVersion(&drvVer) != kCudaSuccess) {
            drvVer = 0;
        }

        int devCount = 0;
        if (api_->cuDeviceGetCount(&devCount) != kCudaSuccess || devCount <= 0) {
            logNative("optixDenoiser.init: no CUDA devices available");
            destroy(ctx);
            return false;
        }

        int matchedDev = -1;
        for (int i = 0; i < devCount; ++i) {
            CUdevice dev = -1;
            if (api_->cuDeviceGet(&dev, i) != kCudaSuccess) continue;
            CUuuid cuUuid{};
            if (api_->cuDeviceGetUuid(&cuUuid, dev) != kCudaSuccess) continue;
            if (!ctx.hasVkDeviceUuid || std::memcmp(cuUuid.bytes, ctx.vkDeviceUuid.data(), 16) == 0) {
                matchedDev = dev;
                break;
            }
        }
        if (matchedDev < 0) {
            CUdevice dev0 = -1;
            if (api_->cuDeviceGet(&dev0, 0) == kCudaSuccess) {
                matchedDev = dev0;
            }
        }
        if (matchedDev < 0) {
            logNative("optixDenoiser.init: failed to match Vulkan GPU UUID to CUDA device");
            destroy(ctx);
            return false;
        }
        cuDev_ = matchedDev;

        CUcontext retained = nullptr;
        cuRc = api_->cuDevicePrimaryCtxRetain(&retained, cuDev_);
        if (cuRc != kCudaSuccess || !retained) {
            logNative("optixDenoiser.init: cuDevicePrimaryCtxRetain failed: %s", api_->cudaErrStr(cuRc).c_str());
            cuDev_ = -1;
            destroy(ctx);
            return false;
        }
        cuCtx_ = retained;

        DynApi::ScopedCtx scope(api_, cuCtx_);
        if (!scope.ok()) {
            logNative("optixDenoiser.init: cuCtxPushCurrent failed");
            destroy(ctx);
            return false;
        }

        cuRc = api_->cuStreamCreate(&cuStream_, 1u /*CU_STREAM_NON_BLOCKING*/);
        if (cuRc != kCudaSuccess || !cuStream_) {
            logNative("optixDenoiser.init: cuStreamCreate failed: %s", api_->cudaErrStr(cuRc).c_str());
            destroy(ctx);
            return false;
        }

        OptixDeviceContextOptions ctxOpts{};
        ctxOpts.logCallbackFunction = optixLogCallback;
        ctxOpts.logCallbackData = nullptr;
        ctxOpts.logCallbackLevel = 3;
        ctxOpts.validationMode = 0;
        optRc = api_->optix.optixDeviceContextCreate(cuCtx_, &ctxOpts, &optixCtx_);
        if (optRc != kOptixSuccess || !optixCtx_) {
            logNative("optixDenoiser.init: optixDeviceContextCreate failed: %s", api_->optixErrStr(optRc).c_str());
            destroy(ctx);
            return false;
        }

        auto createExportedSem = [&](VkSemaphore& vkSem, CUexternalSemaphore& cuSem) -> bool {
            VkExportSemaphoreCreateInfo esci{};
            esci.sType = VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO;
            esci.handleTypes = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT;
            VkSemaphoreCreateInfo sci{};
            sci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
            sci.pNext = &esci;
            if (vkCreateSemaphore(ctx.device, &sci, nullptr, &vkSem) != VK_SUCCESS) {
                return false;
            }
            VkSemaphoreGetFdInfoKHR fgfi{};
            fgfi.sType = VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR;
            fgfi.semaphore = vkSem;
            fgfi.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT;
            int fd = -1;
            if (ctx.pfnGetSemaphoreFdKHR(ctx.device, &fgfi, &fd) != VK_SUCCESS || fd < 0) {
                return false;
            }
            CudaExtSemHandleDesc desc{};
            desc.type = kCuExtSemOpaqueFd;
            desc.handle.fd = fd;
            CUresult rc = api_->cuImportExternalSemaphore(&cuSem, &desc);
            if (rc != kCudaSuccess) {
                close(fd);
                logNative("optixDenoiser.init: cuImportExternalSemaphore failed: %s", api_->cudaErrStr(rc).c_str());
                return false;
            }
            return true;
        };

        if (!createExportedSem(vkToCudaSem_, vkToCudaCudaSem_) ||
            !createExportedSem(cudaToVkSem_, cudaToVkCudaSem_)) {
            destroy(ctx);
            return false;
        }

        VkCommandBufferAllocateInfo cbai{};
        cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        cbai.commandPool = ctx.cmdPool;
        cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cbai.commandBufferCount = 1;
        if (vkAllocateCommandBuffers(ctx.device, &cbai, &prepCmdBuf_) != VK_SUCCESS) {
            destroy(ctx);
            return false;
        }

        VkFenceCreateInfo fci{};
        fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        if (vkCreateFence(ctx.device, &fci, nullptr, &prepFence_) != VK_SUCCESS) {
            destroy(ctx);
            return false;
        }

        if (!prepPass_.initEx(ctx.device, kOptixPrepSpv, sizeof(kOptixPrepSpv), 7u, 1u, 5u, sizeof(OptixPrepPush)) ||
            !unpackPass_.initEx(ctx.device, kOptixUnpackSpv, sizeof(kOptixUnpackSpv), 0u, 1u, 1u, sizeof(OptixUnpackPush))) {
            logNative("optixDenoiser.init: failed to initialize Vulkan compute passes");
            destroy(ctx);
            return false;
        }

        if (!ctx.createSharedTexture(dummyTex_, 1u, 1u, VK_FORMAT_R8G8B8A8_UNORM,
                                     VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, 0, false)) {
            destroy(ctx);
            return false;
        }

        VkExternalMemoryBufferCreateInfo embci{};
        embci.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO;
        embci.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
        VkBufferCreateInfo bci{};
        bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bci.pNext = &embci;
        bci.size = 64;
        bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vkCreateBuffer(ctx.device, &bci, nullptr, &dummyVkBuf_) != VK_SUCCESS) {
            destroy(ctx);
            return false;
        }
        VkMemoryRequirements mreq{};
        vkGetBufferMemoryRequirements(ctx.device, dummyVkBuf_, &mreq);
        uint32_t mtype = ctx.findMemoryType(mreq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (mtype == UINT32_MAX) {
            destroy(ctx);
            return false;
        }
        VkMemoryAllocateInfo mai{};
        mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        mai.allocationSize = mreq.size;
        mai.memoryTypeIndex = mtype;
        if (vkAllocateMemory(ctx.device, &mai, nullptr, &dummyVkMem_) != VK_SUCCESS ||
            vkBindBufferMemory(ctx.device, dummyVkBuf_, dummyVkMem_, 0) != VK_SUCCESS) {
            destroy(ctx);
            return false;
        }

        char vbuf[64];
        if (drvVer > 0) {
            std::snprintf(vbuf, sizeof(vbuf), "OptiX 8+ AI (CUDA %d.%d)", drvVer / 1000, (drvVer % 1000) / 10);
        } else {
            std::snprintf(vbuf, sizeof(vbuf), "OptiX 8+ AI");
        }
        versionStr_ = vbuf;
        supported_ = true;
        logNative("optixDenoiser.init: READY dev=%d (%s)", cuDev_, versionStr_.c_str());
        return true;
    });
}

void OptixDenoiser::destroy(VkNgxContext& ctx) {
    if (ctx.device != VK_NULL_HANDLE) {
        if (prepFence_ != VK_NULL_HANDLE) {
            vkWaitForFences(ctx.device, 1, &prepFence_, VK_TRUE, UINT64_MAX);
        }
        ctx.waitGpuIdleFence();
    }

    if (api_ && cuCtx_) {
        DynApi::ScopedCtx scope(api_, cuCtx_);
        if (cuStream_ && api_->cuStreamSynchronize) {
            api_->cuStreamSynchronize(cuStream_);
        }
        for (HistoryBank& b : banks_) {
            destroyBank(ctx, b);
        }
        if (vkToCudaCudaSem_ && api_->cuDestroyExternalSemaphore) {
            api_->cuDestroyExternalSemaphore(vkToCudaCudaSem_);
        }
        if (cudaToVkCudaSem_ && api_->cuDestroyExternalSemaphore) {
            api_->cuDestroyExternalSemaphore(cudaToVkCudaSem_);
        }
        vkToCudaCudaSem_ = nullptr;
        cudaToVkCudaSem_ = nullptr;

        if (optixCtx_ && api_->optix.optixDeviceContextDestroy) {
            api_->optix.optixDeviceContextDestroy(optixCtx_);
        }
        optixCtx_ = nullptr;

        if (cuStream_ && api_->cuStreamDestroy) {
            api_->cuStreamDestroy(cuStream_);
        }
        cuStream_ = nullptr;
    } else {
        for (HistoryBank& b : banks_) {
            destroyBank(ctx, b);
        }
    }

    if (api_ && cuDev_ >= 0 && cuCtx_ && api_->cuDevicePrimaryCtxRelease) {
        api_->cuDevicePrimaryCtxRelease(cuDev_);
    }
    cuCtx_ = nullptr;
    cuDev_ = -1;

    if (ctx.device != VK_NULL_HANDLE) {
        prepPass_.destroy(ctx.device);
        unpackPass_.destroy(ctx.device);
        ctx.destroySharedTexture(dummyTex_);
        if (dummyVkBuf_ != VK_NULL_HANDLE) {
            vkDestroyBuffer(ctx.device, dummyVkBuf_, nullptr);
            dummyVkBuf_ = VK_NULL_HANDLE;
        }
        if (dummyVkMem_ != VK_NULL_HANDLE) {
            vkFreeMemory(ctx.device, dummyVkMem_, nullptr);
            dummyVkMem_ = VK_NULL_HANDLE;
        }
        if (vkToCudaSem_ != VK_NULL_HANDLE) {
            vkDestroySemaphore(ctx.device, vkToCudaSem_, nullptr);
            vkToCudaSem_ = VK_NULL_HANDLE;
        }
        if (cudaToVkSem_ != VK_NULL_HANDLE) {
            vkDestroySemaphore(ctx.device, cudaToVkSem_, nullptr);
            cudaToVkSem_ = VK_NULL_HANDLE;
        }
        if (prepFence_ != VK_NULL_HANDLE) {
            vkDestroyFence(ctx.device, prepFence_, nullptr);
            prepFence_ = VK_NULL_HANDLE;
        }
        if (prepCmdBuf_ != VK_NULL_HANDLE && ctx.cmdPool != VK_NULL_HANDLE) {
            vkFreeCommandBuffers(ctx.device, ctx.cmdPool, 1, &prepCmdBuf_);
            prepCmdBuf_ = VK_NULL_HANDLE;
        }
    }

    if (optixLib_) {
        dlclose(optixLib_);
        optixLib_ = nullptr;
    }
    if (cudaLib_) {
        dlclose(cudaLib_);
        cudaLib_ = nullptr;
    }
    delete api_;
    api_ = nullptr;
    supported_ = false;
}

void OptixDenoiser::resetHistory(uint32_t bankIndex) {
    if (bankIndex < 2u) {
        banks_[bankIndex].hasValidHistory = false;
        banks_[bankIndex].hasValidGeo = false;
        banks_[bankIndex].hasPrevJitter = false;
    }
}

bool OptixDenoiser::createInteropBuffer(VkNgxContext& ctx,
                                        size_t sizeBytes,
                                        InteropBuffer& outBuf,
                                        std::string& outError) {
    destroyInteropBuffer(ctx, outBuf);
    if (!api_ || !ctx.vkReady || !ctx.pfnGetMemoryFdKHR || sizeBytes == 0) {
        outError = "OptiX interop buffer preconditions missing";
        return false;
    }

    auto tryAlloc = [&](bool dedicated) -> bool {
        VkExternalMemoryBufferCreateInfo embci{};
        embci.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO;
        embci.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;

        VkBufferCreateInfo bci{};
        bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bci.pNext = &embci;
        bci.size = static_cast<VkDeviceSize>(sizeBytes);
        bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                    VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                    VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

        if (vkCreateBuffer(ctx.device, &bci, nullptr, &outBuf.vkBuf) != VK_SUCCESS) {
            outError = "vkCreateBuffer failed for OptiX interop buffer";
            return false;
        }

        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(ctx.device, outBuf.vkBuf, &req);
        uint32_t memType = ctx.findMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (memType == UINT32_MAX) {
            outError = "No DEVICE_LOCAL memory type for OptiX interop buffer";
            destroyInteropBuffer(ctx, outBuf);
            return false;
        }

        VkMemoryDedicatedAllocateInfo mdai{};
        mdai.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
        mdai.buffer = outBuf.vkBuf;

        VkExportMemoryAllocateInfo emai{};
        emai.sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO;
        emai.pNext = dedicated ? static_cast<void*>(&mdai) : nullptr;
        emai.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;

        VkMemoryAllocateInfo mai{};
        mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        mai.pNext = &emai;
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = memType;

        if (vkAllocateMemory(ctx.device, &mai, nullptr, &outBuf.vkMem) != VK_SUCCESS ||
            vkBindBufferMemory(ctx.device, outBuf.vkBuf, outBuf.vkMem, 0) != VK_SUCCESS) {
            outError = "vkAllocateMemory/BindBufferMemory failed for OptiX interop buffer";
            destroyInteropBuffer(ctx, outBuf);
            return false;
        }

        VkMemoryGetFdInfoKHR mgfi{};
        mgfi.sType = VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR;
        mgfi.memory = outBuf.vkMem;
        mgfi.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
        int fd = -1;
        if (ctx.pfnGetMemoryFdKHR(ctx.device, &mgfi, &fd) != VK_SUCCESS || fd < 0) {
            outError = "vkGetMemoryFdKHR failed for OptiX interop buffer";
            destroyInteropBuffer(ctx, outBuf);
            return false;
        }

        CudaExtMemHandleDesc hdesc{};
        hdesc.type = kCuExtMemOpaqueFd;
        hdesc.handle.fd = fd;
        hdesc.size = req.size;
        hdesc.flags = dedicated ? kCudaExtMemDedicated : 0u;
        CUresult cuRc = api_->cuImportExternalMemory(&outBuf.cuExtMem, &hdesc);
        if (cuRc != kCudaSuccess) {
            close(fd);
            outError = "cuImportExternalMemory failed: " + api_->cudaErrStr(cuRc);
            destroyInteropBuffer(ctx, outBuf);
            return false;
        }

        CudaExtMemBufferDesc bdesc{};
        bdesc.offset = 0;
        bdesc.size = static_cast<uint64_t>(sizeBytes);
        bdesc.flags = 0;
        CUdeviceptr ptr = 0;
        cuRc = api_->cuExternalMemoryGetMappedBuffer(&ptr, outBuf.cuExtMem, &bdesc);
        if (cuRc != kCudaSuccess || ptr == 0) {
            outError = "cuExternalMemoryGetMappedBuffer failed: " + api_->cudaErrStr(cuRc);
            destroyInteropBuffer(ctx, outBuf);
            return false;
        }

        outBuf.size = static_cast<VkDeviceSize>(sizeBytes);
        outBuf.cuPtr = ptr;
        return true;
    };

    if (tryAlloc(true)) {
        return true;
    }
    logNative("optixDenoiser: dedicated interop import failed (%s), retrying non-dedicated", outError.c_str());
    return tryAlloc(false);
}

void OptixDenoiser::destroyInteropBuffer(VkNgxContext& ctx, InteropBuffer& buf) {
    if (api_ && buf.cuExtMem && api_->cuDestroyExternalMemory) {
        api_->cuDestroyExternalMemory(buf.cuExtMem);
    }
    buf.cuExtMem = nullptr;
    buf.cuPtr = 0;
    buf.size = 0;
    if (ctx.device != VK_NULL_HANDLE) {
        if (buf.vkBuf != VK_NULL_HANDLE) vkDestroyBuffer(ctx.device, buf.vkBuf, nullptr);
        if (buf.vkMem != VK_NULL_HANDLE) vkFreeMemory(ctx.device, buf.vkMem, nullptr);
    }
    buf.vkBuf = VK_NULL_HANDLE;
    buf.vkMem = VK_NULL_HANDLE;
}

void OptixDenoiser::destroyBank(VkNgxContext& ctx, HistoryBank& bank) {
    if (api_ && bank.denoiser && api_->optix.optixDenoiserDestroy) {
        api_->optix.optixDenoiserDestroy(bank.denoiser);
    }
    bank.denoiser = nullptr;

    if (api_ && api_->cuMemFree) {
        if (bank.stateBuf) api_->cuMemFree(bank.stateBuf);
        if (bank.scratchBuf) api_->cuMemFree(bank.scratchBuf);
        if (bank.avgColorBuf) api_->cuMemFree(bank.avgColorBuf);
        if (bank.internalGuideBuf[0]) api_->cuMemFree(bank.internalGuideBuf[0]);
        if (bank.internalGuideBuf[1]) api_->cuMemFree(bank.internalGuideBuf[1]);
    }
    bank.stateBuf = 0;
    bank.stateSize = 0;
    bank.scratchBuf = 0;
    bank.scratchSize = 0;
    bank.avgColorBuf = 0;
    bank.internalGuideBuf[0] = 0;
    bank.internalGuideBuf[1] = 0;
    bank.internalGuideBytes = 0;
    bank.internalGuidePixelBytes = 0;

    destroyInteropBuffer(ctx, bank.beautyBuf);
    destroyInteropBuffer(ctx, bank.albedoBuf);
    destroyInteropBuffer(ctx, bank.normalBuf);
    destroyInteropBuffer(ctx, bank.flowBuf);
    destroyInteropBuffer(ctx, bank.flowTrustBuf);
    destroyInteropBuffer(ctx, bank.outBuf[0]);
    destroyInteropBuffer(ctx, bank.outBuf[1]);
    ctx.destroySharedTexture(bank.geoTex[0]);
    ctx.destroySharedTexture(bank.geoTex[1]);

    bank.width = 0;
    bank.height = 0;
    bank.hasValidHistory = false;
    bank.hasValidGeo = false;
    bank.hasPrevJitter = false;
}

bool OptixDenoiser::ensureBank(VkNgxContext& ctx, HistoryBank& bank, const Params& p, std::string& outError) {
    const bool needTrust = p.temporal && p.useFlowTrust;
    if (bank.denoiser &&
        bank.width == p.width &&
        bank.height == p.height &&
        bank.temporal == p.temporal &&
        bank.useGuides == p.useGuides &&
        bank.useFlowTrust == needTrust) {
        return true;
    }

    if (cuStream_ && api_->cuStreamSynchronize) {
        api_->cuStreamSynchronize(cuStream_);
    }
    if (ctx.device != VK_NULL_HANDLE) {
        if (prepFence_ != VK_NULL_HANDLE) {
            vkWaitForFences(ctx.device, 1, &prepFence_, VK_TRUE, UINT64_MAX);
        }
        ctx.waitGpuIdleFence();
    }
    destroyBank(ctx, bank);

    OptixDenoiserOptions opts{};
    // OptiX requires guideNormal == guideAlbedo when guideNormal is enabled (or both 0).
    opts.guideAlbedo = p.useGuides ? 1u : 0u;
    opts.guideNormal = p.useGuides ? 1u : 0u;
    opts.denoiseAlpha = OPTIX_DENOISER_ALPHA_MODE_COPY;

    const OptixDenoiserModelKind model =
        p.temporal ? OPTIX_DENOISER_MODEL_KIND_TEMPORAL_AOV : OPTIX_DENOISER_MODEL_KIND_AOV;

    OptixResult optRc = api_->optix.optixDenoiserCreate(optixCtx_, model, &opts, &bank.denoiser);
    if (optRc != kOptixSuccess || !bank.denoiser) {
        outError = "optixDenoiserCreate failed: " + api_->optixErrStr(optRc);
        destroyBank(ctx, bank);
        return false;
    }

    OptixDenoiserSizes sizes{};
    optRc = api_->optix.optixDenoiserComputeMemoryResources(bank.denoiser, p.width, p.height, &sizes);
    if (optRc != kOptixSuccess) {
        outError = "optixDenoiserComputeMemoryResources failed: " + api_->optixErrStr(optRc);
        destroyBank(ctx, bank);
        return false;
    }

    const size_t stateSize = std::max<size_t>(sizes.stateSizeInBytes, 64u);
    const size_t scratchSize = std::max({
        sizes.withoutOverlapScratchSizeInBytes,
        sizes.computeAverageColorSizeInBytes,
        sizes.computeIntensitySizeInBytes,
        size_t(4096u)
    });

    if (api_->cuMemAlloc(&bank.stateBuf, stateSize) != kCudaSuccess ||
        api_->cuMemAlloc(&bank.scratchBuf, scratchSize) != kCudaSuccess ||
        api_->cuMemAlloc(&bank.avgColorBuf, sizeof(float) * 4u) != kCudaSuccess) {
        outError = "cuMemAlloc failed for OptiX state/scratch buffers";
        destroyBank(ctx, bank);
        return false;
    }
    bank.stateSize = stateSize;
    bank.scratchSize = scratchSize;

    const size_t pxCount = static_cast<size_t>(p.width) * static_cast<size_t>(p.height);
    if (p.temporal && sizes.internalGuideLayerPixelSizeInBytes > 0) {
        bank.internalGuidePixelBytes = sizes.internalGuideLayerPixelSizeInBytes;
        bank.internalGuideBytes = pxCount * sizes.internalGuideLayerPixelSizeInBytes;
        if (api_->cuMemAlloc(&bank.internalGuideBuf[0], bank.internalGuideBytes) != kCudaSuccess ||
            api_->cuMemAlloc(&bank.internalGuideBuf[1], bank.internalGuideBytes) != kCudaSuccess ||
            api_->cuMemsetD8(bank.internalGuideBuf[0], 0, bank.internalGuideBytes) != kCudaSuccess ||
            api_->cuMemsetD8(bank.internalGuideBuf[1], 0, bank.internalGuideBytes) != kCudaSuccess) {
            outError = "cuMemAlloc failed for OptiX internal guide layers";
            destroyBank(ctx, bank);
            return false;
        }
    }

    const size_t half4Bytes = pxCount * 8u;
    const size_t half2Bytes = pxCount * 4u;
    const size_t float1Bytes = pxCount * 4u;

    if (!createInteropBuffer(ctx, half4Bytes, bank.beautyBuf, outError) ||
        !createInteropBuffer(ctx, half4Bytes, bank.outBuf[0], outError) ||
        !createInteropBuffer(ctx, half4Bytes, bank.outBuf[1], outError) ||
        !createInteropBuffer(ctx, half2Bytes, bank.flowBuf, outError)) {
        destroyBank(ctx, bank);
        return false;
    }
    if (p.useGuides) {
        if (!createInteropBuffer(ctx, half4Bytes, bank.albedoBuf, outError) ||
            !createInteropBuffer(ctx, half4Bytes, bank.normalBuf, outError)) {
            destroyBank(ctx, bank);
            return false;
        }
    }
    if (needTrust) {
        if (!createInteropBuffer(ctx, float1Bytes, bank.flowTrustBuf, outError)) {
            destroyBank(ctx, bank);
            return false;
        }
    }

    constexpr VkImageUsageFlags kGeoUsage =
        VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    if (!ctx.createSharedTexture(bank.geoTex[0], p.width, p.height, VK_FORMAT_R32G32B32A32_SFLOAT, kGeoUsage, 0, false) ||
        !ctx.createSharedTexture(bank.geoTex[1], p.width, p.height, VK_FORMAT_R32G32B32A32_SFLOAT, kGeoUsage, 0, false)) {
        outError = "Failed to allocate OptiX disocclusion geometry textures";
        destroyBank(ctx, bank);
        return false;
    }

    optRc = api_->optix.optixDenoiserSetup(
        bank.denoiser,
        cuStream_,
        p.width,
        p.height,
        bank.stateBuf,
        bank.stateSize,
        bank.scratchBuf,
        bank.scratchSize);
    if (optRc != kOptixSuccess) {
        outError = "optixDenoiserSetup failed: " + api_->optixErrStr(optRc);
        destroyBank(ctx, bank);
        return false;
    }

    bank.width = p.width;
    bank.height = p.height;
    bank.temporal = p.temporal;
    bank.useGuides = p.useGuides;
    bank.useFlowTrust = needTrust;
    bank.currIdx = 0;
    bank.lastOutIdx = 0;
    bank.geoIdx = 0;
    bank.hasValidHistory = false;
    bank.hasValidGeo = false;
    bank.hasPrevJitter = false;
    logNative("optixDenoiser: configured bank=%u %ux%u temporal=%d guides=%d trust=%d internalGuidePx=%zu",
              p.bankIndex, p.width, p.height, p.temporal ? 1 : 0, p.useGuides ? 1 : 0,
              needTrust ? 1 : 0, bank.internalGuidePixelBytes);
    return true;
}

bool OptixDenoiser::runPrepassAndDenoise(VkNgxContext& ctx,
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
                                         std::string& outError) {
    outReadyVkSem = VK_NULL_HANDLE;
    outConsumedWaitSem = false;
    if (!supported_ || !api_ || !cuCtx_ || !optixCtx_) {
        outError = "OptiX denoiser not initialized";
        return false;
    }
    if (params.width == 0 || params.height == 0 || params.bankIndex >= 2u) {
        outError = "Invalid OptiX denoiser dimensions or bank index";
        return false;
    }

    DynApi::ScopedCtx scope(api_, cuCtx_);
    if (!scope.ok()) {
        outError = "cuCtxPushCurrent failed";
        return false;
    }

    HistoryBank& bank = banks_[params.bankIndex];
    if (!ensureBank(ctx, bank, params, outError)) {
        return false;
    }
    if (params.resetHistory) {
        bank.hasValidHistory = false;
        bank.hasValidGeo = false;
        bank.hasPrevJitter = false;
    }

    // 1. Wait for any previous prepCmdBuf_ work and ensure main ctx frameFence is idle
    vkWaitForFences(ctx.device, 1, &prepFence_, VK_TRUE, UINT64_MAX);
    vkResetFences(ctx.device, 1, &prepFence_);
    vkResetCommandBuffer(prepCmdBuf_, 0);

    VkCommandBufferBeginInfo cbi{};
    cbi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    cbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vkBeginCommandBuffer(prepCmdBuf_, &cbi) != VK_SUCCESS) {
        outError = "vkBeginCommandBuffer failed for OptiX prep";
        return false;
    }

    const uint32_t currGeoIdx = bank.geoIdx;
    const uint32_t prevGeoIdx = currGeoIdx ^ 1u;
    SharedTexture& currGeo = bank.geoTex[currGeoIdx];
    SharedTexture& prevGeo = bank.geoTex[prevGeoIdx];

    if (dummyTex_.layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
        ctx.cmdBarrier(prepCmdBuf_, dummyTex_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                       0, VK_ACCESS_SHADER_READ_BIT,
                       VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    }
    if (prevGeo.layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
        ctx.cmdBarrier(prepCmdBuf_, prevGeo, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                       VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                       VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    }
    ctx.cmdBarrier(prepCmdBuf_, currGeo, VK_IMAGE_LAYOUT_GENERAL,
                   VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                   VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);

    auto barrierSrv = [&](SharedTexture& t) {
        ctx.cmdBarrier(prepCmdBuf_, t, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                       VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                       VK_ACCESS_SHADER_READ_BIT,
                       VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                       VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    };
    barrierSrv(colorIn);
    barrierSrv(depthIn);
    barrierSrv(mvecIn);
    if (albedoOpt && albedoOpt->valid()) barrierSrv(*albedoOpt);
    if (normalsOpt && normalsOpt->valid()) barrierSrv(*normalsOpt);
    if (materialOpt && materialOpt->valid()) barrierSrv(*materialOpt);

    OptixPrepPush pc{};
    pc.width = params.width;
    pc.height = params.height;
    pc.flipColorY = params.flipColorY ? 1u : 0u;
    pc.inputIsSrgb = params.inputIsSrgb ? 1u : 0u;
    pc.hasAlbedo = (albedoOpt && albedoOpt->valid()) ? 1u : 0u;
    pc.hasNormals = (normalsOpt && normalsOpt->valid()) ? 1u : 0u;
    pc.hasMaterial = (materialOpt && materialOpt->valid()) ? 1u : 0u;
    pc.normalsAreWorld = params.normalsAreWorld ? 1u : 0u;
    pc.normalsPacked01 = params.normalsPacked01 ? 1u : 0u;
    pc.reverseZ = params.reverseZ ? 1u : 0u;
    pc.depthIsTopLeft = params.depthIsTopLeft ? 1u : 0u;
    pc.hasPrevGeo = (bank.useFlowTrust && bank.hasValidGeo) ? 1u : 0u;
    pc.flowTrustEnabled = bank.useFlowTrust ? 1u : 0u;
    pc.writeGuides = bank.useGuides ? 1u : 0u;
    pc.nearPlane = params.nearPlane > 0.0f ? params.nearPlane : 0.05f;
    pc.farPlane = params.farPlane > pc.nearPlane ? params.farPlane : 256.0f;
    pc.jitterDeltaX = bank.hasPrevJitter ? (params.jitterX - bank.prevJitterX) : 0.0f;
    pc.jitterDeltaY = bank.hasPrevJitter ? (params.jitterY - bank.prevJitterY) : 0.0f;

    if (params.worldToView) {
        std::memcpy(pc.viewRow0, &params.worldToView[0], sizeof(float) * 4);
        std::memcpy(pc.viewRow1, &params.worldToView[4], sizeof(float) * 4);
        std::memcpy(pc.viewRow2, &params.worldToView[8], sizeof(float) * 4);
    } else {
        pc.viewRow0[0] = 1.0f;
        pc.viewRow1[1] = 1.0f;
        pc.viewRow2[2] = 1.0f;
    }

    const SharedTexture* samplers[7] = {
        &colorIn,
        &depthIn,
        &mvecIn,
        pc.hasAlbedo ? albedoOpt : &dummyTex_,
        pc.hasNormals ? normalsOpt : &dummyTex_,
        pc.hasMaterial ? materialOpt : &dummyTex_,
        &prevGeo
    };
    const SharedTexture* storages[1] = {&currGeo};
    const VkBuffer bufs[5] = {
        bank.beautyBuf.vkBuf,
        bank.useGuides ? bank.albedoBuf.vkBuf : dummyVkBuf_,
        bank.useGuides ? bank.normalBuf.vkBuf : dummyVkBuf_,
        bank.flowBuf.vkBuf,
        bank.useFlowTrust ? bank.flowTrustBuf.vkBuf : dummyVkBuf_
    };

    prepPass_.dispatchEx(prepCmdBuf_, ctx.device,
                         samplers, 7u,
                         storages, 1u,
                         bufs, 5u,
                         params.width, params.height,
                         &pc, sizeof(pc));

    // Flush Vulkan compute writes before signaling CUDA via external semaphore
    VkMemoryBarrier mb{};
    mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
    vkCmdPipelineBarrier(prepCmdBuf_,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                         0, 1, &mb, 0, nullptr, 0, nullptr);

    if (vkEndCommandBuffer(prepCmdBuf_) != VK_SUCCESS) {
        outError = "vkEndCommandBuffer failed for OptiX prep";
        return false;
    }

    VkSubmitInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &prepCmdBuf_;
    VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    if (waitGlSem != VK_NULL_HANDLE) {
        si.waitSemaphoreCount = 1;
        si.pWaitSemaphores = &waitGlSem;
        si.pWaitDstStageMask = &waitStage;
    }
    si.signalSemaphoreCount = 1;
    si.pSignalSemaphores = &vkToCudaSem_;

    if (vkQueueSubmit(ctx.graphicsQueue, 1, &si, prepFence_) != VK_SUCCESS) {
        outError = "vkQueueSubmit failed for OptiX prep";
        return false;
    }
    outConsumedWaitSem = (waitGlSem != VK_NULL_HANDLE);

    // 2. Wait on vkToCudaSem_ in CUDA, run OptiX denoiser, and ALWAYS signal cudaToVkSem_
    CudaExtSemWaitParams zeroWait{};
    CUresult cuRc = api_->cuWaitExternalSemaphoresAsync(&vkToCudaCudaSem_, &zeroWait, 1u, cuStream_);
    if (cuRc != kCudaSuccess) {
        outError = "cuWaitExternalSemaphoresAsync failed: " + api_->cudaErrStr(cuRc);
        vkWaitForFences(ctx.device, 1, &prepFence_, VK_TRUE, UINT64_MAX);
        return false;
    }

    const bool isFirstFrame = !bank.temporal || !bank.hasValidHistory;
    const uint32_t currHistIdx = bank.currIdx;
    const uint32_t prevHistIdx = currHistIdx ^ 1u;

    if (bank.temporal && isFirstFrame && bank.internalGuideBytes > 0 && bank.internalGuideBuf[prevHistIdx]) {
        api_->cuMemsetD8Async(bank.internalGuideBuf[prevHistIdx], 0, bank.internalGuideBytes, cuStream_);
    }

    auto makeHalf4Img = [&](uint64_t ptr) -> OptixImage2D {
        OptixImage2D img{};
        img.data = ptr;
        img.width = params.width;
        img.height = params.height;
        img.rowStrideInBytes = params.width * 8u;
        img.pixelStrideInBytes = 8u;
        img.format = OPTIX_PIXEL_FORMAT_HALF4;
        return img;
    };

    OptixDenoiserLayer layer{};
    layer.input = makeHalf4Img(bank.beautyBuf.cuPtr);
    layer.output = makeHalf4Img(bank.outBuf[currHistIdx].cuPtr);
    layer.previousOutput = bank.temporal
                               ? (isFirstFrame ? layer.input : makeHalf4Img(bank.outBuf[prevHistIdx].cuPtr))
                               : OptixImage2D{};
    layer.type = OPTIX_DENOISER_AOV_TYPE_BEAUTY;

    OptixDenoiserGuideLayer guide{};
    if (bank.useGuides) {
        guide.albedo = makeHalf4Img(bank.albedoBuf.cuPtr);
        guide.normal = makeHalf4Img(bank.normalBuf.cuPtr);
    }
    if (bank.temporal) {
        guide.flow.data = bank.flowBuf.cuPtr;
        guide.flow.width = params.width;
        guide.flow.height = params.height;
        guide.flow.rowStrideInBytes = params.width * 4u;
        guide.flow.pixelStrideInBytes = 4u;
        guide.flow.format = OPTIX_PIXEL_FORMAT_HALF2;

        if (bank.useFlowTrust) {
            guide.flowTrustworthiness.data = bank.flowTrustBuf.cuPtr;
            guide.flowTrustworthiness.width = params.width;
            guide.flowTrustworthiness.height = params.height;
            guide.flowTrustworthiness.rowStrideInBytes = params.width * 4u;
            guide.flowTrustworthiness.pixelStrideInBytes = 4u;
            guide.flowTrustworthiness.format = OPTIX_PIXEL_FORMAT_FLOAT1;
        }
        if (bank.internalGuideBytes > 0) {
            auto makeInternalImg = [&](uint64_t ptr) -> OptixImage2D {
                OptixImage2D img{};
                img.data = ptr;
                img.width = params.width;
                img.height = params.height;
                img.pixelStrideInBytes = static_cast<unsigned int>(bank.internalGuidePixelBytes);
                img.rowStrideInBytes = params.width * img.pixelStrideInBytes;
                img.format = OPTIX_PIXEL_FORMAT_INTERNAL_GUIDE_LAYER;
                return img;
            };
            guide.previousOutputInternalGuideLayer = makeInternalImg(bank.internalGuideBuf[prevHistIdx]);
            guide.outputInternalGuideLayer = makeInternalImg(bank.internalGuideBuf[currHistIdx]);
        }
    }

    OptixResult optRc = api_->optix.optixDenoiserComputeAverageColor(
        bank.denoiser,
        cuStream_,
        &layer.input,
        bank.avgColorBuf,
        bank.scratchBuf,
        bank.scratchSize);

    if (optRc == kOptixSuccess) {
        OptixDenoiserParams dParams{};
        dParams.hdrIntensity = 0;
        dParams.blendFactor = std::clamp(params.blendFactor, 0.0f, 1.0f);
        dParams.hdrAverageColor = bank.avgColorBuf;
        dParams.temporalModeUsePreviousLayers = (bank.temporal && !isFirstFrame) ? 1u : 0u;

        optRc = api_->optix.optixDenoiserInvoke(
            bank.denoiser,
            cuStream_,
            &dParams,
            bank.stateBuf,
            bank.stateSize,
            &guide,
            &layer,
            1u,
            0u,
            0u,
            bank.scratchBuf,
            bank.scratchSize);
    }

    CudaExtSemSignalParams zeroSig{};
    CUresult sigRc = api_->cuSignalExternalSemaphoresAsync(&cudaToVkCudaSem_, &zeroSig, 1u, cuStream_);

    if (optRc != kOptixSuccess || sigRc != kCudaSuccess) {
        outError = (optRc != kOptixSuccess)
                       ? ("optixDenoiserInvoke failed: " + api_->optixErrStr(optRc))
                       : ("cuSignalExternalSemaphoresAsync failed: " + api_->cudaErrStr(sigRc));
        api_->cuStreamSynchronize(cuStream_);
        if (sigRc == kCudaSuccess) {
            if (ctx.beginCommandsWithSemaphore(cudaToVkSem_)) {
                ctx.endAndSubmitCommands(false, true);
            }
        }
        return false;
    }

    bank.lastOutIdx = currHistIdx;
    bank.currIdx = currHistIdx ^ 1u;
    bank.hasValidHistory = true;
    bank.geoIdx = currGeoIdx ^ 1u;
    bank.hasValidGeo = true;
    bank.prevJitterX = params.jitterX;
    bank.prevJitterY = params.jitterY;
    bank.hasPrevJitter = true;

    outReadyVkSem = cudaToVkSem_;
    return true;
}

bool OptixDenoiser::recordUnpack(VkNgxContext& ctx,
                                 VkCommandBuffer cmd,
                                 uint32_t bankIndex,
                                 SharedTexture& colorOut,
                                 bool outputIsSrgb,
                                 std::string& outError) {
    if (!supported_ || bankIndex >= 2u) {
        outError = "OptiX denoiser unpack invalid state";
        return false;
    }
    const HistoryBank& bank = banks_[bankIndex];
    const InteropBuffer& outBuf = bank.outBuf[bank.lastOutIdx];
    if (outBuf.vkBuf == VK_NULL_HANDLE || !colorOut.valid() || bank.width == 0 || bank.height == 0) {
        outError = "OptiX output buffer not ready";
        return false;
    }

    VkMemoryBarrier mb{};
    mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd,
                         VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 1, &mb, 0, nullptr, 0, nullptr);

    ctx.cmdBarrier(cmd, colorOut, VK_IMAGE_LAYOUT_GENERAL,
                   VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT,
                   VK_ACCESS_SHADER_WRITE_BIT,
                   VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);

    OptixUnpackPush pc{};
    pc.width = bank.width;
    pc.height = bank.height;
    pc.outputIsSrgb = outputIsSrgb ? 1u : 0u;

    const SharedTexture* storages[1] = {&colorOut};
    const VkBuffer bufs[1] = {outBuf.vkBuf};
    unpackPass_.dispatchEx(cmd, ctx.device,
                           nullptr, 0u,
                           storages, 1u,
                           bufs, 1u,
                           bank.width, bank.height,
                           &pc, sizeof(pc));
    return true;
}

} // namespace linrtx
