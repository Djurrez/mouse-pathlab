# Builds build\pathlab.exe (standalone app) and build\mousepath.dll + .lib. Needs Visual Studio 2022+ with the C++ tools.
# Usage: powershell -ExecutionPolicy Bypass -File build.ps1
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path $vswhere)) { throw 'Visual Studio not found.' }
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'No Visual Studio with C++ tools found.' }
$env:PATH = "$(Split-Path $vswhere);$env:PATH"
Import-Module "$vs\Common7\Tools\Microsoft.VisualStudio.DevShell.dll"
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null

function Invoke-Cl([string[]]$arguments) {
    & cl.exe @arguments
    if ($LASTEXITCODE -ne 0) { throw "cl.exe failed with code $LASTEXITCODE" }
}

New-Item -ItemType Directory -Force "$root\build\obj\dll", "$root\build\obj\app" | Out-Null
Push-Location $root
try {
    # /MT: static runtime, so the exe and dll run without installing anything
    $common = '/nologo', '/std:c++20', '/W3', '/O2', '/MT', '/EHsc', '/DNDEBUG', '/DWIN32_LEAN_AND_MEAN', '/DNOMINMAX', '/utf-8'
    $core = 'src\planner.cpp', 'src\profile.cpp', 'src\fit.cpp'
    $imgui = 'third_party\imgui'
    Invoke-Cl ($common + @('/LD', '/DMOUSEPATH_BUILD', '/Fobuild\obj\dll\', '/Febuild\mousepath.dll') + $core)
    Invoke-Cl ($common + @('/DMOUSEPATH_STATIC', '/Fobuild\obj\app\', '/Febuild\pathlab.exe', '/Iinclude', "/I$imgui", "/I$imgui\backends",
        'app\main.cpp') + $core + @("$imgui\imgui.cpp", "$imgui\imgui_draw.cpp", "$imgui\imgui_tables.cpp",
        "$imgui\imgui_widgets.cpp", "$imgui\backends\imgui_impl_win32.cpp", "$imgui\backends\imgui_impl_dx11.cpp",
        '/link', '/SUBSYSTEM:WINDOWS', '/MANIFEST:EMBED', '/MANIFESTINPUT:app\pathlab.manifest',
        'd3d11.lib', 'dxgi.lib', 'd3dcompiler.lib', 'user32.lib', 'gdi32.lib', 'dwmapi.lib'))
} finally {
    Pop-Location
}
Write-Host "Built: $root\build\pathlab.exe, $root\build\mousepath.dll"
