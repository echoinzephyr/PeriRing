param([string]$PublishDirectory = (Join-Path $PSScriptRoot 'dist-dual'))
$ErrorActionPreference = 'Stop'
$env:DOTNET_CLI_HOME = Join-Path $PSScriptRoot '.dotnet'
$env:DOTNET_CLI_TELEMETRY_OPTOUT = '1'
$env:MSBuildEnableWorkloadResolver = 'false'
$env:NUGET_PACKAGES = Join-Path $env:USERPROFILE '.nuget\packages'
$buildTemp = Join-Path $PSScriptRoot '.dotnet\build-temp'
New-Item -ItemType Directory -Force -Path $buildTemp | Out-Null
$env:TEMP = $buildTemp
$env:TMP = $buildTemp
Push-Location $PSScriptRoot
try {
    $rootOut = [IO.Path]::GetFullPath($PublishDirectory)
    $uiOut = Join-Path $rootOut 'ui'
    New-Item -ItemType Directory -Force -Path $uiOut | Out-Null

    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    $msbuild = $null
    if (Test-Path -LiteralPath $vswhere) {
        $installation = & $vswhere -latest -property installationPath
        if ($installation) {
            $candidate = Join-Path $installation 'MSBuild\Current\Bin\amd64\MSBuild.exe'
            if (Test-Path -LiteralPath $candidate) { $msbuild = $candidate }
        }
    }
    if ($msbuild) {
        & $msbuild BatteryDisplay.csproj /restore /t:Publish /p:Configuration=Release /p:Platform=x64 /p:SelfContained=false /p:NuGetAudit=false /p:RestoreIgnoreFailedSources=true "/p:PublishDir=$uiOut\" /nologo /verbosity:minimal
    } else {
        $publishArgs = @('publish', 'BatteryDisplay.csproj', '-c', 'Release', '-p:Platform=x64', '-p:SelfContained=false', '-p:NuGetAudit=false', '-o', $uiOut)
        if (Test-Path -LiteralPath (Join-Path $PSScriptRoot 'obj\project.assets.json')) { $publishArgs += '--no-restore' }
        & dotnet @publishArgs
    }
    if ($LASTEXITCODE -ne 0) { throw '编译失败' }
    Write-Host "已生成 WinUI 3 面板：$(Join-Path $uiOut 'BatteryDisplay.exe')"

    foreach ($doc in @('README.md', 'SUPPORTED-DEVICES.md', 'THIRD-PARTY-NOTICES.md', 'LICENSE', 'CHANGELOG.md')) {
        $src = Join-Path $PSScriptRoot $doc
        if (Test-Path -LiteralPath $src) { Copy-Item -LiteralPath $src -Destination (Join-Path $rootOut $doc) -Force }
        $dup = Join-Path $uiOut $doc
        if (Test-Path -LiteralPath $dup) { Remove-Item -LiteralPath $dup -Force }
    }

    $nativeCandidates = @(
        (Join-Path $PSScriptRoot 'native\build-msvc\Release\PeriRing.exe'),
        (Join-Path $PSScriptRoot 'native\build-sw\PeriRing.exe'),
        (Join-Path $PSScriptRoot 'native\build\PeriRing.exe')
    )
    $nativeExe = $nativeCandidates | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
    if ($nativeExe) {
        Copy-Item -LiteralPath $nativeExe -Destination (Join-Path $rootOut 'PeriRing.exe') -Force
        Write-Host "已组装原生常驻托盘：$(Join-Path $rootOut 'PeriRing.exe')（来源：$nativeExe）"
    }
} finally { Pop-Location }
