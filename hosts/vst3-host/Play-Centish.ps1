<#
.SYNOPSIS
    Launches Centish (or another mono-to-stereo VST3 bundle) through the opt-in
    Windows ASIO mode of soundor-vst3-host.

.EXAMPLE
    .\Play-Centish.ps1

.EXAMPLE
    .\Play-Centish.ps1 -List

.EXAMPLE
    .\Play-Centish.ps1 -Driver 'AXE IO ASIO' -InputChannel 2 -Frames 64
#>
[CmdletBinding()]
param(
    [string]$HostExe = (Join-Path $PSScriptRoot 'build\asio\bin\soundor-vst3-host.exe'),
    [string]$Plugin = 'D:\code\Centish\.soundor\dist\vst3\Centish.vst3',
    [string]$Driver = 'AXE IO ASIO',
    [Alias('Channel')]
    [int]$InputChannel = 2,
    [int]$Frames = 128,
    [switch]$List
)

$ErrorActionPreference = 'Stop'

if (-not (Test-Path -LiteralPath $HostExe -PathType Leaf)) {
    Write-Error @"
ASIO host executable not found: $HostExe
Build it from $PSScriptRoot with:
  node ../../native-toolchain/src/cli.ts run cmake -S . -B build/asio -G Ninja -DCMAKE_BUILD_TYPE=Release -DSOUNDOR_VST3_HOST_ASIO=ON -DSOUNDOR_VST3_HOST_BUILD_TESTS=ON
  node ../../native-toolchain/src/cli.ts run cmake --build build/asio
"@
    exit 1
}

if ($List) {
    & $HostExe --asio-list
    exit $LASTEXITCODE
}

if (-not (Test-Path -LiteralPath $Plugin)) {
    Write-Error "VST3 bundle not found: $Plugin"
    exit 1
}

& $HostExe --asio $Plugin $Driver $InputChannel $Frames
exit $LASTEXITCODE
