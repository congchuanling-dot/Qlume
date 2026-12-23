param(
    [ValidateSet('start', 'restart', 'stop')]
    [string] $Action = 'start'
)

$ErrorActionPreference = 'Stop'
$buildDir = Join-Path $PSScriptRoot 'build'
$exe = Join-Path $buildDir 'qlume.exe'
$stdout = Join-Path $buildDir 'qlume.stdout.log'
$stderr = Join-Path $buildDir 'qlume.stderr.log'

if (-not (Test-Path -LiteralPath $buildDir -PathType Container)) {
    if ($Action -eq 'stop') {
        Write-Host 'Qlume is not running.'
        return
    }
    throw 'Build Qlume first with cmake --preset win64 and cmake --build --preset win64.'
}

$launchLock = [IO.File]::Open((Join-Path $buildDir 'qlume.launch.lock'), 'OpenOrCreate', 'Write', 'None')
try {
    $running = @(Get-Process -Name 'qlume' -ErrorAction SilentlyContinue |
        Where-Object { $_.Path -eq $exe })

    if ($Action -eq 'start' -and $running.Count -gt 0) {
        Write-Host "Qlume is already running (PID $($running.Id -join ', '))."
        return
    }

    if ($Action -ne 'stop') {
        if (-not (Test-Path -LiteralPath $exe -PathType Leaf)) {
            throw 'Build Qlume first with cmake --preset win64 and cmake --build --preset win64.'
        }

        Push-Location -LiteralPath $PSScriptRoot
        try {
            & $exe --check
            if ($LASTEXITCODE -ne 0) { throw 'Qlume configuration check failed.' }

            $config = Get-Content -LiteralPath 'config/config.json' -Encoding UTF8 -Raw | ConvertFrom-Json
            $keyName = $config.ai.api_key_env
            if (-not [Environment]::GetEnvironmentVariable($keyName)) {
                throw "Set the environment variable $keyName before starting Qlume."
            }
        } finally {
            Pop-Location
        }
    }

    foreach ($process in $running) {
        if (-not $process.HasExited) {
            # Retain the native handle before signalling a process started by another shell.
            [void]$process.Handle
            $eventName = "Local\QlumeStop-$($process.Id)"
            try {
                $signal = [Threading.EventWaitHandle]::OpenExisting($eventName)
            } catch {
                if ($process.HasExited) { continue }
                throw "No shutdown event for PID $($process.Id). Close the old build with Ctrl+C."
            }
            try {
                [void]$signal.Set()
            } finally {
                $signal.Dispose()
            }
            if (-not $process.WaitForExit(90000)) {
                throw "Qlume is still shutting down (PID $($process.Id))."
            }
            if ($null -ne $process.ExitCode -and $process.ExitCode -ne 0) {
                Write-Warning "Qlume exited with code $($process.ExitCode). Some pending work may have been interrupted."
            }
        }
    }

    if ($Action -eq 'stop') {
        Write-Host 'Qlume is stopped.'
        return
    }

    $process = Start-Process -FilePath $exe -WorkingDirectory $PSScriptRoot -WindowStyle Hidden `
        -RedirectStandardOutput $stdout -RedirectStandardError $stderr -PassThru
    if ($process.WaitForExit(1000)) {
        throw "Qlume exited during startup (code $($process.ExitCode)). See $stderr and $stdout."
    }

    Write-Host "Qlume is running (PID $($process.Id)). Logs:"
    Write-Host "  $stdout"
    Write-Host "  $stderr"
} finally {
    $launchLock.Dispose()
}
