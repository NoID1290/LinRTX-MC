#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#ifndef GLAPIENTRY
#define GLAPIENTRY
#endif

namespace linrtx {

using GLuint = uint32_t;
using GLint = int32_t;
using GLsizei = int32_t;
using GLenum = uint32_t;
using GLboolean = uint8_t;
using GLuint64 = uint64_t;
using GLubyte = uint8_t;
using GLintptr = std::ptrdiff_t;
using GLsizeiptr = std::ptrdiff_t;
using GLbitfield = uint32_t;
using GLsync = void*;

inline constexpr GLenum kGlDeviceUuidExt = 0x9597;
inline constexpr GLenum kGlHandleTypeOpaqueFdExt = 0x9586;
inline constexpr GLenum kGlDedicatedMemoryObjectExt = 0x9581;
inline constexpr GLenum kGlTexture2D = 0x0DE1;
inline constexpr GLenum kGlTextureWidth = 0x1000;
inline constexpr GLenum kGlTextureHeight = 0x1001;
inline constexpr GLenum kGlTextureInternalFormat = 0x1003;
inline constexpr GLenum kGlBufferSize = 0x8764;
inline constexpr GLenum kGlCopyReadBuffer = 0x8F36;
inline constexpr GLenum kGlCopyWriteBuffer = 0x8F37;
inline constexpr GLenum kGlShaderStorageBuffer = 0x90D2;
inline constexpr GLbitfield kGlShaderStorageBarrierBit = 0x00002000u;
inline constexpr GLbitfield kGlBufferUpdateBarrierBit = 0x00000200u;
inline constexpr GLbitfield kGlClientMappedBufferBarrierBit = 0x00004000u;
inline constexpr GLbitfield kGlMapReadBit = 0x0001u;
inline constexpr GLbitfield kGlMapPersistentBit = 0x0040u;
inline constexpr GLbitfield kGlMapCoherentBit = 0x0080u;
inline constexpr GLenum kGlSyncGpuCommandsComplete = 0x9117;
inline constexpr GLbitfield kGlSyncFlushCommandsBit = 0x00000001u;
inline constexpr GLenum kGlAlreadySignaled = 0x911A;
inline constexpr GLenum kGlTimeoutExpired = 0x911B;
inline constexpr GLenum kGlConditionSatisfied = 0x911C;
inline constexpr GLenum kGlRgba8 = 0x8058;
inline constexpr GLenum kGlRgba16 = 0x805B;
inline constexpr GLenum kGlSrgb8Alpha8 = 0x8C43;
inline constexpr GLenum kGlRgba16f = 0x881A;
inline constexpr GLenum kGlRgba32f = 0x8814;
inline constexpr GLenum kGlRgb10A2 = 0x8059;
inline constexpr GLenum kGlR32f = 0x822E;
inline constexpr GLenum kGlRg16f = 0x822F;
inline constexpr GLenum kGlLayoutGeneralExt = 0x958D;
inline constexpr GLenum kGlLayoutColorAttachmentExt = 0x958E;
inline constexpr GLenum kGlLayoutShaderReadOnlyExt = 0x9591;
inline constexpr GLenum kGlLayoutTransferSrcExt = 0x9592;
inline constexpr GLenum kGlLayoutTransferDstExt = 0x9593;
inline constexpr GLenum kGlRenderer = 0x1F01;
inline constexpr GLenum kGlVersion = 0x1F02;

struct GlDispatch {
    bool initialized = false;
    bool hasExtMemoryObjectFd = false;
    bool hasExtSemaphoreFd = false;
    bool hasCopyImage = false;
    bool hasBufferMemInterop = false;
    bool hasPersistentMap = false;

    void(GLAPIENTRY* pGetIntegerv)(GLenum, GLint*) = nullptr;
    const GLubyte*(GLAPIENTRY* pGetString)(GLenum) = nullptr;
    void(GLAPIENTRY* pGetUnsignedBytei_vEXT)(GLenum, GLuint, GLubyte*) = nullptr;
    void(GLAPIENTRY* pFlush)() = nullptr;
    void(GLAPIENTRY* pFinish)() = nullptr;

