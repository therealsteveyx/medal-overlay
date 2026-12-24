# build medal_probe.cpp (MSVC x64, fallback clang-cl)
# usage: .\medal_probe_build.ps1

$ErrorActionPreference = 'Stop'

Set-Location $PSScriptRoot

Write-Host "=== compiling medal_probe.cpp ===" -ForegroundColor Cyan

$cl = Get-Command cl.exe -ErrorAction SilentlyContinue
if ($cl)
{
    Write-Host "using MSVC cl.exe at $($cl.Source)"
    & cl.exe /nologo /EHsc /std:c++20 /W4 /O2 /Fe:medal_probe.exe medal_probe.cpp /link /nologo d3d11.lib dxgi.lib
    if ($LASTEXITCODE -eq 0)
    {
        Write-Host "`nBuild OK: $PSScriptRoot\medal_probe.exe" -ForegroundColor Green
        Write-Host "Run with: .\medal_probe.exe <game_pid>" -ForegroundColor Yellow
        Remove-Item medal_probe.obj -ErrorAction SilentlyContinue
        exit 0
    }
    else
    {
        Write-Host "cl.exe build FAILED" -ForegroundColor Red
        exit 1
    }
}

$clangcl = Get-Command clang-cl.exe -ErrorAction SilentlyContinue
if ($clangcl)
{
    Write-Host "using clang-cl at $($clangcl.Source)"
    & clang-cl.exe /EHsc /std:c++20 /O2 /Fe:medal_probe.exe medal_probe.cpp /link d3d11.lib dxgi.lib
    if ($LASTEXITCODE -eq 0)
    {
        Write-Host "`nBuild OK: $PSScriptRoot\medal_probe.exe" -ForegroundColor Green
        Write-Host "Run with: .\medal_probe.exe <game_pid>" -ForegroundColor Yellow
        exit 0
    }
    else
    {
        Write-Host "clang-cl build FAILED" -ForegroundColor Red
        exit 1
    }
}

Write-Host "ERROR: neither cl.exe nor clang-cl.exe found in PATH." -ForegroundColor Red
exit 2
