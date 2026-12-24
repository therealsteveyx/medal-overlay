#include "c_hook_info.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include <d3d11.h>
#include <dxgi.h>
#include <intrin.h>
#include <wrl/client.h>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")

namespace medal_overlay
{
    namespace
    {
        HANDLE                                           g_hSection           = nullptr;
        volatile CHookInfo                              *g_pHeader            = nullptr;
        Microsoft::WRL::ComPtr<ID3D11Device>             g_spDeviceMatched;
        Microsoft::WRL::ComPtr<ID3D11DeviceContext>      g_spDeviceMatchedCtx;
        Microsoft::WRL::ComPtr<ID3D11Texture2D>          g_spSharedTex;
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> g_spSrv;
        std::uint32_t                                    g_nLastMapId         = 0;
        std::uint64_t                                    g_nLastTexHandle     = 0;
        std::uint32_t                                    g_nLastApiId         = 0;
        std::uint32_t                                    g_nLastWidth         = 0;
        std::uint32_t                                    g_nLastHeight        = 0;

        constexpr int           k_nSeqlockMaxRetries     = 100;
        constexpr std::uint32_t k_nThrashHistoryLen      = 8;
        constexpr std::uint64_t k_nThrashWindowMs        = 1000;
        constexpr std::uint32_t k_nThrashChangeLimit     = 5;
        constexpr std::uint64_t k_nThrashStableMs        = 500;
        constexpr DWORD         k_nActiveCaptureProbeMs  = 100;

        std::uint64_t g_aHandleChangeTimes[k_nThrashHistoryLen] = {};
        std::uint32_t g_nHandleChangeIdx                        = 0;
        std::uint64_t g_nLastHandleChangeTick                   = 0;
        bool          g_bThrashMode                             = false;

        inline void LogWarn(const char *szMsg) noexcept
        {
            std::fprintf(stderr, "[medal_overlay] warn: %s\n", szMsg);
        }

        inline void LogInfo(const char *szMsg) noexcept
        {
            std::fprintf(stderr, "[medal_overlay] info: %s\n", szMsg);
        }

        [[nodiscard]] bool DetectAndUpdateThrash(std::uint64_t nNewHandle,
                                                 std::uint64_t nPrevHandle) noexcept
        {
            const std::uint64_t nNow = GetTickCount64();

            if (nNewHandle != nPrevHandle && nPrevHandle != 0)
            {
                g_aHandleChangeTimes[g_nHandleChangeIdx % k_nThrashHistoryLen] = nNow;
                ++g_nHandleChangeIdx;
                g_nLastHandleChangeTick = nNow;

                std::uint32_t nChangesInWindow = 0;
                for (std::uint32_t i = 0; i < k_nThrashHistoryLen; ++i)
                {
                    if (g_aHandleChangeTimes[i] != 0 &&
                        (nNow - g_aHandleChangeTimes[i]) <= k_nThrashWindowMs)
                    {
                        ++nChangesInWindow;
                    }
                }
                if (nChangesInWindow >= k_nThrashChangeLimit)
                {
                    g_bThrashMode = true;
                }
            }

            if (g_bThrashMode &&
                g_nLastHandleChangeTick != 0 &&
                (nNow - g_nLastHandleChangeTick) >= k_nThrashStableMs)
            {
                g_bThrashMode = false;
            }

            return g_bThrashMode;
        }

        [[nodiscard]] constexpr DXGI_FORMAT SanitizeFormat(DXGI_FORMAT eFmt) noexcept
        {
            switch (eFmt)
            {
            case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
                return DXGI_FORMAT_B8G8R8A8_UNORM;
            case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
                return DXGI_FORMAT_R8G8B8A8_UNORM;
            case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
                return DXGI_FORMAT_B8G8R8X8_UNORM;
            default:
                return eFmt;
            }
        }

        [[nodiscard]] constexpr bool IsValidApiId(std::uint32_t nId) noexcept
        {
            return nId == 10 || nId == 11 || nId == 12 || nId == 98 || nId == 99;
        }

