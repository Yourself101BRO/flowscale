# Downloads the official ONNX Runtime (DirectML build) + DirectML redistributable
# from NuGet into _deps\onnxruntime-dml-<Version>\{include,lib} and prints the
# directory to pass to CMake as ONNXRUNTIME_ROOT_DIR.
#   powershell -ExecutionPolicy Bypass -File scripts\fetch-onnxruntime.ps1 [-Version 1.24.4]
#
# Why NuGet: ONNX Runtime's GitHub release assets were withdrawn in Nov 2026.
# Why the DirectML package: it is the ORT build with the DirectML execution
# provider compiled in (any D3D12 GPU: NVIDIA, AMD, Intel). 1.24.4 is the last
# version published for it. Both packages are pinned by SHA-256.
param(
    [string]$Version = "1.24.4"
)

$ErrorActionPreference = "Stop"
$ProgressPreference = 'SilentlyContinue'   # Invoke-WebRequest is ~10x faster without the progress bar

# Pinned packages: ORT DirectML version -> its DirectML dependency + hashes.
$pins = @{
    "1.24.4" = @{
        OrtSha256 = "57e9f11b73437bef7a309496135d4c1f96b1a8e9ddba60013fa27bfc1d788681"
        DmlVersion = "1.15.4"
        DmlSha256 = "4e7cb7ddce8cf837a7a75dc029209b520ca0101470fcdf275c1f49736a3615b9"
    }
}
if (-not $pins.ContainsKey($Version)) { Write-Error "No pinned hashes for ORT $Version (add them to `$pins first)." }
$pin = $pins[$Version]

$depsDir = Join-Path (Split-Path -Parent $PSScriptRoot) "_deps"
$root    = Join-Path $depsDir "onnxruntime-dml-$Version"
if ((Test-Path (Join-Path $root "include\onnxruntime_cxx_api.h")) -and (Test-Path (Join-Path $root "lib\DirectML.dll"))) {
    Write-Host "ONNX Runtime (DirectML) $Version already present -> $root" -ForegroundColor Green
    Write-Host $root
    exit 0
}
New-Item -ItemType Directory -Force -Path $depsDir | Out-Null

function Get-Pinned([string]$id, [string]$ver, [string]$sha) {
    $lid = $id.ToLowerInvariant()
    $url = "https://api.nuget.org/v3-flatcontainer/$lid/$ver/$lid.$ver.nupkg"
    $out = Join-Path $depsDir "$lid.$ver.nupkg"
    Write-Host "Downloading $url"
    Invoke-WebRequest -Uri $url -OutFile $out
    $got = (Get-FileHash $out -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($got -ne $sha) { Remove-Item -Force $out; Write-Error "SHA-256 mismatch for $id $ver`: $got (expected $sha)" }
    Write-Host "SHA-256 OK ($id $ver)"
    $dir = Join-Path $depsDir "$lid.$ver"
    if (Test-Path $dir) { Remove-Item -Recurse -Force $dir }
    # .nupkg is a zip; Expand-Archive insists on the .zip extension.
    $zip = "$out.zip"; Move-Item -Force $out $zip
    Expand-Archive -Path $zip -DestinationPath $dir -Force
    Remove-Item -Force $zip
    return $dir
}

$ortDir = Get-Pinned "Microsoft.ML.OnnxRuntime.DirectML" $Version $pin.OrtSha256
$dmlDir = Get-Pinned "Microsoft.AI.DirectML" $pin.DmlVersion $pin.DmlSha256

# Assemble the layout CMakeLists.txt expects: include\ + lib\ (import lib and DLLs).
if (Test-Path $root) { Remove-Item -Recurse -Force $root }
New-Item -ItemType Directory -Force -Path (Join-Path $root "lib") | Out-Null
Copy-Item -Recurse (Join-Path $ortDir "build\native\include") (Join-Path $root "include")
Copy-Item (Join-Path $ortDir "runtimes\win-x64\native\*") (Join-Path $root "lib")
$dmlDll = Get-ChildItem -Recurse -Path $dmlDir -Filter DirectML.dll | Where-Object { $_.FullName -match "x64" } | Select-Object -First 1
if (-not $dmlDll) { Write-Error "DirectML.dll (x64) not found in Microsoft.AI.DirectML $($pin.DmlVersion)" }
Copy-Item $dmlDll.FullName (Join-Path $root "lib")
Copy-Item (Join-Path $ortDir "LICENSE") (Join-Path $root "LICENSE-onnxruntime.txt")
# DirectML ships two licence files: LICENSE.txt (binary redistribution terms)
# and LICENSE-CODE.txt (headers/samples). Both travel with the binaries.
foreach ($l in "LICENSE.txt", "LICENSE-CODE.txt") {
    $src = Join-Path $dmlDir $l
    if (Test-Path $src) { Copy-Item $src (Join-Path $root "DirectML-$l") }
}
Remove-Item -Recurse -Force $ortDir, $dmlDir

foreach ($f in "include\onnxruntime_cxx_api.h", "include\dml_provider_factory.h", "lib\onnxruntime.lib", "lib\onnxruntime.dll", "lib\DirectML.dll") {
    if (-not (Test-Path (Join-Path $root $f))) { Write-Error "Unexpected package layout: $f missing" }
}
Write-Host "ONNX Runtime (DirectML) $Version ready -> $root" -ForegroundColor Green
Write-Host "Configure with:  cmake -B build -DFLOWSCALE_WITH_NEURAL=ON -DONNXRUNTIME_ROOT_DIR=`"$root`" ..."
Write-Host $root
