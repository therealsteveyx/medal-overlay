#pragma once
#ifndef MEDAL_OVERLAY_C_HOOK_INFO_HPP
#define MEDAL_OVERLAY_C_HOOK_INFO_HPP

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <cstddef>
#include <cstdint>
#include <utility>

#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>

namespace medal_overlay
{
    // must match medal-hook64-v2.dll shared memory header layout (160 bytes, pack(4))
#pragma pack(push, 4)
    struct CHookInfo
    {
        std::uint32_t m_nVersion;
        std::uint32_t m_nReserved04;
        std::uint32_t m_nInfoValid;
        std::uint32_t m_nHwnd32;
        std::uint32_t m_nDxgiFormat;
        std::uint32_t m_nWidth;
        std::uint32_t m_nHeight;
        std::uint32_t m_nBaseWidth;
        std::uint32_t m_nBaseHeight;
        std::uint32_t m_nUnk24;
        std::uint32_t m_nMapId;
        std::uint32_t m_aUnk2C[2];
        std::uint32_t m_nFrameIntervalNs;
        std::uint32_t m_aUnk38[2];
        std::uint32_t m_nGlCaptureAfterSwap;
        std::uint32_t m_aUnk44[6];
        std::uint32_t m_nPresentRva;
        std::uint32_t m_nResizeRva;
        std::uint32_t m_nPresent1Rva;
        std::uint32_t m_nUnk68;
        std::uint64_t m_nSharedTexHandle;
        std::uint32_t m_nSeq;
        std::uint32_t m_aUnk78[6];
        std::uint32_t m_nApiId;
        std::uint32_t m_nLuidLow;
        std::int32_t  m_nLuidHigh;
        std::uint32_t m_nUnk9C;
    };
#pragma pack(pop)

    static_assert(sizeof(CHookInfo) == 0xA0, "medal_overlay::CHookInfo must be exactly 160 bytes");
    static_assert(offsetof(CHookInfo, m_nFrameIntervalNs) == 0x34, "m_nFrameIntervalNs offset drift");
    static_assert(offsetof(CHookInfo, m_nPresentRva)      == 0x5C, "m_nPresentRva offset drift");
    static_assert(offsetof(CHookInfo, m_nSharedTexHandle) == 0x6C, "m_nSharedTexHandle offset drift");
    static_assert(offsetof(CHookInfo, m_nSeq)             == 0x74, "m_nSeq offset drift");
    static_assert(offsetof(CHookInfo, m_nApiId)           == 0x90, "m_nApiId offset drift");
    static_assert(offsetof(CHookInfo, m_nLuidLow)         == 0x94, "m_nLuidLow offset drift");
    static_assert(offsetof(CHookInfo, m_nLuidHigh)        == 0x98, "m_nLuidHigh offset drift");

    enum class EBackendApi : std::uint32_t
    {
        D3d10  = 10,
        D3d11  = 11,
        D3d12  = 12,
        Vulkan = 98,
        OpenGl = 99,
    };

    [[nodiscard]] bool Init(DWORD nGamePid, ID3D11Device *pDevice);

    void Shutdown();

    [[nodiscard]] bool IsActivelyCapturing();

    [[nodiscard]] ID3D11ShaderResourceView *AcquireFrame();

    [[nodiscard]] std::uint32_t CurrentApiId();

    [[nodiscard]] std::pair<std::uint32_t, std::uint32_t> CurrentDimensions();

    [[nodiscard]] bool ReadHeaderSafe(CHookInfo *pOut);

    [[nodiscard]] bool ProbeMedalRecording(DWORD nGamePid);
}

#endif
