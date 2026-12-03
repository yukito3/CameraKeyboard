# 配布用の ZIP を作る: dist\CameraKeyboard-<バージョン>.zip
#   pwsh tools\make-zip.ps1          # いまある dist\CameraKeyboard.exe を使う
#   pwsh tools\make-zip.ps1 -Build   # ビルドし直してから作る（アプリを終了しておくこと）
#
# 中身は exe と使い方（package\README.txt）だけ。exe は VC++ ランタイムを静的リンクしているので、
# ほかに同梱するものは無い。
param([switch]$Build)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent

if ($Build) {
    & (Join-Path $root 'build.ps1')
    if ($LASTEXITCODE -ne 0) { throw 'ビルドに失敗しました' }
}
$exe = Join-Path $root 'dist\CameraKeyboard.exe'
if (-not (Test-Path $exe)) { throw 'dist\CameraKeyboard.exe がありません。先に build.ps1 を実行してください。' }

$v = (Get-Item $exe).VersionInfo
$version = '{0}.{1}' -f $v.FileMajorPart, $v.FileMinorPart
if ($v.FileBuildPart -ne 0) { $version += ".$($v.FileBuildPart)" }

$stage = Join-Path $root 'dist\package'
$dir = Join-Path $stage 'CameraKeyboard'
if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
New-Item -ItemType Directory -Force $dir | Out-Null
Copy-Item $exe $dir

# メモ帳の古い版でも文字化けしないよう、BOM 付き UTF-8・CRLF にして入れる
$text = (Get-Content (Join-Path $root 'package\README.txt') -Raw -Encoding UTF8) -replace "`r?`n", "`r`n"
[System.IO.File]::WriteAllText((Join-Path $dir 'README.txt'), $text, (New-Object System.Text.UTF8Encoding($true)))

$zip = Join-Path $root "dist\CameraKeyboard-$version.zip"
if (Test-Path $zip) { Remove-Item $zip -Force }
Compress-Archive -Path $dir -DestinationPath $zip -CompressionLevel Optimal
Remove-Item $stage -Recurse -Force
'{0}  ({1:N0} KB)' -f $zip, ((Get-Item $zip).Length / 1KB)
