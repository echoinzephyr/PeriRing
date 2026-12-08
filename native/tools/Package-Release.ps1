param(
    [string]$Version = '2.0.0',
    [string]$Arch = 'x64',
    [string]$BuildDir = (Join-Path $PSScriptRoot '..\build')
)
$ErrorActionPreference = 'Stop'

$nativeRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$repoRoot = [IO.Path]::GetFullPath((Join-Path $nativeRoot '..'))
$exe = Join-Path $BuildDir 'PeriRing.exe'

if (!(Test-Path -LiteralPath $exe)) {
    throw "PeriRing.exe not found at $exe. Run CMake Release build first."
}

# Verify zero non-Windows DLL dependencies when objdump is available
$objdump = Get-Command objdump -ErrorAction SilentlyContinue
if ($objdump) {
    $dlls = (& objdump -p $exe | Select-String 'DLL Name:' | ForEach-Object { ($_ -split 'DLL Name:\s*')[1].Trim() })
    $forbidden = $dlls | Where-Object { $_ -match 'libgcc|libstdc\+\+|libwinpthread|msvcp|vcruntime|coreclr|Microsoft\.WindowsAppRuntime' }
    if ($forbidden) {
        throw ("Unexpected non-system DLL dependencies found: " + ($forbidden -join ', '))
    }
    Write-Host ("Verified system-only DLL imports (" + $dlls.Count + " Windows DLLs)")
}

$releaseDir = Join-Path $nativeRoot 'release'
New-Item -ItemType Directory -Force -Path $releaseDir | Out-Null

$stage = Join-Path $nativeRoot ('.stage-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Force -Path $stage | Out-Null
try {
    Copy-Item -LiteralPath $exe -Destination (Join-Path $stage 'PeriRing.exe') -Force
    $devicesJson = Join-Path $nativeRoot 'data\devices.json'
    if (Test-Path -LiteralPath $devicesJson) {
        New-Item -ItemType Directory -Force -Path (Join-Path $stage 'data') | Out-Null
        Copy-Item -LiteralPath $devicesJson -Destination (Join-Path $stage 'data\devices.json') -Force
    }
    Copy-Item -LiteralPath (Join-Path $repoRoot 'LICENSE') -Destination (Join-Path $stage 'LICENSE') -Force
    Copy-Item -LiteralPath (Join-Path $repoRoot 'THIRD-PARTY-NOTICES.md') -Destination (Join-Path $stage 'THIRD-PARTY-NOTICES.md') -Force
    # Mark portable ZIP so extracted copy stores settings in local data/
    [IO.File]::WriteAllText((Join-Path $stage 'portable.txt'), "Portable mode enabled. Delete this file to store data in %LOCALAPPDATA%\PeriRing.`n")

    $zipPath = Join-Path $releaseDir "PeriRing-v$Version-portable-win-$Arch.zip"
    if (Test-Path -LiteralPath $zipPath) { Remove-Item -LiteralPath $zipPath -Force }
    Compress-Archive -Path (Join-Path $stage '*') -DestinationPath $zipPath -Force

    $exeSizeKB = [math]::Round((Get-Item -LiteralPath $exe).Length / 1KB, 1)
    $zipSizeKB = [math]::Round((Get-Item -LiteralPath $zipPath).Length / 1KB, 1)
    $zipHash = (Get-FileHash -LiteralPath $zipPath -Algorithm SHA256).Hash.ToLowerInvariant()
    $exeHash = (Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash.ToLowerInvariant()

    $shaLines = @(
        "$zipHash  $([IO.Path]::GetFileName($zipPath))"
        "$exeHash  PeriRing.exe"
    )

    $iscc = Get-Command iscc -ErrorAction SilentlyContinue
    if ($iscc -and $Arch -eq 'x64') {
        & $iscc.Source (Join-Path $nativeRoot 'installer\PeriRing.iss')
        $setupExe = Join-Path $releaseDir "PeriRing-Setup-v$Version-x64.exe"
        if (Test-Path -LiteralPath $setupExe) {
            $setupHash = (Get-FileHash -LiteralPath $setupExe -Algorithm SHA256).Hash.ToLowerInvariant()
            $shaLines += "$setupHash  $([IO.Path]::GetFileName($setupExe))"
        }
    }

    $shaFile = Join-Path $releaseDir "PeriRing-v$Version-SHA256.txt"
    [IO.File]::WriteAllText($shaFile, ($shaLines -join "`n") + "`n", [Text.UTF8Encoding]::new($false))

    Write-Host "PeriRing.exe: $exeSizeKB KB"
    Write-Host "Portable ZIP: $zipPath ($zipSizeKB KB)"
    Write-Host "SHA256 file:  $shaFile"
} finally {
    if (Test-Path -LiteralPath $stage) { Remove-Item -LiteralPath $stage -Recurse -Force -ErrorAction SilentlyContinue }
}
