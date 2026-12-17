param(
    [string]$Dll = (Join-Path (Split-Path $PSScriptRoot -Parent) 'build/RelWithDebInfo/obs-message-bus.dll'),
    [string]$ObsRoot = "$env:ProgramFiles\obs-studio"
)
$ErrorActionPreference = 'Stop'
if (!('MessageBusDllCheck' -as [type])) {
    Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class MessageBusDllCheck {
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    public delegate IntPtr GetReceiverApi();
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    public delegate int Publish(IntPtr source, uint sourceSize, IntPtr payload, uint payloadSize);
    [DllImport("kernel32", CharSet=CharSet.Unicode, SetLastError=true)]
    public static extern IntPtr AddDllDirectory(string path);
    [DllImport("kernel32", SetLastError=true)]
    public static extern bool RemoveDllDirectory(IntPtr cookie);
    [DllImport("kernel32", CharSet=CharSet.Unicode, SetLastError=true)]
    public static extern IntPtr LoadLibraryEx(string path, IntPtr file, uint flags);
    [DllImport("kernel32", CharSet=CharSet.Ansi)]
    public static extern IntPtr GetProcAddress(IntPtr module, string name);
    [DllImport("kernel32")]
    public static extern bool FreeLibrary(IntPtr module);
}
'@
}
$cookie = [MessageBusDllCheck]::AddDllDirectory((Join-Path $ObsRoot 'bin/64bit'))
if ($cookie -eq [IntPtr]::Zero) { throw 'Cannot add OBS runtime directory.' }
$module = [IntPtr]::Zero
try {
    $module = [MessageBusDllCheck]::LoadLibraryEx((Resolve-Path -LiteralPath $Dll).Path, [IntPtr]::Zero, 0x1100)
    if ($module -eq [IntPtr]::Zero) {
        throw "DLL load failed: Win32 error $([Runtime.InteropServices.Marshal]::GetLastWin32Error())"
    }
    foreach ($symbol in @('obs_module_load', 'obs_module_post_load', 'obs_module_unload', 'obs_module_ver',
        'obs_receiver_get_api_v1', 'obs_message_bus_publish_v1')) {
        if ([MessageBusDllCheck]::GetProcAddress($module, $symbol) -eq [IntPtr]::Zero) { throw "Missing export: $symbol" }
    }
    $getter = [Runtime.InteropServices.Marshal]::GetDelegateForFunctionPointer(
        [MessageBusDllCheck]::GetProcAddress($module, 'obs_receiver_get_api_v1'),
        [MessageBusDllCheck+GetReceiverApi])
    if ($getter.Invoke() -ne [IntPtr]::Zero) { throw 'The receiver API became available before OBS startup.' }
    $publish = [Runtime.InteropServices.Marshal]::GetDelegateForFunctionPointer(
        [MessageBusDllCheck]::GetProcAddress($module, 'obs_message_bus_publish_v1'),
        [MessageBusDllCheck+Publish])
    $bytes = [Runtime.InteropServices.Marshal]::StringToHGlobalAnsi('test')
    try {
        if ($publish.Invoke($bytes, 4, $bytes, 4) -ne -2) { throw 'The publisher did not report unavailable before OBS startup.' }
    } finally {
        [Runtime.InteropServices.Marshal]::FreeHGlobal($bytes)
    }
    Write-Host 'Bus DLL load, installed OBS/Qt dependencies, ABI exports, and pre-start availability passed.'
} finally {
    if ($module -ne [IntPtr]::Zero) { [void][MessageBusDllCheck]::FreeLibrary($module) }
    [void][MessageBusDllCheck]::RemoveDllDirectory($cookie)
}
