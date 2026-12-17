param(
    [ValidateSet('Release', 'RelWithDebInfo')][string]$Configuration = 'Release',
    [string]$ObsRoot = "$env:ProgramFiles\obs-studio",
    [string]$VcpkgRoot = $env:VCPKG_ROOT,
    [string]$ObsDeps = (Join-Path $PSScriptRoot '.deps'),
    [switch]$InstallOnly
)
$ErrorActionPreference = 'Stop'

$obsRunningMessage = 'OBS is running. Close OBS before installing the plugin.'
if (Get-Process -Name obs64 -ErrorAction SilentlyContinue) {
    if ($InstallOnly) {
        [Console]::Error.WriteLine($obsRunningMessage)
        exit 2
    }
    throw $obsRunningMessage
}

if (!$InstallOnly) {
    & (Join-Path $PSScriptRoot 'build.ps1') -Configuration $Configuration -ObsRoot $ObsRoot -VcpkgRoot $VcpkgRoot -ObsDeps $ObsDeps
    if (!$?) { throw 'Build failed.' }
    if (Get-Process -Name obs64 -ErrorAction SilentlyContinue) { throw $obsRunningMessage }
}

$identity = [Security.Principal.WindowsIdentity]::GetCurrent()
$principal = [Security.Principal.WindowsPrincipal]::new($identity)
if (!$principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    if ($InstallOnly) { throw 'Administrator privileges are required to install the plugin.' }

    $shell = if ($PSEdition -eq 'Core') { Join-Path $PSHOME 'pwsh.exe' } else { Join-Path $PSHOME 'powershell.exe' }
    $resolvedObsRoot = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($ObsRoot)
    # Appending a dot keeps a trailing backslash from escaping the argument's closing quote.
    $arguments = '-NoProfile -File "{0}" -InstallOnly -Configuration {1} -ObsRoot "{2}"' -f `
        $PSCommandPath, $Configuration, (Join-Path $resolvedObsRoot '.')
    try {
        $installer = Start-Process -FilePath $shell -ArgumentList $arguments -Verb RunAs -Wait -PassThru
    } catch {
        throw "Could not start the elevated PowerShell installer. Approve the administrator prompt to install the plugin. $($_.Exception.Message)"
    }
    if ($installer.ExitCode -eq 2) { throw $obsRunningMessage }
    if ($installer.ExitCode -ne 0) { throw "The elevated installer failed with exit code $($installer.ExitCode)." }
    return
}

$source = Join-Path $PSScriptRoot "build/$Configuration/obs-message-bus.dll"
if (!(Test-Path -LiteralPath $source -PathType Leaf)) { throw "Plugin DLL not found at $source" }
$targetDirectory = Join-Path $ObsRoot '64bit'
New-Item -ItemType Directory -Path $targetDirectory -Force | Out-Null
$target = Join-Path $targetDirectory 'obs-message-bus.dll'
Copy-Item -LiteralPath $source -Destination $target -Force
Write-Host "Installed: $target"
