# install_privacyhelper.ps1 (v2.4)
param([switch]$Silent)
$ErrorActionPreference = "Stop"

trap {
    Write-Host "[ERROR] $_" -ForegroundColor Red
    if (-not $Silent) { Read-Host "Press Enter to exit" }
    exit 1
}

function Copy-IfDifferent {
    param([string]$Source, [string]$Destination)
    $srcFull = [System.IO.Path]::GetFullPath($Source).TrimEnd('\')
    $dstFull = [System.IO.Path]::GetFullPath($Destination).TrimEnd('\')
    if ($srcFull -ieq $dstFull) {
        Write-Host "Skip self-copy: $dstFull" -ForegroundColor DarkGray
        return
    }
    Copy-Item $Source $Destination -Force
}

$principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    $silentArg = if ($Silent) { "-Silent" } else { "" }
    Start-Process powershell.exe -Verb RunAs -ArgumentList "-NoProfile -ExecutionPolicy Bypass -File `"$PSCommandPath`" $silentArg"
    exit 0
}

$scriptDir  = Split-Path -Parent $MyInvocation.MyCommand.Definition
$installDir = Join-Path $env:ProgramFiles "PrivacyHelper"
$srcExe     = Join-Path $scriptDir "PrivacyHelper.exe"
$srcPanel   = Join-Path $scriptDir "PrivacyHelperPanel.exe"
$srcCfg     = Join-Path $scriptDir "PrivacyHelper.cfg"

if (-not (Test-Path $srcExe)) { throw "PrivacyHelper.exe not found in: $scriptDir" }

if (Get-Process -Name "PrivacyHelper" -ErrorAction SilentlyContinue) {
    throw "PrivacyHelper is running. Press Ctrl+Alt+F12 to exit it, then run this script again."
}

$sameDir = ([System.IO.Path]::GetFullPath($scriptDir).TrimEnd('\') -ieq [System.IO.Path]::GetFullPath($installDir).TrimEnd('\'))
$dstExe   = Join-Path $installDir "PrivacyHelper.exe"
$dstPanel = Join-Path $installDir "PrivacyHelperPanel.exe"
$dstCfg   = Join-Path $installDir "PrivacyHelper.cfg"

$needSignPanel = $false
if (Test-Path $srcPanel) {
    if (-not $sameDir -or -not (Test-Path $dstPanel)) {
        $needSignPanel = $true
    } else {
        $curPanelSig = Get-AuthenticodeSignature $dstPanel
        if ($curPanelSig.Status -ne "Valid") { $needSignPanel = $true }
    }
}
$runningInstalledPanels = Get-Process -Name "PrivacyHelperPanel" -ErrorAction SilentlyContinue |
    Where-Object { $_.Path -and ($_.Path -like "$installDir*") }
if ($needSignPanel -and $runningInstalledPanels) {
    $runningInstalledPanels | Stop-Process -Force -ErrorAction SilentlyContinue
    Start-Sleep -Milliseconds 500
}

$certSubject = "CN=PrivacyHelper Local"
$cert = Get-ChildItem "Cert:\LocalMachine\My" |
    Where-Object { $_.Subject -eq $certSubject -and $_.NotAfter -gt (Get-Date).AddDays(7) } |
    Select-Object -First 1
if (-not $cert) {
    $cert = New-SelfSignedCertificate -Type CodeSigningCert -Subject $certSubject `
        -CertStoreLocation "Cert:\LocalMachine\My" -KeyExportPolicy NonExportable `
        -NotAfter (Get-Date).AddYears(10)
}
if (-not (Test-Path "Cert:\LocalMachine\Root\$($cert.Thumbprint)")) {
    $cerPath = Join-Path $env:TEMP "PrivacyHelper_Local.cer"
    Export-Certificate -Cert $cert -FilePath $cerPath | Out-Null
    Import-Certificate -FilePath $cerPath -CertStoreLocation "Cert:\LocalMachine\Root" | Out-Null
    Remove-Item $cerPath -Force -ErrorAction SilentlyContinue
}

New-Item -ItemType Directory -Force -Path $installDir | Out-Null
Copy-IfDifferent $srcExe $dstExe
Copy-IfDifferent $PSCommandPath (Join-Path $installDir "install_privacyhelper.ps1")
if ((Test-Path $srcCfg) -and -not (Test-Path $dstCfg)) {
    Copy-IfDifferent $srcCfg $dstCfg
}

$sig = Set-AuthenticodeSignature -FilePath $dstExe -Certificate $cert
if ($sig.Status -ne "Valid") { throw "Signature status: $($sig.Status) - $($sig.StatusMessage)" }

$shortcutTarget = $dstExe
if (Test-Path $srcPanel) {
    Copy-IfDifferent $srcPanel $dstPanel
    if ($needSignPanel) {
        $sigPanel = Set-AuthenticodeSignature -FilePath $dstPanel -Certificate $cert
        if ($sigPanel.Status -ne "Valid") { throw "Panel signature status: $($sigPanel.Status)" }
    }
    $shortcutTarget = $dstPanel
}

$lnkPath = Join-Path ([Environment]::GetFolderPath("Desktop")) "PrivacyHelper.lnk"
$shortcut = (New-Object -ComObject WScript.Shell).CreateShortcut($lnkPath)
$shortcut.TargetPath = $shortcutTarget
$shortcut.WorkingDirectory = $installDir
$shortcut.Description = "Remote Desktop Privacy Screen"
$shortcut.Save()

Write-Host "Installation complete: $installDir" -ForegroundColor Green
if (-not $Silent) { Read-Host "Press Enter to exit" }