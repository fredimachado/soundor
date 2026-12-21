param(
    [Parameter(Mandatory = $true)]
    [string]$LauncherPath
)

$ErrorActionPreference = 'Stop'

$tempRoot = $null
$origLocalAppData = $env:LOCALAPPDATA
$origStubLog = $env:SOUNDOR_STUB_LOG
$origStubExit = $env:SOUNDOR_STUB_EXIT
$failures = 0

function New-PrivateTempDir {
    $base = [System.IO.Path]::GetTempPath()
    for ($attempt = 0; $attempt -lt 64; $attempt++) {
        $candidate = Join-Path $base ("soundor-launcher-test-$PID-" + [guid]::NewGuid().ToString('N'))
        if (-not (Test-Path -LiteralPath $candidate)) {
            try {
                [void](New-Item -ItemType Directory -Path $candidate -ErrorAction Stop)
                return $candidate
            } catch {
                if (Test-Path -LiteralPath $candidate) { continue }
                throw
            }
        }
    }
    throw 'Could not create exclusive temporary directory for launcher test'
}

function Assert-Args {
    param(
        [string]$CaseName,
        [string[]]$Expected,
        [int]$ExpectedExit,
        [string[]]$LauncherArgs
    )

    $logFile = Join-Path $tempRoot ($CaseName + '.json')
    if (Test-Path -LiteralPath $logFile) {
        Remove-Item -LiteralPath $logFile -Force
    }
    $env:SOUNDOR_STUB_LOG = $logFile
    $env:SOUNDOR_STUB_EXIT = [string]$ExpectedExit

    & pwsh -NoProfile -File $LauncherPath @LauncherArgs
    $actualExit = $LASTEXITCODE

    if ($actualExit -ne $ExpectedExit) {
        Write-Host "FAILED [$CaseName]: exit=$actualExit expected=$ExpectedExit"
        $script:failures++
        return
    }

    if (-not (Test-Path -LiteralPath $logFile)) {
        Write-Host "FAILED [$CaseName]: stub host was not invoked"
        $script:failures++
        return
    }

    $raw = Get-Content -LiteralPath $logFile -Raw
    $parsed = ConvertFrom-Json -InputObject $raw
    $actual = @($parsed)

    if ($actual.Count -ne $Expected.Count) {
        Write-Host ("FAILED [$CaseName]: arg count=$($actual.Count) expected=$($Expected.Count) actual=[$($actual -join ', ')] expected=[$($Expected -join ', ')]")
        $script:failures++
        return
    }

    for ($i = 0; $i -lt $Expected.Count; $i++) {
        if ($actual[$i] -ne $Expected[$i]) {
            Write-Host ("FAILED [$CaseName]: arg[$i]='$($actual[$i])' expected='$($Expected[$i])'")
            $script:failures++
            return
        }
    }
}

try {
    $tempRoot = New-PrivateTempDir
    $localAppData = Join-Path $tempRoot 'LocalAppData'
    New-Item -ItemType Directory -Path $localAppData -Force | Out-Null
    $env:LOCALAPPDATA = $localAppData

    $fakeBundle = Join-Path $tempRoot 'TestEffect.vst3'
    New-Item -ItemType Directory -Path $fakeBundle -Force | Out-Null

    $stubPath = Join-Path $tempRoot 'stub-host.ps1'
    @'
$items = @($args | ForEach-Object { [string]$_ })
$json = ConvertTo-Json -InputObject $items -Compress
if ($items.Count -eq 1) {
    $json = "[$json]"
}
[System.IO.File]::WriteAllText($env:SOUNDOR_STUB_LOG, $json, [System.Text.UTF8Encoding]::new($false))
exit ([int]$env:SOUNDOR_STUB_EXIT)
'@ | Set-Content -LiteralPath $stubPath -Encoding utf8NoBOM

    # 1. Defaults: must NOT pass unbound --driver / --input / --frames over saved settings.
    Assert-Args -CaseName 'defaults' -Expected @('--asio-settings', $fakeBundle) -ExpectedExit 0 `
        -LauncherArgs @('-HostExe', $stubPath, '-Plugin', $fakeBundle)

    # 2. Individual overrides forward only explicitly bound flags.
    Assert-Args -CaseName 'driver-only' -Expected @('--asio-settings', $fakeBundle, '--driver', 'Custom ASIO') -ExpectedExit 0 `
        -LauncherArgs @('-HostExe', $stubPath, '-Plugin', $fakeBundle, '-Driver', 'Custom ASIO')

    Assert-Args -CaseName 'input-only' -Expected @('--asio-settings', $fakeBundle, '--input', '1') -ExpectedExit 0 `
        -LauncherArgs @('-HostExe', $stubPath, '-Plugin', $fakeBundle, '-InputChannel', '1')

    Assert-Args -CaseName 'bare-editor' -Expected @('--asio-settings', $fakeBundle, '--no-toolbar') -ExpectedExit 0 `
        -LauncherArgs @('-HostExe', $stubPath, '-Plugin', $fakeBundle, '-NoToolbar')

    Assert-Args -CaseName 'frames-only' -Expected @('--asio-settings', $fakeBundle, '--frames', '64') -ExpectedExit 0 `
        -LauncherArgs @('-HostExe', $stubPath, '-Plugin', $fakeBundle, '-Frames', '64')

    Assert-Args -CaseName 'all-overrides' -Expected @('--asio-settings', $fakeBundle, '--driver', 'Example ASIO', '--input', '2', '--frames', '128') -ExpectedExit 0 `
        -LauncherArgs @('-HostExe', $stubPath, '-Plugin', $fakeBundle, '-Driver', 'Example ASIO', '-InputChannel', '2', '-Frames', '128')

    # 3. -Channel alias forwards as --input.
    Assert-Args -CaseName 'channel-alias' -Expected @('--asio-settings', $fakeBundle, '--input', '3') -ExpectedExit 0 `
        -LauncherArgs @('-HostExe', $stubPath, '-Plugin', $fakeBundle, '-Channel', '3')

    # 4. -List forwards --asio-list even when plugin path is nonexistent.
    Assert-Args -CaseName 'list' -Expected @('--asio-list') -ExpectedExit 0 `
        -LauncherArgs @('-HostExe', $stubPath, '-Plugin', (Join-Path $tempRoot 'Missing.vst3'), '-List')

    # 5. Failing host exit codes propagate cleanly.
    Assert-Args -CaseName 'exit-64' -Expected @('--asio-settings', $fakeBundle) -ExpectedExit 64 `
        -LauncherArgs @('-HostExe', $stubPath, '-Plugin', $fakeBundle)

    Assert-Args -CaseName 'exit-1' -Expected @('--asio-settings', $fakeBundle) -ExpectedExit 1 `
        -LauncherArgs @('-HostExe', $stubPath, '-Plugin', $fakeBundle)

    if ($failures -eq 0) {
        Write-Host 'soundor_vst3_host_launcher_test: all checks passed'
        exit 0
    }
    exit 1
}
finally {
    $env:LOCALAPPDATA = $origLocalAppData
    $env:SOUNDOR_STUB_LOG = $origStubLog
    $env:SOUNDOR_STUB_EXIT = $origStubExit
    if ($tempRoot -and (Test-Path -LiteralPath $tempRoot)) {
        Remove-Item -LiteralPath $tempRoot -Recurse -Force -ErrorAction SilentlyContinue
    }
}
