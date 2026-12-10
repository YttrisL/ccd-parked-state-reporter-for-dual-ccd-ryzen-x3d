<#
.SYNOPSIS
    Installs CcdParkWidget into %APPDATA%\CcdParkWidget, sets it to start with Windows and starts it.

.DESCRIPTION
    Copies CcdParkWidget.exe into the folder that holds its settings (%APPDATA%\CcdParkWidget\settings.ini):
    no administrator rights needed. Run it again to update: a running widget is closed, replaced and
    restarted. Your settings and labels are kept.
    A copy installed by an earlier version in "C:\Program Files\CcdParkWidget" is removed (Windows asks for
    administrator rights for that).

.PARAMETER NoAutostart
    Do not set the widget to start with Windows. It can still be turned on from its right-click menu.

.PARAMETER NoStart
    Do not start the widget after installing.

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File .\Install.ps1
#>
[CmdletBinding()]
param(
    [switch]$NoAutostart,
    [switch]$NoStart
)

$ErrorActionPreference = 'Stop'
$AppName     = 'CcdParkWidget'
$Destination = Join-Path $env:APPDATA $AppName           # same folder as settings.ini
$Exe         = Join-Path $Destination "$AppName.exe"
$OldDir      = Join-Path $env:ProgramFiles $AppName      # install folder of earlier versions
$RunKey      = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'

function Test-Admin {
    $id = [Security.Principal.WindowsIdentity]::GetCurrent()
    (New-Object Security.Principal.WindowsPrincipal $id).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

# Earlier versions installed to Program Files: remove that copy (its exe, then the folder if it is empty).
function Remove-OldInstall {
    $oldExe = Join-Path $OldDir "$AppName.exe"
    if (-not (Test-Path -LiteralPath $oldExe)) { return }
    $lit = { param($s) "'" + ($s -replace "'", "''") + "'" }
    $script = "`$ErrorActionPreference = 'Stop'; Remove-Item -LiteralPath $(& $lit $oldExe) -Force; " +
              "if (-not (Get-ChildItem -LiteralPath $(& $lit $OldDir) -Force)) { Remove-Item -LiteralPath $(& $lit $OldDir) -Force }"
    try { & ([scriptblock]::Create($script)) } catch { }
    if ((Test-Path -LiteralPath $oldExe) -and -not (Test-Admin)) {
        Write-Host "Removing the old copy in $OldDir (Windows asks for administrator rights)..."
        $enc = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($script))
        try {
            Start-Process -FilePath powershell.exe -Verb RunAs -WindowStyle Hidden -Wait `
                          -ArgumentList "-NoProfile -EncodedCommand $enc"
        } catch { }   # declined: reported below
    }
    if (Test-Path -LiteralPath $oldExe) {
        Write-Host "The old copy could not be removed: you can delete $OldDir yourself." -ForegroundColor Yellow
    } else {
        Write-Host "Removed the old copy in $OldDir"
    }
}

try {
    $src = Join-Path $PSScriptRoot "$AppName.exe"
    if (-not (Test-Path -LiteralPath $src)) { throw "$AppName.exe not found next to Install.ps1." }

    $running = @(Get-Process -Name $AppName -ErrorAction SilentlyContinue)
    if ($running.Count -gt 0) {
        Write-Host 'Closing the running widget...'
        $running | Stop-Process -Force
        $running | Wait-Process -Timeout 10 -ErrorAction SilentlyContinue
    }

    New-Item -ItemType Directory -Force -Path $Destination | Out-Null
    if ((Resolve-Path -LiteralPath $src).Path -ne $Exe) {   # run from the install folder itself: nothing to copy
        Copy-Item -LiteralPath $src -Destination $Exe -Force
    }
    Unblock-File -LiteralPath $Exe   # downloaded as a ZIP: no SmartScreen prompt on first start
    Write-Host "Installed to $Destination"

    Remove-OldInstall

    # Start with Windows: on unless -NoAutostart. An existing entry always points to the installed copy.
    $hasRun = $null -ne (Get-ItemProperty -Path $RunKey -Name $AppName -ErrorAction SilentlyContinue)
    if (-not $NoAutostart -or $hasRun) {
        if (-not (Test-Path $RunKey)) { New-Item -Path $RunKey | Out-Null }
        Set-ItemProperty -Path $RunKey -Name $AppName -Value "`"$Exe`""
        Write-Host 'Starts with Windows (untick "Start with Windows" in its right-click menu to turn it off).'
    }

    if ($NoStart) {
        Write-Host "Start it from $Exe"
    } elseif (Test-Admin) {
        Write-Host "Start it from $Exe as your normal user (it does not need administrator rights)."
    } else {
        Start-Process -FilePath $Exe -WorkingDirectory $Destination   # not this folder: it would stay in use
        Write-Host 'Widget started. Right-click it for options.'
    }
} catch {
    Write-Host "Error: $($_.Exception.Message)" -ForegroundColor Red
    exit 1
}
