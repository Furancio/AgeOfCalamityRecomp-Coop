param([string]$Output = "")
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
$build = Join-Path $repo 'build'
New-Item -ItemType Directory -Force -Path $build | Out-Null
if (-not $Output) { $Output = Join-Path $build 'AoC-Coop-SourceSetup.exe' }
Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem
$package = Join-Path $build 'source.zip'
if (Test-Path -LiteralPath $package) { Remove-Item -LiteralPath $package }
$zip = [IO.Compression.ZipFile]::Open($package, [IO.Compression.ZipArchiveMode]::Create)
try {
    foreach ($folder in @('mod', 'patches', 'tools')) {
        $root = Join-Path $repo $folder
        foreach ($file in Get-ChildItem -LiteralPath $root -File -Recurse) {
            if ($file.FullName -match '__pycache__' -or $file.Extension -eq '.pyc') { continue }
            $entry = $file.FullName.Substring($repo.Length + 1).Replace('\', '/')
            [IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip, $file.FullName, $entry, [IO.Compression.CompressionLevel]::Optimal) | Out-Null
        }
    }
} finally { $zip.Dispose() }
$version = Join-Path $build 'version.txt'
[IO.File]::WriteAllText($version, '1.0.35')
$csc = Join-Path $env:WINDIR 'Microsoft.NET\Framework64\v4.0.30319\csc.exe'
& $csc /nologo /target:winexe /platform:x64 /optimize+ /codepage:65001 `
    "/out:$Output" "/win32manifest:$PSScriptRoot\setup.manifest" `
    /r:System.dll /r:System.Core.dll /r:System.Drawing.dll /r:System.Windows.Forms.dll /r:Microsoft.CSharp.dll `
    /r:System.IO.Compression.dll /r:System.IO.Compression.FileSystem.dll /r:System.Web.Extensions.dll `
    "/resource:$package,source.zip" "/resource:$version,version.txt" (Join-Path $PSScriptRoot 'Setup.cs')
if ($LASTEXITCODE -ne 0) { throw 'Installer compilation failed.' }
Write-Output "Built source-only installer: $Output"
