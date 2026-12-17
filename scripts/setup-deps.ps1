param([string]$ObsRoot = "$env:ProgramFiles\obs-studio", [string]$DepsDirectory = (Join-Path (Split-Path $PSScriptRoot -Parent) '.deps'))
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$deps = $DepsDirectory
New-Item -ItemType Directory -Force $deps | Out-Null

function Get-Archive([string]$Url, [string]$Name, [string]$Hash, [string]$Destination, [string]$Marker) {
    if (Test-Path -LiteralPath $Marker) { return }
    $archive = Join-Path $deps $Name
    if (!(Test-Path -LiteralPath $archive)) {
        Write-Host "Downloading $Name ..."
        Invoke-WebRequest -Uri $Url -OutFile $archive
    }
    if ((Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash -ne $Hash) {
        throw "Checksum failed for $archive. Remove that archive and retry."
    }
    Expand-Archive -LiteralPath $archive -DestinationPath $Destination -Force
}

# Official OBS headers and OBS's Qt 6.8.3 development build. Newer compatible
# Qt 6 runtimes supplied by OBS can load binaries built against this version.
Get-Archive 'https://github.com/obsproject/obs-studio/archive/refs/tags/32.2.2.zip' `
    'obs-source.zip' 'F15F001F1FA526405318835F44F9910046502F496EBC3A30D5296A5018B831AA' `
    $deps (Join-Path $deps 'obs-studio-32.2.2\libobs\obs.h')
Get-Archive 'https://github.com/obsproject/obs-deps/releases/download/2025-07-11/windows-deps-qt6-2025-07-11-x64.zip' `
    'qt.zip' '0E76BF0555DD5382838850B748D3DCFAB44A1E1058441309AB54E1A65B156D0A' `
    (Join-Path $deps 'qt') (Join-Path $deps 'qt\lib\cmake\Qt6\Qt6Config.cmake')

$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (!(Test-Path -LiteralPath $vswhere)) { throw 'Install Visual Studio with Desktop development with C++.' }
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$vs) { throw 'Visual Studio C++ x64 tools are required.' }
$toolset = Get-ChildItem -LiteralPath (Join-Path $vs 'VC\Tools\MSVC') -Directory | Sort-Object Name -Descending | Select-Object -First 1
$tools = Join-Path $toolset.FullName 'bin\Hostx64\x64'
$imports = Join-Path $deps 'imports'
New-Item -ItemType Directory -Force $imports | Out-Null
foreach ($name in @('obs', 'obs-frontend-api')) {
    $dll = Join-Path $ObsRoot "bin\64bit\$name.dll"
    if (!(Test-Path -LiteralPath $dll)) { throw "Missing installed OBS runtime: $dll" }
    $exports = & (Join-Path $tools 'dumpbin.exe') /nologo /exports $dll
    if ($LASTEXITCODE) { throw "Could not inspect $dll" }
    $symbols = @($exports | ForEach-Object {
        if ($_ -match '^\s+\d+\s+[0-9A-F]+\s+[0-9A-F]+\s+(\S+)') { $Matches[1] }
    })
    if ($symbols.Count -lt 10) { throw "No exports found in $dll" }
    $def = Join-Path $imports "$name.def"
    @("LIBRARY $name.dll", 'EXPORTS') + $symbols | Set-Content -LiteralPath $def -Encoding ascii
    & (Join-Path $tools 'lib.exe') /nologo /machine:x64 "/def:$def" "/out:$(Join-Path $imports "$name.lib")"
    if ($LASTEXITCODE) { throw "Could not generate import library for $name" }
}
Write-Host "Dependencies ready: $deps"
