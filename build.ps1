param(
    [ValidateSet('Release', 'RelWithDebInfo')][string]$Configuration = 'Release',
    [string]$ObsRoot = "$env:ProgramFiles\obs-studio",
    [string]$VcpkgRoot = $env:VCPKG_ROOT,
    [string]$ObsDeps = (Join-Path $PSScriptRoot '.deps')
)
$ErrorActionPreference = 'Stop'
if (!$VcpkgRoot) {
    $localVcpkg = Join-Path $PSScriptRoot '.deps/vcpkg-master'
    $VcpkgRoot = if (Test-Path -LiteralPath (Join-Path $localVcpkg 'vcpkg.exe')) { $localVcpkg } else { Join-Path $env:USERPROFILE 'vcpkg' }
}
$toolchain = Join-Path $VcpkgRoot 'scripts/buildsystems/vcpkg.cmake'
if (!(Test-Path -LiteralPath $toolchain)) { throw 'Set VCPKG_ROOT or pass -VcpkgRoot to a bootstrapped vcpkg checkout.' }
if (!(Test-Path -LiteralPath (Join-Path $ObsDeps 'imports/obs.lib')) -or
    !(Test-Path -LiteralPath (Join-Path $ObsDeps 'qt/lib/cmake/Qt6/Qt6Config.cmake')) -or
    !(Test-Path -LiteralPath (Join-Path $ObsDeps 'obs-studio-32.2.2/libobs/obs.h'))) {
    & (Join-Path $PSScriptRoot 'scripts/setup-deps.ps1') -ObsRoot $ObsRoot -DepsDirectory $ObsDeps
    if (!$?) { throw 'OBS SDK setup failed.' }
}
$cmake = (Get-Command cmake -ErrorAction SilentlyContinue).Source
if (!$cmake) { $cmake = Join-Path $env:ProgramFiles 'CMake/bin/cmake.exe' }
$build = Join-Path $PSScriptRoot 'build'
& $cmake -S $PSScriptRoot -B $build -A x64 `
    -U Z_VCPKG_ROOT_DIR `
    "-DCMAKE_TOOLCHAIN_FILE=$toolchain" `
    '-DVCPKG_TARGET_TRIPLET=x64-windows-static-md' `
    "-DVCPKG_OVERLAY_TRIPLETS=$PSScriptRoot/triplets" `
    "-DVCPKG_INSTALL_OPTIONS=--x-buildtrees-root=$build/vcpkg-buildtrees;--x-packages-root=$build/vcpkg-packages;--downloads-root=$build/vcpkg-downloads" `
    "-DCMAKE_PREFIX_PATH=$ObsDeps/qt" `
    "-DOBS_SOURCE_DIR=$ObsDeps/obs-studio-32.2.2" `
    "-DOBS_IMPORT_DIR=$ObsDeps/imports"
if ($LASTEXITCODE) { throw 'CMake configure failed.' }
& $cmake --build $build --config $Configuration --parallel
if ($LASTEXITCODE) { throw 'Build failed.' }
Write-Host "DLL: $build/$Configuration/obs-message-bus.dll"