        [[nodiscard]] bool CreateDeviceOnMedalAdapter(std::uint32_t nLuidLow,
                                                      std::uint32_t nLuidHigh,
                                                      ID3D11Device **ppOutDevice,
                                                      ID3D11DeviceContext **ppOutCtx)
        {
            Microsoft::WRL::ComPtr<IDXGIFactory> spFactory;
            if (FAILED(CreateDXGIFactory(IID_PPV_ARGS(&spFactory))))
            {
                return false;
            }

            Microsoft::WRL::ComPtr<IDXGIAdapter> spTargetAdapter;
            for (UINT i = 0;; ++i)
            {
                Microsoft::WRL::ComPtr<IDXGIAdapter> spAdapter;
                if (spFactory->EnumAdapters(i, &spAdapter) != S_OK)
                {
                    break;
                }

                DXGI_ADAPTER_DESC desc = {};
                if (FAILED(spAdapter->GetDesc(&desc)))
                {
                    continue;
                }

                if (static_cast<std::uint32_t>(desc.AdapterLuid.LowPart) == nLuidLow &&
                    static_cast<std::uint32_t>(desc.AdapterLuid.HighPart) == nLuidHigh)
                {
                    spTargetAdapter = spAdapter;
                    break;
                }
            }

            if (!spTargetAdapter)
            {
                LogWarn("LUID adapter match failed, using default adapter");
            }

            D3D_FEATURE_LEVEL eFl = D3D_FEATURE_LEVEL_11_0;
            const HRESULT hr = D3D11CreateDevice(
                spTargetAdapter.Get(),
                spTargetAdapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE,
                nullptr,
                0,
                nullptr, 0,
                D3D11_SDK_VERSION,
                ppOutDevice,
                &eFl,
                ppOutCtx);
            return SUCCEEDED(hr);
        }
    }

    bool ReadHeaderSafe(CHookInfo *pOut)
    {
        if (!g_pHeader || !pOut)
        {
            return false;
        }

        for (int nRetry = 0; nRetry < k_nSeqlockMaxRetries; ++nRetry)
        {
            const std::uint32_t nSeq1 = g_pHeader->m_nSeq;
            if (nSeq1 & 1)
            {
                _mm_pause();
                continue;
            }

            _ReadWriteBarrier();
            std::memcpy(pOut, const_cast<CHookInfo *>(g_pHeader), sizeof(CHookInfo));
            _ReadWriteBarrier();

            const std::uint32_t nSeq2 = g_pHeader->m_nSeq;
            if (nSeq1 == nSeq2 && !(nSeq2 & 1))
            {
                return true;
            }
        }
        return false;
    }

    bool ProbeMedalRecording(DWORD nGamePid)
    {
        const std::wstring strName = L"MedalCaptureHook_KeepAlive" + std::to_wstring(nGamePid);

        HANDLE h = OpenMutexW(SYNCHRONIZE, FALSE, strName.c_str());
        if (h)
        {
            CloseHandle(h);
            return true;
        }
        return false;
    }

    bool Init(DWORD nGamePid, ID3D11Device *pDevice)
    {
        if (g_pHeader)
        {
            return true;
        }
        if (nGamePid == 0 || !pDevice)
        {
            return false;
        }

        const std::wstring strMappedName = L"MedalCaptureHook_HookInfo" + std::to_wstring(nGamePid);

        g_hSection = OpenFileMappingW(FILE_MAP_READ, FALSE, strMappedName.c_str());
        if (!g_hSection)
        {
            return false;
        }

        void *pMapped = MapViewOfFile(g_hSection, FILE_MAP_READ, 0, 0, sizeof(CHookInfo));
        if (!pMapped)
        {
            CloseHandle(g_hSection);
            g_hSection = nullptr;
            return false;
        }
        g_pHeader = reinterpret_cast<volatile CHookInfo *>(pMapped);

        CHookInfo snap = {};
        if (!ReadHeaderSafe(&snap))
        {
            Shutdown();
            return false;
        }

        if (snap.m_nVersion != 2)
        {
            LogWarn("unexpected version in header");
            Shutdown();
            return false;
        }

        if (snap.m_nInfoValid == 1 && snap.m_nLuidLow != 0)
        {
            Microsoft::WRL::ComPtr<ID3D11Device>        spMatchedDev;
            Microsoft::WRL::ComPtr<ID3D11DeviceContext> spMatchedCtx;
            if (CreateDeviceOnMedalAdapter(
                    snap.m_nLuidLow,
                    static_cast<std::uint32_t>(snap.m_nLuidHigh),
                    &spMatchedDev,
                    &spMatchedCtx))
            {
                g_spDeviceMatched    = spMatchedDev;
                g_spDeviceMatchedCtx = spMatchedCtx;
            }
            else
            {
                LogWarn("device creation on Medal adapter failed");
            }
        }

        LogInfo("consumer initialized");
        return true;
    }

    void Shutdown()
    {
        g_spSrv.Reset();
        g_spSharedTex.Reset();
        g_spDeviceMatchedCtx.Reset();
        g_spDeviceMatched.Reset();

        if (g_pHeader)
        {
            UnmapViewOfFile(const_cast<CHookInfo *>(g_pHeader));
            g_pHeader = nullptr;
        }
        if (g_hSection)
        {
            CloseHandle(g_hSection);
            g_hSection = nullptr;
        }

        g_nLastMapId     = 0;
        g_nLastTexHandle = 0;
        g_nLastApiId     = 0;
        g_nLastWidth     = 0;
        g_nLastHeight    = 0;

        for (std::uint32_t i = 0; i < k_nThrashHistoryLen; ++i)
        {
            g_aHandleChangeTimes[i] = 0;
        }
        g_nHandleChangeIdx       = 0;
        g_nLastHandleChangeTick  = 0;
        g_bThrashMode            = false;
    }

