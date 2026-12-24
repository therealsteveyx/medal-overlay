#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <string>

#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>

// must match medal-hook64-v2.dll shared memory header layout (160 bytes, pack(4))
#pragma pack(push, 4)
struct CMedalHookInfo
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
static_assert(sizeof(CMedalHookInfo) == 0xA0, "CMedalHookInfo must be 160 bytes");

constexpr int k_nSeqlockMaxRetries = 100;
constexpr int k_nProgressionSamples = 10;
constexpr int k_nSampleIntervalMs   = 100;

static const char *DxgiFormatName(std::uint32_t nFmt)
{
    switch (nFmt)
    {
    case 0:
        return "UNKNOWN";
    case 10:
        return "R16G16B16A16_FLOAT";
    case 11:
        return "R16G16B16A16_UNORM";
    case 24:
        return "R10G10B10A2_UNORM";
    case 25:
        return "R10G10B10A2_UINT";
    case 26:
        return "R11G11B10_FLOAT";
    case 28:
        return "R8G8B8A8_UNORM";
    case 29:
        return "R8G8B8A8_UNORM_SRGB";
    case 87:
        return "B8G8R8A8_UNORM";
    case 88:
        return "B8G8R8X8_UNORM";
    case 91:
        return "B8G8R8A8_UNORM_SRGB";
    case 93:
        return "B8G8R8X8_UNORM_SRGB";
    default:
        return "???";
    }
}

static const char *ApiIdName(std::uint32_t nId)
{
    switch (nId)
    {
    case 10:
        return "D3D10";
    case 11:
        return "D3D11";
    case 12:
        return "D3D12";
    case 98:
        return "Vulkan";
    case 99:
        return "OpenGL";
    default:
        return "???";
    }
}

static void HexDump(const void *pData, std::size_t nLen)
{
    const std::uint8_t *pBytes = static_cast<const std::uint8_t *>(pData);
    for (std::size_t i = 0; i < nLen; i += 16)
    {
        std::printf("  +0x%02zX  ", i);
        for (std::size_t j = 0; j < 16; ++j)
        {
            if (i + j < nLen)
            {
                std::printf("%02X ", pBytes[i + j]);
            }
            else
            {
                std::printf("   ");
            }
            if (j == 7)
            {
                std::printf(" ");
            }
        }
        std::printf(" |");
        for (std::size_t j = 0; j < 16 && (i + j) < nLen; ++j)
        {
            const std::uint8_t cByte = pBytes[i + j];
            std::printf("%c", (cByte >= 0x20 && cByte < 0x7F) ? cByte : '.');
        }
        std::printf("|\n");
    }
}

static bool ProbeEvent(DWORD nPid, const wchar_t *szBasename)
{
    wchar_t szName[128];
    std::swprintf(szName, 128, L"MedalCaptureHook_%s%lu", szBasename, nPid);
    HANDLE h = OpenEventW(SYNCHRONIZE, FALSE, szName);
    const bool bOk = (h != nullptr);
    if (h)
    {
        CloseHandle(h);
    }
    std::printf("  %-14ls : %s\n", szBasename, bOk ? "EXISTS" : "ABSENT");
    return bOk;
}

static bool ProbeMutex(DWORD nPid, const wchar_t *szBasename)
{
    wchar_t szName[128];
    std::swprintf(szName, 128, L"%s%lu", szBasename, nPid);
    HANDLE h = OpenMutexW(SYNCHRONIZE, FALSE, szName);
    const bool bOk = (h != nullptr);
    if (h)
    {
        CloseHandle(h);
    }
    std::printf("  %-40ls : %s\n", szBasename, bOk ? "EXISTS" : "ABSENT");
    return bOk;
}