    void(GLAPIENTRY* pGenTextures)(GLsizei, GLuint*) = nullptr;
    void(GLAPIENTRY* pDeleteTextures)(GLsizei, const GLuint*) = nullptr;
    void(GLAPIENTRY* pBindTexture)(GLenum, GLuint) = nullptr;
    void(GLAPIENTRY* pTexParameteri)(GLenum, GLenum, GLint) = nullptr;
    void(GLAPIENTRY* pGetTexLevelParameteriv)(GLenum, GLint, GLenum, GLint*) = nullptr;

    void(GLAPIENTRY* pGenBuffers)(GLsizei, GLuint*) = nullptr;
    void(GLAPIENTRY* pDeleteBuffers)(GLsizei, const GLuint*) = nullptr;
    void(GLAPIENTRY* pBindBuffer)(GLenum, GLuint) = nullptr;
    void(GLAPIENTRY* pGetBufferParameteriv)(GLenum, GLenum, GLint*) = nullptr;
    void(GLAPIENTRY* pBufferStorage)(GLenum, GLsizeiptr, const void*, GLbitfield) = nullptr;
    void(GLAPIENTRY* pBufferStorageMemEXT)(GLenum, GLsizeiptr, GLuint, GLuint64) = nullptr;
    void(GLAPIENTRY* pCopyBufferSubData)(GLenum, GLenum, GLintptr, GLintptr, GLsizeiptr) = nullptr;
    void*(GLAPIENTRY* pMapBufferRange)(GLenum, GLintptr, GLsizeiptr, GLbitfield) = nullptr;
    GLboolean(GLAPIENTRY* pUnmapBuffer)(GLenum) = nullptr;
    void(GLAPIENTRY* pMemoryBarrier)(GLbitfield) = nullptr;

    GLsync(GLAPIENTRY* pFenceSync)(GLenum, GLbitfield) = nullptr;
    GLenum(GLAPIENTRY* pClientWaitSync)(GLsync, GLbitfield, GLuint64) = nullptr;
    void(GLAPIENTRY* pDeleteSync)(GLsync) = nullptr;

    void(GLAPIENTRY* pCreateMemoryObjectsEXT)(GLsizei, GLuint*) = nullptr;
    void(GLAPIENTRY* pDeleteMemoryObjectsEXT)(GLsizei, const GLuint*) = nullptr;
    void(GLAPIENTRY* pImportMemoryFdEXT)(GLuint, GLuint64, GLenum, GLint) = nullptr;
    void(GLAPIENTRY* pMemoryObjectParameterivEXT)(GLuint, GLenum, const GLint*) = nullptr;
    void(GLAPIENTRY* pTextureStorageMem2DEXT)(GLuint, GLsizei, GLenum, GLsizei, GLsizei, GLuint, GLuint64) = nullptr;

    void(GLAPIENTRY* pGenSemaphoresEXT)(GLsizei, GLuint*) = nullptr;
    void(GLAPIENTRY* pDeleteSemaphoresEXT)(GLsizei, const GLuint*) = nullptr;
    void(GLAPIENTRY* pImportSemaphoreFdEXT)(GLuint, GLenum, GLint) = nullptr;
    void(GLAPIENTRY* pWaitSemaphoreEXT)(GLuint, GLuint, const GLuint*, GLuint, const GLuint*, const GLenum*) = nullptr;
    void(GLAPIENTRY* pSignalSemaphoreEXT)(GLuint, GLuint, const GLuint*, GLuint, const GLuint*, const GLenum*) = nullptr;

    void(GLAPIENTRY* pCopyImageSubData)(GLuint, GLenum, GLint, GLint, GLint, GLint,
                                        GLuint, GLenum, GLint, GLint, GLint, GLint,
                                        GLsizei, GLsizei, GLsizei) = nullptr;

    bool init();
    bool queryDeviceUuid(std::array<uint8_t, 16>& outUuid) const;
    const char* getRendererString() const;
};

} // namespace linrtx
