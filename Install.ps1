<#
.SYNOPSIS
    Installs CcdParkWidget into "C:\Program Files\CcdParkWidget" and starts it.

.DESCRIPTION
    Copies CcdParkWidget.exe from this folder into the install folder, asking for administrator
    rights when needed. Run it again to update: a running widget is closed, replaced and restarted.
    Your settings and labels (%APPDATA%\CcdParkWidget) are kept.

.PARAMETER Destination
    Install folder. Default: C:\Program Files\CcdParkWidget

.PARAMETER NoStart
    Do not start the widget after installing.

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File .\Install.ps1
#>
[CmdletBinding()]
param(
    [string]$Destination = (Join-Path $env:ProgramFiles 'CcdParkWidget'),
    [switch]$NoStart,
    [switch]$Elevated   # internal: set when the script relaunches itself as administrator
)

$ErrorActionPreference = 'Stop'
$AppName = 'CcdParkWidget'
$Files   = @('CcdParkWidget.exe')
$Exe     = Join-Path $Destination 'CcdParkWidget.exe'

function Test-Admin {
    $id = [Security.Principal.WindowsIdentity]::GetCurrent()
    (New-Object Security.Principal.WindowsPrincipal $id).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

function Test-CanWrite([string]$Dir) {
    try {
        New-Item -ItemType Directory -Force -Path $Dir -ErrorAction Stop | Out-Null
        $probe = Join-Path $Dir ".install-test-$PID"
        [IO.File]::WriteAllText($probe, '')
        Remove-Item -LiteralPath $probe -Force
        return $true
    } catch {
        return $false
    }
}

function Install-Files {
    $running = @(Get-Process -Name $AppName -ErrorAction SilentlyContinue)
    if ($running.Count -gt 0) {
        Write-Host 'Closing the running widget...'
        $running | Stop-Process -Force
        $running | Wait-Process -Timeout 10 -ErrorAction SilentlyContinue
    }
    foreach ($f in $Files) {
        $target = Join-Path $Destination $f
        Copy-Item -LiteralPath (Join-Path $PSScriptRoot $f) -Destination $target -Force
        Unblock-File -LiteralPath $target   # downloaded as a ZIP: no SmartScreen prompt on first start
    }
    Write-Host "Installed to $Destination"
}

try {
    foreach ($f in $Files) {
        if (-not (Test-Path -LiteralPath (Join-Path $PSScriptRoot $f))) { throw "$f not found next to Install.ps1." }
    }

    if (Test-CanWrite $Destination) {
        Install-Files
    } elseif (-not $Elevated -and -not (Test-Admin)) {
        Write-Host "Administrator rights are needed to write to $Destination ..."
        $argList = '-NoProfile -ExecutionPolicy Bypass -File "{0}" -Destination "{1}" -Elevated' -f $PSCommandPath, $Destination
        $child = Start-Process -FilePath powershell.exe -Verb RunAs -ArgumentList $argList -Wait -PassThru
        if ($child.ExitCode -ne 0) { throw "Installation as administrator failed (exit code $($child.ExitCode))." }
    } else {
        throw "Cannot write to $Destination."
    }

    # The elevated copy only installs the files: starting the widget is left to the normal (non-admin) script.
    if ($Elevated) { exit 0 }

    # "Start with Windows" already enabled from another folder: point it to the installed copy.
    $run = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'
    if ($null -ne (Get-ItemProperty -Path $run -Name $AppName -ErrorAction SilentlyContinue)) {
        Set-ItemProperty -Path $run -Name $AppName -Value "`"$Exe`""
        Write-Host 'Start with Windows now points to the installed copy.'
    }

    if ($NoStart) {
        Write-Host "Start it from $Exe"
    } elseif (Test-Admin) {
        Write-Host "Start it from $Exe as your normal user (it does not need administrator rights)."
    } else {
        Start-Process -FilePath $Exe
        Write-Host 'Widget started. Right-click it for options, including "Start with Windows".'
    }
} catch {
    Write-Host "Error: $($_.Exception.Message)" -ForegroundColor Red
    if ($Elevated) { Read-Host 'Press Enter to close' | Out-Null }   # keep the admin window open to read the error
    exit 1
}
