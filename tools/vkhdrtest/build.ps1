[CmdletBinding()]
param([switch]$Run)

$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot

if (-not $env:VULKAN_SDK) { throw 'VULKAN_SDK is not set. Run from a Vulkan SDK environment.' }
if (-not (Get-Command cl -ErrorAction SilentlyContinue)) {
    throw 'cl.exe not found. Run from a Visual Studio developer environment.'
}

$glslc = Join-Path $env:VULKAN_SDK 'Bin\glslc.exe'
foreach ($shader in @('ramp.vert', 'ramp.frag')) {
    & $glslc (Join-Path $root $shader) -o (Join-Path $root "$shader.spv")
    if ($LASTEXITCODE -ne 0) { throw "Failed to compile $shader" }
}

Push-Location $root
try {
    & cl /nologo /std:c++17 /EHsc /O2 /W3 /DUNICODE /D_UNICODE `
        /I "$env:VULKAN_SDK\include" vkhdrtest.cpp /Fe:vkhdrtest.exe `
        /link /LIBPATH:"$env:VULKAN_SDK\Lib" vulkan-1.lib user32.lib
    if ($LASTEXITCODE -ne 0) { throw 'Failed to build vkhdrtest.exe' }

    & cl /nologo /std:c++17 /EHsc /O2 /W3 /DUNICODE /D_UNICODE `
        hdrcapture.cpp /Fe:hdrcapture.exe /link d3d11.lib dxgi.lib user32.lib
    if ($LASTEXITCODE -ne 0) { throw 'Failed to build hdrcapture.exe' }
} finally {
    Pop-Location
}

Write-Host "Built $root\vkhdrtest.exe and $root\hdrcapture.exe"

if ($Run) {
    # Demonstrates the NVIDIA engine-name profile: identical in every respect
    # except the string reported as VkApplicationInfo::pEngineName.
    foreach ($engine in @('none', 'DXVK')) {
        $arguments = @('--colorspace', 'scrgb', '--fullscreen')
        if ($engine -ne 'none') { $arguments += @('--engine', $engine) }

        $process = Start-Process -FilePath "$root\vkhdrtest.exe" -ArgumentList $arguments -PassThru
        Start-Sleep -Seconds 6
        Write-Host "`n--- pEngineName = $engine ---"
        & "$root\hdrcapture.exe"
        if (-not $process.HasExited) { $process.Kill(); $process.WaitForExit() }
        Start-Sleep -Seconds 2
    }
    Write-Host "`nexpected ramp: 1 5 20 50 100 203 400 600 1000 2000 4000 10000 nits"
}
