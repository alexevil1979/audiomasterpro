# Builds the DSP DLL, the APO, the tests and the UI into .\build
param([switch]$SkipUi, [switch]$SkipTests)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$out = Join-Path $root 'build'
$obj = Join-Path $out 'obj'
New-Item -ItemType Directory -Force $obj | Out-Null

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { $vs = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\2022\BuildTools" }
$vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
if (-not (Test-Path $vcvars)) { throw 'MSVC x64 build tools not found' }
cmd /c "`"$vcvars`" >nul && set" | ForEach-Object { if ($_ -match '^([^=]+)=(.*)$') { Set-Item "env:$($Matches[1])" $Matches[2] } }

function Invoke-Cl([string]$target, [string[]]$sources, [string[]]$extra, [string[]]$link) {
    $dir = Join-Path $obj ([IO.Path]::GetFileNameWithoutExtension($target))
    New-Item -ItemType Directory -Force $dir | Out-Null
    $args_ = @('/nologo', '/std:c++20', '/O2', '/fp:precise', '/EHsc', '/MT', '/W3', '/utf-8', '/DUNICODE', '/D_UNICODE', '/DNOMINMAX', "/Fo$dir\") +
        $extra + ($sources | ForEach-Object { Join-Path $root $_ }) + @('/link', "/OUT:$(Join-Path $out $target)", "/IMPLIB:$dir\import.lib") + $link
    & cl.exe @args_
    if ($LASTEXITCODE) { throw "build failed: $target" }
}

$libs = @('ole32.lib', 'advapi32.lib', 'shell32.lib')
Invoke-Cl 'AudioMasterDsp.dll' @('src\dsp\Processor.cpp', 'src\api\Api.cpp') @('/LD') $libs
Invoke-Cl 'AudioMasterApo.dll' @('src\dsp\Processor.cpp', 'src\apo\Apo.cpp') @('/LD') ($libs + "/DEF:$(Join-Path $root 'src\apo\Apo.def')")

if (-not $SkipTests) {
    Invoke-Cl 'dsp_tests.exe' @('src\dsp\Processor.cpp', 'tests\dsp_tests.cpp') @() $libs
    Invoke-Cl 'apo_host.exe' @('tests\apo_host.cpp') @() $libs
    $env:AMP_STATE_DIR = Join-Path $out 'test-state'
    $env:AMP_IPC_NAMESPACE = "test$PID"
    New-Item -ItemType Directory -Force $env:AMP_STATE_DIR | Out-Null
    Remove-Item (Join-Path $env:AMP_STATE_DIR 'state.bin') -ErrorAction SilentlyContinue
    & "$out\dsp_tests.exe"; if ($LASTEXITCODE) { throw 'DSP tests failed' }
    Remove-Item (Join-Path $env:AMP_STATE_DIR '*.bin') -ErrorAction SilentlyContinue
    & "$out\apo_host.exe" "$out\AudioMasterApo.dll" "$out\AudioMasterDsp.dll"; if ($LASTEXITCODE) { throw 'APO host test failed' }
    Remove-Item env:AMP_STATE_DIR, env:AMP_IPC_NAMESPACE
}

if (-not $SkipUi) {
    dotnet publish (Join-Path $root 'ui\AudioMasterPro.csproj') -c Release -o $out --nologo -v quiet
    if ($LASTEXITCODE) { throw 'UI build failed' }
    Copy-Item (Join-Path $PSScriptRoot 'device.ps1'), (Join-Path $PSScriptRoot 'auto.ps1') $out -Force
}
Write-Host "Build complete: $out"
