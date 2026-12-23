$ErrorActionPreference = 'Stop'

$Root = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$SrcDir = $PSScriptRoot
$ImguiCandidates = @(
    $env:BASARA_IMGUI_DIR,
    (Join-Path $Root '03_BUILD\PS2Recomp\_deps\imgui-src'),
    (Join-Path $Root '01_REPOS\PS2Recomp\external\imgui'),
    (Join-Path $Root '01_REPOS\imgui')
) | Where-Object { $_ -and (Test-Path (Join-Path $_ 'imgui.cpp')) }
$ImguiDir = $ImguiCandidates | Select-Object -First 1
if (-not $ImguiDir) {
    throw "Dear ImGui source not found. Build PS2Recomp via CMake or set `$env:BASARA_IMGUI_DIR."
}
$ImguiBackends = Join-Path $ImguiDir 'backends'
$ObjDir = Join-Path $Root '03_BUILD\native_launcher'
$OutExe = Join-Path $Root 'Basara2_Launcher.exe'

New-Item -ItemType Directory -Force -Path $ObjDir | Out-Null

$Vcvars = $null
if ($env:VS_VCVARS64 -and (Test-Path $env:VS_VCVARS64)) {
    $Vcvars = $env:VS_VCVARS64
}
if (-not $Vcvars) {
    $VsWhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (Test-Path $VsWhere) {
        $VsRoot = & $VsWhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath 2>$null | Select-Object -First 1
        if ($VsRoot) {
            $Cand = Join-Path $VsRoot 'VC\Auxiliary\Build\vcvars64.bat'
            if (Test-Path $Cand) { $Vcvars = $Cand }
        }
    }
}
if (-not $Vcvars) {
    $VsRoots = @(${env:ProgramFiles(x86)}, $env:ProgramFiles) | Where-Object { $_ }
    $Editions = @('BuildTools', 'Community', 'Professional', 'Enterprise', 'Preview')
    foreach ($base in $VsRoots) {
        foreach ($ver in @('2022', '2019')) {
            foreach ($ed in $Editions) {
                $Cand = Join-Path $base "Microsoft Visual Studio\$ver\$ed\VC\Auxiliary\Build\vcvars64.bat"
                if (Test-Path $Cand) { $Vcvars = $Cand; break }
            }
            if ($Vcvars) { break }
        }
        if ($Vcvars) { break }
    }
}
if (-not $Vcvars) {
    throw "Visual Studio vcvars64.bat not found. Install VS 2019/2022 C++ Tools or set `$env:VS_VCVARS64."
}

$ResOut = Join-Path $ObjDir 'launcher.res'
$RcFile = Join-Path $SrcDir 'launcher.rc'
$CppFiles = @(
    (Join-Path $SrcDir 'launcher.cpp'),
    (Join-Path $ImguiDir 'imgui.cpp'),
    (Join-Path $ImguiDir 'imgui_draw.cpp'),
    (Join-Path $ImguiDir 'imgui_tables.cpp'),
    (Join-Path $ImguiDir 'imgui_widgets.cpp'),
    (Join-Path $ImguiBackends 'imgui_impl_win32.cpp'),
    (Join-Path $ImguiBackends 'imgui_impl_dx11.cpp')
)

foreach ($f in $CppFiles) {
    if (-not (Test-Path $f)) { throw "Missing source file: $f" }
}

$QuotedCpp = ($CppFiles | ForEach-Object { "`"$_`"" }) -join ' '
$Libs = 'd3d11.lib dxgi.lib d3dcompiler.lib windowscodecs.lib dwmapi.lib shell32.lib ole32.lib comdlg32.lib shlwapi.lib bcrypt.lib xinput9_1_0.lib user32.lib gdi32.lib advapi32.lib'

$Cmd = @"
call "$Vcvars" >nul
if errorlevel 1 exit /b 1
rc.exe /nologo /fo "$ResOut" "$RcFile"
if errorlevel 1 exit /b 1
cl.exe /nologo /O2 /EHsc /std:c++20 /utf-8 /MD /DNDEBUG /DUNICODE /D_UNICODE /I"$SrcDir" /I"$ImguiDir" /I"$ImguiBackends" /Fo"$ObjDir\\" /Fd"$ObjDir\launcher.pdb" $QuotedCpp "$ResOut" /Fe:"$OutExe" /link /SUBSYSTEM:WINDOWS $Libs
exit /b %errorlevel%
"@

$BatPath = Join-Path $ObjDir 'build_cmd.bat'
[System.IO.File]::WriteAllText($BatPath, $Cmd, (New-Object System.Text.UTF8Encoding($false)))

cmd.exe /c "`"$BatPath`""
if ($LASTEXITCODE -ne 0) {
    throw "Native launcher build failed with exit code $LASTEXITCODE"
}

Write-Host "[build] Built $OutExe ($([math]::Round((Get-Item $OutExe).Length / 1KB, 1)) KB)"

# Refresh Explorer shell icon cache for the root folder and executable
try {
    Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
public static class ShellRefresh {
    [DllImport("shell32.dll")]
    public static extern void SHChangeNotify(int wEventId, uint uFlags, IntPtr dwItem1, IntPtr dwItem2);
}
"@ -ErrorAction SilentlyContinue
    $pRoot = [System.Runtime.InteropServices.Marshal]::StringToHGlobalUni($Root)
    $pExe  = [System.Runtime.InteropServices.Marshal]::StringToHGlobalUni($OutExe)
    [ShellRefresh]::SHChangeNotify(0x08000000, 0x0000, [IntPtr]::Zero, [IntPtr]::Zero) # SHCNE_ASSOCCHANGED
    [ShellRefresh]::SHChangeNotify(0x00020000, 0x0005, $pRoot, [IntPtr]::Zero)        # SHCNE_UPDATEDIR
    [ShellRefresh]::SHChangeNotify(0x00002000, 0x0005, $pExe, [IntPtr]::Zero)         # SHCNE_UPDATEITEM
    [System.Runtime.InteropServices.Marshal]::FreeHGlobal($pRoot)
    [System.Runtime.InteropServices.Marshal]::FreeHGlobal($pExe)
    Start-Process -FilePath 'ie4uinit.exe' -ArgumentList '-show' -WindowStyle Hidden -Wait -ErrorAction SilentlyContinue
} catch {
    Write-Warning "Icon cache refresh warning: $_"
}
