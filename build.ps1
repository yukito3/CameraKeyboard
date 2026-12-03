# CameraKeyboard をビルドして dist\CameraKeyboard.exe を作る
#   pwsh .\build.ps1            # Release
#   pwsh .\build.ps1 -Configuration Debug
param(
    [ValidateSet('Release', 'Debug')]
    [string]$Configuration = 'Release'
)
$ErrorActionPreference = 'Stop'

$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (-not (Test-Path $vswhere)) { throw 'Visual Studio (C++ によるデスクトップ開発) が見つかりません。' }
$msbuild = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 `
    -find 'MSBuild\**\Bin\MSBuild.exe' | Select-Object -First 1
if (-not $msbuild) { throw 'C++ ビルドツール (MSVC) の入った Visual Studio が見つかりません。' }

$proj = Join-Path $PSScriptRoot 'CameraKeyboard.vcxproj'
& $msbuild $proj -nologo -m -v:minimal "-p:Configuration=$Configuration" -p:Platform=x64
if ($LASTEXITCODE -ne 0) { throw "ビルドに失敗しました (exit $LASTEXITCODE)" }

$exe = Join-Path $PSScriptRoot "bin\$Configuration\CameraKeyboard.exe"
if ($Configuration -eq 'Release') {
    $dist = Join-Path $PSScriptRoot 'dist'
    New-Item -ItemType Directory -Force $dist | Out-Null
    Copy-Item $exe $dist -Force
    $exe = Join-Path $dist 'CameraKeyboard.exe'
}
'{0}  ({1:N0} KB)' -f $exe, ((Get-Item $exe).Length / 1KB)