static void TryOpenSharedResource(std::uint64_t nHandle,
                                   std::uint32_t nLuidLow,
                                   std::uint32_t nLuidHigh,
                                   std::uint32_t nExpectedFormat,
                                   std::uint32_t nExpectedWidth,
                                   std::uint32_t nExpectedHeight)
{
    if (nHandle == 0)
    {
        std::printf("  shared_tex_handle == 0, skipping OpenSharedResource\n");
        return;
    }

    using Microsoft::WRL::ComPtr;

    ComPtr<IDXGIFactory> spFactory;
    if (FAILED(CreateDXGIFactory(IID_PPV_ARGS(&spFactory))))
    {
        std::printf("  CreateDXGIFactory FAILED\n");
        return;
    }

    ComPtr<IDXGIAdapter> spTargetAdapter;
    for (UINT i = 0;; ++i)
    {
        ComPtr<IDXGIAdapter> spAdapter;
        if (spFactory->EnumAdapters(i, &spAdapter) != S_OK)
        {
            break;
        }

        DXGI_ADAPTER_DESC desc = {};
        if (FAILED(spAdapter->GetDesc(&desc)))
        {
            continue;
        }

        wchar_t szName[128];
        std::wcsncpy(szName, desc.Description, 127);
        szName[127] = 0;

        const bool bMatch = (static_cast<std::uint32_t>(desc.AdapterLuid.LowPart) == nLuidLow &&
                             static_cast<std::uint32_t>(desc.AdapterLuid.HighPart) == nLuidHigh);

        std::printf("  adapter %u: %ls  LUID=%08X:%08X  %s\n",
                    i, szName,
                    static_cast<unsigned>(desc.AdapterLuid.HighPart),
                    static_cast<unsigned>(desc.AdapterLuid.LowPart),
                    bMatch ? "<- MATCH Medal" : "");

        if (bMatch)
        {
            spTargetAdapter = spAdapter;
        }
    }

    if (!spTargetAdapter)
    {
        std::printf("  WARNING: no LUID match, using default adapter\n");
    }

    D3D_FEATURE_LEVEL eFl = D3D_FEATURE_LEVEL_11_0;
    ComPtr<ID3D11Device>        spDevice;
    ComPtr<ID3D11DeviceContext> spCtx;
    HRESULT hr = D3D11CreateDevice(
        spTargetAdapter.Get(),
        spTargetAdapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE,
        nullptr, 0,
        nullptr, 0,
        D3D11_SDK_VERSION,
        &spDevice, &eFl, &spCtx);
    if (FAILED(hr))
    {
        std::printf("  D3D11CreateDevice FAILED hr=0x%08X\n", static_cast<unsigned>(hr));
        return;
    }
    std::printf("  D3D11CreateDevice OK  feature_level=0x%X\n", static_cast<unsigned>(eFl));

    const HANDLE hKmt = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(nHandle));
    ComPtr<ID3D11Texture2D> spTex;
    hr = spDevice->OpenSharedResource(hKmt, IID_PPV_ARGS(&spTex));
    if (FAILED(hr))
    {
        std::printf("  OpenSharedResource FAILED hr=0x%08X\n", static_cast<unsigned>(hr));
        std::printf("    -> handle consumed / invalid / cross-GPU\n");
        return;
    }
    std::printf("  OpenSharedResource OK  texture=%p\n", static_cast<void *>(spTex.Get()));

    D3D11_TEXTURE2D_DESC texDesc = {};
    spTex->GetDesc(&texDesc);
    std::printf("  texture desc:\n");
    std::printf("    width         = %u  (header: %u) %s\n",
                texDesc.Width, nExpectedWidth,
                (texDesc.Width == nExpectedWidth) ? "" : "<- MISMATCH");
    std::printf("    height        = %u  (header: %u) %s\n",
                texDesc.Height, nExpectedHeight,
                (texDesc.Height == nExpectedHeight) ? "" : "<- MISMATCH");
    std::printf("    format        = %u (%s)  (header: %u (%s)) %s\n",
                static_cast<unsigned>(texDesc.Format),
                DxgiFormatName(static_cast<std::uint32_t>(texDesc.Format)),
                nExpectedFormat,
                DxgiFormatName(nExpectedFormat),
                (static_cast<std::uint32_t>(texDesc.Format) == nExpectedFormat) ? "" : "<- MISMATCH");
    std::printf("    mip_levels    = %u\n", texDesc.MipLevels);
    std::printf("    array_size    = %u\n", texDesc.ArraySize);
    std::printf("    sample_count  = %u\n", texDesc.SampleDesc.Count);
    std::printf("    usage         = %u\n", static_cast<unsigned>(texDesc.Usage));
    std::printf("    bind_flags    = 0x%X\n", static_cast<unsigned>(texDesc.BindFlags));
    std::printf("    misc_flags    = 0x%X\n", static_cast<unsigned>(texDesc.MiscFlags));

    D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
    srvDesc.Format              = texDesc.Format;
    srvDesc.ViewDimension       = D3D11_SRV_DIMENSION_TEXTURE2D;
    srvDesc.Texture2D.MipLevels = 1;
    ComPtr<ID3D11ShaderResourceView> spSrv;
    hr = spDevice->CreateShaderResourceView(spTex.Get(), &srvDesc, &spSrv);
    if (FAILED(hr))
    {
        std::printf("  CreateShaderResourceView FAILED hr=0x%08X\n", static_cast<unsigned>(hr));
    }
    else
    {
        std::printf("  CreateShaderResourceView OK  srv=%p\n", static_cast<void *>(spSrv.Get()));
    }
}

