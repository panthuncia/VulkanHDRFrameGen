[CmdletBinding()]
param(
    [switch]$SkipDependencies,
    [switch]$Run,
    [ValidateSet('sdr', 'vulkan-hdr10', 'vulkan-hdr10-no-metadata',
        'vulkan-hdr10-content-metadata', 'vulkan-hdr10-application-fse',
        'vulkan-hdr10-forced-conversion', 'vulkan-scrgb', 'scrgb-preconvert',
        'native-dxgi-hdr10', 'vulkan-streamline-hdr10', 'vulkan-streamline-scrgb',
        'vulkan-streamline-hdr10-to-scrgb',
        'dual-swapchain-scrgb')]
    [string]$Mode = 'sdr'
)

$ErrorActionPreference = 'Stop'
$repoRoot = $PSScriptRoot
$dxvkRoot = Join-Path $repoRoot 'external\dxvk'
$dxvkBuild = Join-Path $dxvkRoot 'build'
$streamlineSdk = Join-Path $repoRoot 'external\streamline-sdk-2.12.0'
$streamlineArchive = Join-Path $repoRoot 'external\streamline-sdk-v2.12.0.zip'
$streamlineUrl = 'https://github.com/NVIDIA-RTX/Streamline/releases/download/v2.12.0/streamline-sdk-v2.12.0.zip'
$streamlineSha256 = 'F5C0A3D870707DDDC3570FB4BCD3655CF48A8A68C3A9D342910CFA21B77DCF48'

function Invoke-Checked([scriptblock]$Command, [string]$Failure) {
    & $Command
    if ($LASTEXITCODE -ne 0) { throw $Failure }
}

if (-not $SkipDependencies) {
    Invoke-Checked { git -C $repoRoot submodule update --init --recursive } 'Submodule initialization failed'

    $meson = (Get-Command meson -ErrorAction SilentlyContinue).Source
    if (-not $meson) {
        $python = (Get-Command python -ErrorAction SilentlyContinue).Source
        if ($python) {
            $scripts = (& $python -c "import sysconfig; print(sysconfig.get_path('scripts'))")
            if ($LASTEXITCODE -eq 0 -and $scripts) {
                $env:Path = "$scripts;$env:Path"
                $meson = (Get-Command meson -ErrorAction SilentlyContinue).Source
            }
        }
    }
    if (-not $meson) {
        throw 'Meson is required. Install it with: python -m pip install meson ninja'
    }
    if (-not (Test-Path (Join-Path $dxvkBuild 'build.ninja'))) {
        Invoke-Checked { & $meson setup $dxvkBuild $dxvkRoot --vsenv --buildtype release `
            -Db_ndebug=true -Denable_d3d8=false -Denable_d3d9=false -Denable_d3d10=false } 'DXVK Meson setup failed'
    }
    Invoke-Checked { & $meson configure $dxvkBuild --buildtype release -Db_ndebug=true -Dcpp_args= `
        -Denable_d3d8=false -Denable_d3d9=false -Denable_d3d10=false } 'DXVK Meson configure failed'
    Invoke-Checked { & $meson compile -C $dxvkBuild } 'DXVK build failed'

    if (-not (Test-Path (Join-Path $streamlineSdk 'bin\x64\sl.dlss_g.dll'))) {
        Write-Host 'Downloading the pinned official NVIDIA Streamline 2.12.0 SDK...'
        Invoke-Checked { curl.exe -L --fail --retry 3 -o $streamlineArchive $streamlineUrl } 'Streamline SDK download failed'
        $actualHash = (Get-FileHash -LiteralPath $streamlineArchive -Algorithm SHA256).Hash
        if ($actualHash -ne $streamlineSha256) {
            throw "Streamline SDK checksum mismatch: $actualHash"
        }
        Expand-Archive -LiteralPath $streamlineArchive -DestinationPath $streamlineSdk
    }
}

$buildDirectory = Join-Path $repoRoot 'build'
Invoke-Checked { cmake -S $repoRoot -B $buildDirectory -A x64 } 'Sample configure failed'
Invoke-Checked { cmake --build $buildDirectory --config Release } 'Sample build failed'

$executable = Join-Path $buildDirectory 'bin\Release\VulkanHDRFrameGen.exe'
if (-not (Test-Path -LiteralPath $executable)) {
    $executable = Join-Path $buildDirectory 'bin\VulkanHDRFrameGen.exe'
}
Write-Host "Built $executable"
if ($Run) {
    Start-Process -FilePath $executable -ArgumentList @('--mode', $Mode)
}