    bool IsActivelyCapturing()
    {
        if (!g_pHeader)
        {
            return false;
        }

        CHookInfo snap = {};
        if (!ReadHeaderSafe(&snap))
        {
            return false;
        }

        if (snap.m_nInfoValid != 1)
        {
            return false;
        }

        if (snap.m_nDxgiFormat == 0 || snap.m_nWidth == 0 || snap.m_nHeight == 0)
        {
            return false;
        }

        if (!IsValidApiId(snap.m_nApiId))
        {
            return false;
        }

        const std::uint32_t nFirstMid = snap.m_nMapId;
        Sleep(k_nActiveCaptureProbeMs);

        CHookInfo snap2 = {};
        if (!ReadHeaderSafe(&snap2))
        {
            return false;
        }

        return snap2.m_nMapId > nFirstMid;
    }

    ID3D11ShaderResourceView *AcquireFrame()
    {
        if (!g_pHeader)
        {
            return nullptr;
        }

        CHookInfo snap = {};
        if (!ReadHeaderSafe(&snap))
        {
            return g_spSrv.Get();
        }

        if (snap.m_nInfoValid != 1 || snap.m_nWidth == 0 || snap.m_nHeight == 0)
        {
            return g_spSrv.Get();
        }

        if (snap.m_nMapId == g_nLastMapId)
        {
            return g_spSrv.Get();
        }

        if (snap.m_nSharedTexHandle == 0)
        {
            g_nLastMapId = snap.m_nMapId;
            return g_spSrv.Get();
        }

        if (!g_spDeviceMatched && snap.m_nLuidLow != 0)
        {
            Microsoft::WRL::ComPtr<ID3D11Device>        spMatchedDev;
            Microsoft::WRL::ComPtr<ID3D11DeviceContext> spMatchedCtx;
            if (!CreateDeviceOnMedalAdapter(
                    snap.m_nLuidLow,
                    static_cast<std::uint32_t>(snap.m_nLuidHigh),
                    &spMatchedDev,
                    &spMatchedCtx))
            {
                return g_spSrv.Get();
            }
            g_spDeviceMatched    = spMatchedDev;
            g_spDeviceMatchedCtx = spMatchedCtx;
        }

        if (!g_spDeviceMatched)
        {
            return g_spSrv.Get();
        }

        if (snap.m_nSharedTexHandle == g_nLastTexHandle)
        {
            g_nLastMapId = snap.m_nMapId;
            return g_spSrv.Get();
        }

        if (DetectAndUpdateThrash(snap.m_nSharedTexHandle, g_nLastTexHandle))
        {
            g_nLastMapId = snap.m_nMapId;
            return g_spSrv.Get();
        }

        const HANDLE hTex = reinterpret_cast<HANDLE>(snap.m_nSharedTexHandle);
        Microsoft::WRL::ComPtr<ID3D11Texture2D> spNewTex;
        HRESULT hr = g_spDeviceMatched->OpenSharedResource(hTex, IID_PPV_ARGS(&spNewTex));
        if (FAILED(hr))
        {
            return g_spSrv.Get();
        }

        const DXGI_FORMAT eFmt = SanitizeFormat(static_cast<DXGI_FORMAT>(snap.m_nDxgiFormat));
        D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
        srvDesc.Format                    = eFmt;
        srvDesc.ViewDimension             = D3D11_SRV_DIMENSION_TEXTURE2D;
        srvDesc.Texture2D.MostDetailedMip = 0;
        srvDesc.Texture2D.MipLevels       = 1;

        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> spNewSrv;
        hr = g_spDeviceMatched->CreateShaderResourceView(spNewTex.Get(), &srvDesc, &spNewSrv);
        if (FAILED(hr))
        {
            return g_spSrv.Get();
        }

        g_spSharedTex    = spNewTex;
        g_spSrv          = spNewSrv;
        g_nLastMapId     = snap.m_nMapId;
        g_nLastTexHandle = snap.m_nSharedTexHandle;
        g_nLastApiId     = snap.m_nApiId;
        g_nLastWidth     = snap.m_nWidth;
        g_nLastHeight    = snap.m_nHeight;

        return g_spSrv.Get();
    }

    std::uint32_t CurrentApiId()
    {
        return g_nLastApiId;
    }

    std::pair<std::uint32_t, std::uint32_t> CurrentDimensions()
    {
        return { g_nLastWidth, g_nLastHeight };
    }
}
