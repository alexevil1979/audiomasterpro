# Builds everything, runs the tests and produces build\dist\AudioMasterPro-Setup-<version>.exe.
# Needs Inno Setup 6. The .NET runtime is bundled, so the target machine needs nothing else.
param([switch]$TestBuild)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$build = Join-Path $root 'build'
$package = Join-Path $build 'package'

$iscc = @("$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe", "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe") |
    Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $iscc) { throw 'Inno Setup 6 not found: winget install JRSoftware.InnoSetup' }

& (Join-Path $PSScriptRoot 'build.ps1')

if (Test-Path $package) { Remove-Item $package -Recurse -Force }
[xml]$project = Get-Content (Join-Path $root 'ui\AudioMasterPro.csproj')
$version = "$($project.Project.PropertyGroup.Version)".Trim()
dotnet publish (Join-Path $root 'ui\AudioMasterPro.csproj') -c Release -r win-x64 --self-contained true -p:DebugType=none -o $package --nologo -v quiet
if ($LASTEXITCODE) { throw 'self-contained publish failed' }
foreach ($file in 'build\AudioMasterDsp.dll', 'build\AudioMasterApo.dll', 'scripts\device.ps1', 'scripts\auto.ps1') {
    Copy-Item (Join-Path $root $file) $package -Force
}

$options = @("/DAppVersion=$version", '/Qp')
if ($TestBuild) { $options += '/DTestBuild' }
& $iscc @options (Join-Path $root 'installer\AudioMasterPro.iss')
if ($LASTEXITCODE) { throw 'installer compilation failed' }
Get-ChildItem (Join-Path $build 'dist') -Filter *.exe | ForEach-Object { '{0}  {1:N1} MB  SHA256 {2}' -f $_.FullName, ($_.Length / 1MB), (Get-FileHash $_.FullName).Hash }
