# Runs idf.py inside the ESP-IDF v6.1 environment (installed by EIM).
# Usage:  pwsh -NoProfile -File tools/idf.ps1 <idf.py arguments>
# Example: pwsh -NoProfile -File tools/idf.ps1 build
#          pwsh -NoProfile -File tools/idf.ps1 -p COM10 flash monitor
# Override the activation script with the IDF_ACTIVATE environment variable.

$activate = if ($env:IDF_ACTIVATE) { $env:IDF_ACTIVATE } else { 'C:\Espressif\tools\Microsoft.v6.1.PowerShell_profile.ps1' }
if (-not (Test-Path $activate)) {
    Write-Error "ESP-IDF activation script not found: $activate (run 'eim list' to find it)"
    exit 2
}

. $activate *> $null
Set-Location (Split-Path -Parent $PSScriptRoot)
idf.py @args
exit $LASTEXITCODE
