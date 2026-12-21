<#
.SYNOPSIS
    Launches a mono-to-stereo VST3 bundle through the opt-in
    Windows ASIO mode of soundor-vst3-host, restoring saved ASIO settings unless
    explicitly overridden on the command line.

.EXAMPLE
    .\Play-Asio.ps1 -Plugin '.\Effect.vst3'

.EXAMPLE
    .\Play-Asio.ps1 -List

.EXAMPLE
    .\Play-Asio.ps1 -Plugin '.\Effect.vst3' -Driver 'Example ASIO' -InputChannel 2 -Frames 64
#>
[CmdletBinding()]
param(
    [string]$HostExe = (Join-Path $PSScriptRoot 'build\asio\bin\soundor-vst3-host.exe'),
    [string]$Plugin,
    [string]$Driver,
    [Alias('Channel')]
    [int]$InputChannel,
    [int]$Frames,
    [switch]$NoToolbar,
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

if ([string]::IsNullOrWhiteSpace($Plugin)) {
    Write-Error 'Specify -Plugin <bundle.vst3> or -List.'
    exit 1
}
if (-not (Test-Path -LiteralPath $Plugin)) {
    Write-Error "VST3 bundle not found: $Plugin"
    exit 1
}

$hostArgs = [System.Collections.Generic.List[string]]::new()
$hostArgs.Add('--asio-settings')
$hostArgs.Add($Plugin)

if ($PSBoundParameters.ContainsKey('Driver')) {
    $hostArgs.Add('--driver')
    $hostArgs.Add($Driver)
}
if ($PSBoundParameters.ContainsKey('InputChannel')) {
    $hostArgs.Add('--input')
    $hostArgs.Add([string]$InputChannel)
}
if ($PSBoundParameters.ContainsKey('Frames')) {
    $hostArgs.Add('--frames')
    $hostArgs.Add([string]$Frames)
}

if ($NoToolbar) {
    $hostArgs.Add('--no-toolbar')
}

& $HostExe @hostArgs
exit $LASTEXITCODE