int main(int argc, char **argv)
{
    std::printf("=== medal_probe - standalone smoke test ===\n");

    if (argc < 2)
    {
        std::printf("Usage: %s <game_pid>\n", argv[0]);
        std::printf("Example: medal_probe.exe 12345\n");
        return 2;
    }

    const DWORD nGamePid = static_cast<DWORD>(std::strtoul(argv[1], nullptr, 10));
    std::printf("target pid = %lu\n\n", nGamePid);

    std::printf("--- phase 1: KeepAlive mutex probe ---\n");
    const bool bKeepAlive = ProbeMutex(nGamePid, L"MedalCaptureHook_KeepAlive");
    if (!bKeepAlive)
    {
        std::printf("\nMedal is NOT recording this pid (or Medal.tv is not running).\n");
        std::printf("Launch Medal.tv, enable capture hook mode, and start recording the target game.\n");
        return 1;
    }
    std::printf("  --> Medal IS recording this pid.\n\n");

    std::printf("--- phase 2: event probe ---\n");
    ProbeEvent(nGamePid, L"Initialize");
    ProbeEvent(nGamePid, L"Stop");
    ProbeEvent(nGamePid, L"Restart");
    ProbeEvent(nGamePid, L"FrameReady");
    ProbeEvent(nGamePid, L"HookReady");
    ProbeEvent(nGamePid, L"HookCrash");
    std::printf("\n");

    std::printf("--- phase 3: anti-duplicate mutex probe ---\n");
    ProbeMutex(nGamePid, L"graphics_hook_dup_mutex_m");
    ProbeMutex(nGamePid, L"MedalHook_DupMutex_");
    std::printf("\n");

    std::printf("--- phase 4: shared section open ---\n");
    wchar_t szSectionName[128];
    std::swprintf(szSectionName, 128, L"MedalCaptureHook_HookInfo%lu", nGamePid);
    std::printf("  section name  : %ls\n", szSectionName);

    HANDLE hSection = OpenFileMappingW(FILE_MAP_READ, FALSE, szSectionName);
    if (!hSection)
    {
        std::printf("  OpenFileMappingW FAILED err=%lu\n", GetLastError());
        return 1;
    }
    std::printf("  OpenFileMappingW OK\n");

    void *pMapped = MapViewOfFile(hSection, FILE_MAP_READ, 0, 0, sizeof(CMedalHookInfo));
    if (!pMapped)
    {
        std::printf("  MapViewOfFile FAILED err=%lu\n", GetLastError());
        CloseHandle(hSection);
        return 1;
    }
    std::printf("  MapViewOfFile OK\n\n");

    CMedalHookInfo snap = {};
    volatile CMedalHookInfo *pVHdr = static_cast<volatile CMedalHookInfo *>(pMapped);
    bool bStable = false;
    for (int nRetry = 0; nRetry < k_nSeqlockMaxRetries; ++nRetry)
    {
        const std::uint32_t nSeq1 = pVHdr->m_nSeq;
        if (nSeq1 & 1)
        {
            Sleep(0);
            continue;
        }
        std::memcpy(&snap, const_cast<CMedalHookInfo *>(pVHdr), sizeof(snap));
        const std::uint32_t nSeq2 = pVHdr->m_nSeq;
        if (nSeq1 == nSeq2 && !(nSeq2 & 1))
        {
            bStable = true;
            break;
        }
    }

    std::printf("--- phase 5: raw 160B dump ---\n");
    HexDump(&snap, sizeof(snap));
    std::printf("\n");
    std::printf("seqlock stable snapshot: %s\n\n", bStable ? "YES" : "NO (contention)");

    std::printf("--- phase 6: decoded fields ---\n");
    std::printf("  version              = %u\n", snap.m_nVersion);
    std::printf("  reserved_04          = %u\n", snap.m_nReserved04);
    std::printf("  info_valid           = %u %s\n", snap.m_nInfoValid,
                (snap.m_nInfoValid == 1) ? "(backend init OK)" : "(backend NOT ready)");
    std::printf("  hwnd32               = 0x%08X\n", snap.m_nHwnd32);
    std::printf("  dxgi_format          = %u (%s)\n", snap.m_nDxgiFormat, DxgiFormatName(snap.m_nDxgiFormat));
    std::printf("  width x height       = %u x %u\n", snap.m_nWidth, snap.m_nHeight);
    std::printf("  base_w x base_h      = %u x %u %s\n", snap.m_nBaseWidth, snap.m_nBaseHeight,
                (snap.m_nWidth == snap.m_nBaseWidth && snap.m_nHeight == snap.m_nBaseHeight)
                    ? "(== width x height)"
                    : "(DIFFERENT)");
    std::printf("  unk_24               = 0x%08X\n", snap.m_nUnk24);
    std::printf("  map_id               = %u\n", snap.m_nMapId);
    std::printf("  frame_interval_ns    = %u\n", snap.m_nFrameIntervalNs);
    std::printf("  gl_capture_after_swap= %u\n", snap.m_nGlCaptureAfterSwap);
    std::printf("  present_rva          = 0x%08X\n", snap.m_nPresentRva);
    std::printf("  resize_rva           = 0x%08X\n", snap.m_nResizeRva);
    std::printf("  present1_rva         = 0x%08X\n", snap.m_nPresent1Rva);
    std::printf("  shared_tex_handle    = 0x%016llX  %s\n",
                static_cast<unsigned long long>(snap.m_nSharedTexHandle),
                (snap.m_nSharedTexHandle == 0) ? "(ZERO - no texture published yet)" : "(KMT handle)");
    std::printf("  seq                  = %u\n", snap.m_nSeq);
    std::printf("  api_id               = %u (%s)\n", snap.m_nApiId, ApiIdName(snap.m_nApiId));
    std::printf("  luid                 = %08X:%08X\n",
                static_cast<unsigned>(snap.m_nLuidHigh), snap.m_nLuidLow);
    std::printf("  unk_9C               = 0x%08X\n", snap.m_nUnk9C);
    std::printf("\n");

    std::printf("--- phase 7: OpenSharedResource test (D3D11) ---\n");
    TryOpenSharedResource(snap.m_nSharedTexHandle,
                          snap.m_nLuidLow,
                          static_cast<std::uint32_t>(snap.m_nLuidHigh),
                          snap.m_nDxgiFormat,
                          snap.m_nWidth,
                          snap.m_nHeight);
    std::printf("\n");

    std::printf("--- phase 8: map_id progression test (%dx %dms) ---\n",
                k_nProgressionSamples, k_nSampleIntervalMs);
    std::uint32_t nLastMid = snap.m_nMapId;
    std::uint32_t nChanges = 0;
    for (int i = 0; i < k_nProgressionSamples; ++i)
    {
        Sleep(k_nSampleIntervalMs);
        const std::uint32_t nMid    = pVHdr->m_nMapId;
        const std::uint64_t nHandle = pVHdr->m_nSharedTexHandle;
        std::printf("  t=%3d ms  map_id=%u  handle=0x%016llX  %s\n",
                    (i + 1) * k_nSampleIntervalMs, nMid,
                    static_cast<unsigned long long>(nHandle),
                    (nMid != nLastMid) ? "<- CHANGED" : "");
        if (nMid != nLastMid)
        {
            ++nChanges;
        }
        nLastMid = nMid;
    }
    std::printf("  map_id changes in window: %u\n\n", nChanges);
    if (nChanges == 0)
    {
        std::printf("WARNING: map_id did not change - Medal may be idle or capture disabled.\n");
    }

    UnmapViewOfFile(pMapped);
    CloseHandle(hSection);

    std::printf("=== probe complete ===\n");
    return 0;
}
