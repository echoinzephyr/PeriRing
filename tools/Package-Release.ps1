param([string]$Version)
$ErrorActionPreference = 'Stop'
$projectRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$projectXml = [xml](Get-Content -LiteralPath (Join-Path $projectRoot 'BatteryDisplay.csproj') -Raw -Encoding UTF8)
if (!$Version) { $Version = $projectXml.Project.PropertyGroup.Version }
if ($projectXml.Project.PropertyGroup.Version -ne $Version) { throw '打包版本与项目版本不一致。' }
$stage = Join-Path $projectRoot ('.dotnet\package-' + [guid]::NewGuid().ToString('N'))
$releaseDirectory = Join-Path $projectRoot 'release'
New-Item -ItemType Directory -Force -Path $releaseDirectory | Out-Null
try {
    & (Join-Path $projectRoot 'build.ps1') -PublishDirectory $stage
    $required = @('PeriRing.exe', 'README.md', 'SUPPORTED-DEVICES.md', 'THIRD-PARTY-NOTICES.md', 'LICENSE', 'CHANGELOG.md',
        'ui\BatteryDisplay.exe', 'ui\BatteryDisplay.dll', 'ui\BatteryDisplay.deps.json', 'ui\BatteryDisplay.runtimeconfig.json',
        'ui\resources.pri', 'ui\App.xbf', 'ui\periring.ico', 'ui\periring-64.png')
    foreach ($name in $required) {
        if (!(Test-Path -LiteralPath (Join-Path $stage $name))) { throw "发布文件缺失：$name" }
    }
    $stagePrefix = $stage.TrimEnd('\') + '\'
    $unexpected = Get-ChildItem -LiteralPath $stage -Recurse -File | Where-Object {
        $rel = $_.FullName.Substring($stagePrefix.Length)
        $rel -match '(^|[\\/])data([\\/]|$)' -or
        ($_.Extension -notin @('.dll', '.exe', '.json', '.pri', '.xbf', '.ico', '.png', '.md', '.pdb') -and $_.Name -ne 'LICENSE') -or
            $_.Name -match '^(diagnostics|settings|battery-cache|battery-history|self-test|ui-self-test|update-check)\.json$|-error\.txt$|^ui-startup\.log$|^winui-|^combined-|^concentric-|^dotring-|^icon-|^separated-'
    }
    if ($unexpected) { throw ('发布目录包含非发布文件：' + ($unexpected.Name -join ', ')) }
    $zip = Join-Path $releaseDirectory "PeriRing-v$Version-win-x64.zip"
    Compress-Archive -Path (Join-Path $stage '*') -DestinationPath $zip -Force
    $fullHash = (Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash.ToLowerInvariant()
    $fullSize = (Get-Item -LiteralPath $zip).Length

    # Build lightweight app-only delta patch containing only per-release app files (excluding unchanged framework DLLs).
    $appStage = Join-Path $projectRoot ('.dotnet\package-app-' + [guid]::NewGuid().ToString('N'))
    $appFileSet = [System.Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    $runtimeFiles = [ordered]@{}
    try {
        New-Item -ItemType Directory -Force -Path $appStage | Out-Null
        $allFiles = Get-ChildItem -LiteralPath $stage -Recurse -File | Sort-Object FullName
        foreach ($file in $allFiles) {
            $rel = $file.FullName.Substring($stagePrefix.Length).Replace('\', '/')
            $isAppFile = ($rel -match '^(PeriRing\.exe$|LICENSE$|[^/]+\.md$|ui/(BatteryDisplay\.|resources\.pri$|App\.xbf$|periring\.ico$|periring-64\.png$))')
            if ($isAppFile) {
                [void]$appFileSet.Add($rel)
                $dest = Join-Path $appStage ($rel.Replace('/', '\'))
                New-Item -ItemType Directory -Force -Path (Split-Path -Parent $dest) | Out-Null
                Copy-Item -LiteralPath $file.FullName -Destination $dest -Force
            } else {
                $runtimeFiles[$rel] = (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
            }
        }
        $appZip = Join-Path $releaseDirectory "PeriRing-v$Version-app-win-x64.zip"
        Compress-Archive -Path (Join-Path $appStage '*') -DestinationPath $appZip -Force
        $appHash = (Get-FileHash -LiteralPath $appZip -Algorithm SHA256).Hash.ToLowerInvariant()
        $appSize = (Get-Item -LiteralPath $appZip).Length
    } finally {
        if (Test-Path -LiteralPath $appStage) { Remove-Item -LiteralPath $appStage -Recurse -Force -ErrorAction SilentlyContinue }
    }

    $manifestFile = Join-Path $releaseDirectory "PeriRing-v$Version-manifest.json"
    $manifest = [ordered]@{
        Version = $Version
        Full = [ordered]@{ Name = [IO.Path]::GetFileName($zip); Size = $fullSize; Sha256 = $fullHash }
        App = [ordered]@{ Name = [IO.Path]::GetFileName($appZip); Size = $appSize; Sha256 = $appHash; Files = @($appFileSet | Sort-Object) }
        RuntimeFiles = $runtimeFiles
    }
    [IO.File]::WriteAllText($manifestFile, ($manifest | ConvertTo-Json -Depth 4) + "`n", [Text.UTF8Encoding]::new($false))
    $manifestHash = (Get-FileHash -LiteralPath $manifestFile -Algorithm SHA256).Hash.ToLowerInvariant()

    $nativeOut = Join-Path $releaseDirectory 'PeriRing.exe'
    Copy-Item -LiteralPath (Join-Path $stage 'PeriRing.exe') -Destination $nativeOut -Force
    $nativeHash = (Get-FileHash -LiteralPath $nativeOut -Algorithm SHA256).Hash.ToLowerInvariant()

    $hashFile = Join-Path $releaseDirectory "PeriRing-v$Version-SHA256.txt"
    $hashLines = @(
        "$fullHash  $([IO.Path]::GetFileName($zip))"
        "$appHash  $([IO.Path]::GetFileName($appZip))"
        "$manifestHash  $([IO.Path]::GetFileName($manifestFile))"
        "$nativeHash  PeriRing.exe"
    ) -join "`n"
    [IO.File]::WriteAllText($hashFile, $hashLines + "`n", [Text.UTF8Encoding]::new($false))
    Write-Host "发布包：$zip ($([math]::Round($fullSize / 1MB, 2)) MB)"
    Write-Host "增量包：$appZip ($([math]::Round($appSize / 1KB, 1)) KB)"
    Write-Host "清单：$manifestFile"
    Write-Host "SHA256：$fullHash"
} finally {
    if (Test-Path -LiteralPath $stage) { Remove-Item -LiteralPath $stage -Recurse -Force -ErrorAction SilentlyContinue }
}
