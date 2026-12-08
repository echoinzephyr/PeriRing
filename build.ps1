param([string]$PublishDirectory = (Join-Path $PSScriptRoot 'dist-winui'))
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
        & $msbuild BatteryDisplay.csproj /restore /t:Publish /p:Configuration=Release /p:Platform=x64 /p:SelfContained=false /p:NuGetAudit=false /p:RestoreIgnoreFailedSources=true "/p:PublishDir=$([IO.Path]::GetFullPath($PublishDirectory))\" /nologo /verbosity:minimal
    } else {
        $publishArgs = @('publish', 'BatteryDisplay.csproj', '-c', 'Release', '-p:Platform=x64', '-p:SelfContained=false', '-p:NuGetAudit=false', '-o', ([IO.Path]::GetFullPath($PublishDirectory)))
        if (Test-Path -LiteralPath (Join-Path $PSScriptRoot 'obj\project.assets.json')) { $publishArgs += '--no-restore' }
        & dotnet @publishArgs
    }
    if ($LASTEXITCODE -ne 0) { throw '编译失败' }
    Write-Host "已生成 WinUI 3 面板：$(Join-Path $PublishDirectory 'BatteryDisplay.exe')"

    $nativeCandidates = @(
        (Join-Path $PSScriptRoot 'native\build-msvc\Release\PeriRing.exe'),
        (Join-Path $PSScriptRoot 'native\build-sw\PeriRing.exe'),
        (Join-Path $PSScriptRoot 'native\build\PeriRing.exe')
    )
    $nativeExe = $nativeCandidates | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
    if ($nativeExe) {
        Copy-Item -LiteralPath $nativeExe -Destination (Join-Path $PublishDirectory 'PeriRing.exe') -Force
        Write-Host "已组装原生常驻托盘：$(Join-Path $PublishDirectory 'PeriRing.exe')（来源：$nativeExe）"
    }
} finally { Pop-Location }
