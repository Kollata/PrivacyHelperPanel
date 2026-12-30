# install_privacyhelper.ps1 (v2.6)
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

$scriptDir   = Split-Path -Parent $MyInvocation.MyCommand.Definition
$installDir  = Join-Path $env:ProgramFiles "PrivacyHelper"
$srcExe      = Join-Path $scriptDir "PrivacyHelper.exe"
$srcPanel    = Join-Path $scriptDir "PrivacyHelperPanel.exe"
$srcElevator = Join-Path $scriptDir "PrivacyHelperElevator.exe"
$srcCfg      = Join-Path $scriptDir "PrivacyHelper.cfg"

if (-not (Test-Path $srcExe)) { throw "PrivacyHelper.exe not found in: $scriptDir" }

if (Get-Process -Name "PrivacyHelper" -ErrorAction SilentlyContinue) {
    throw "PrivacyHelper is running. Press Ctrl+Alt+F12 to exit it, then run this script again."
}

$sameDir     = ([System.IO.Path]::GetFullPath($scriptDir).TrimEnd('\') -ieq [System.IO.Path]::GetFullPath($installDir).TrimEnd('\'))
$dstExe      = Join-Path $installDir "PrivacyHelper.exe"
$dstPanel    = Join-Path $installDir "PrivacyHelperPanel.exe"
$dstElevator = Join-Path $installDir "PrivacyHelperElevator.exe"
$dstCfg      = Join-Path $installDir "PrivacyHelper.cfg"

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

$needSignElevator = $false
if (Test-Path $srcElevator) {
    if (-not $sameDir -or -not (Test-Path $dstElevator)) {
        $needSignElevator = $true
    } else {
        $curElevSig = Get-AuthenticodeSignature $dstElevator
        if ($curElevSig.Status -ne "Valid") { $needSignElevator = $true }
    }
}

$existingSvc = Get-Service -Name "PrivacyHelperElevator" -ErrorAction SilentlyContinue
if ($existingSvc -and $existingSvc.Status -ne "Stopped") {
    if (-not $sameDir -or $needSignElevator) {
        Stop-Service "PrivacyHelperElevator" -Force -ErrorAction SilentlyContinue
        try { $existingSvc.WaitForStatus("Stopped", [TimeSpan]::FromSeconds(5)) } catch {}
        $leftover = Get-Process -Name "PrivacyHelperElevator" -ErrorAction SilentlyContinue
        if ($leftover) {
            $leftover | Stop-Process -Force -ErrorAction SilentlyContinue
            Start-Sleep -Milliseconds 500
        }
    }
}

$certSubject = "CN=PrivacyHelper Local"
$cert = Get-ChildItem "Cert:\LocalMachine\My" |
    Where-Object { $_.Subject -eq $certSubject -and $_.HasPrivateKey -and $_.NotAfter -gt (Get-Date).AddDays(7) } |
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

# Lock C:\ProgramData\PrivacyHelper ACL (SYSTEM + Administrators full, Users read-only)
$pdDir = Join-Path $env:ProgramData "PrivacyHelper"
New-Item -ItemType Directory -Force -Path $pdDir | Out-Null
if ((Get-Item -LiteralPath $pdDir -Force).Attributes -band [IO.FileAttributes]::ReparsePoint) {
    throw "Unsafe reparse point detected at: $pdDir"
}
$acl = Get-Acl -LiteralPath $pdDir
$acl.SetOwner((New-Object System.Security.Principal.SecurityIdentifier("S-1-5-32-544")))
$acl.SetAccessRuleProtection($true, $false)
foreach ($rule in @($acl.Access)) { [void]$acl.RemoveAccessRuleSpecific($rule) }
$inh   = [System.Security.AccessControl.InheritanceFlags]"ContainerInherit, ObjectInherit"
$prop  = [System.Security.AccessControl.PropagationFlags]::None
$allow = [System.Security.AccessControl.AccessControlType]::Allow
foreach ($entry in @(
    @("S-1-5-18",     [System.Security.AccessControl.FileSystemRights]::FullControl),
    @("S-1-5-32-544", [System.Security.AccessControl.FileSystemRights]::FullControl),
    @("S-1-5-32-545", [System.Security.AccessControl.FileSystemRights]::ReadAndExecute)
)) {
    $sid = New-Object System.Security.Principal.SecurityIdentifier($entry[0])
    $acl.AddAccessRule((New-Object System.Security.AccessControl.FileSystemAccessRule($sid, $entry[1], $inh, $prop, $allow)))
}
Set-Acl -LiteralPath $pdDir -AclObject $acl
if (-not (Get-Acl -LiteralPath $pdDir).AreAccessRulesProtected) {
    throw "Failed to protect ACL on $pdDir"
}
Get-ChildItem -LiteralPath $pdDir -Force -ErrorAction SilentlyContinue | ForEach-Object {
    if ($_.Attributes -band [IO.FileAttributes]::ReparsePoint) {
        throw "Unsafe reparse point detected at: $($_.FullName)"
    }
    $fAcl = Get-Acl -LiteralPath $_.FullName
    $fAcl.SetAccessRuleProtection($false, $false)
    foreach ($rule in @($fAcl.Access | Where-Object { -not $_.IsInherited })) { [void]$fAcl.RemoveAccessRuleSpecific($rule) }
    Set-Acl -LiteralPath $_.FullName -AclObject $fAcl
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

if (Test-Path $srcElevator) {
    Copy-IfDifferent $srcElevator $dstElevator
    if ($needSignElevator) {
        $sigElev = Set-AuthenticodeSignature -FilePath $dstElevator -Certificate $cert
        if ($sigElev.Status -ne "Valid") { throw "Elevator signature status: $($sigElev.Status)" }
    }
    $quotedBinPath = "`"$dstElevator`""
    $svc = Get-Service -Name "PrivacyHelperElevator" -ErrorAction SilentlyContinue
    if (-not $svc) {
        New-Service -Name "PrivacyHelperElevator" -BinaryPathName $quotedBinPath `
            -DisplayName "PrivacyHelperElevator" -StartupType Automatic `
            -Description "Relaunches PrivacyHelper.exe with UIAccess when the normal launch path cannot grant it." | Out-Null
        Write-Host "Elevator service installed." -ForegroundColor Green
    } else {
        $scArgs = "config PrivacyHelperElevator binPath= `"\`"$dstElevator\`"`" start= auto obj= LocalSystem"
        $p = Start-Process -FilePath "sc.exe" -ArgumentList $scArgs -Wait -PassThru -NoNewWindow
        if ($p.ExitCode -ne 0) { throw "sc.exe config failed with exit code $($p.ExitCode)" }
    }
    $regImg = (Get-ItemProperty "HKLM:\SYSTEM\CurrentControlSet\Services\PrivacyHelperElevator").ImagePath
    if ($regImg -notmatch '^".*"$') {
        throw "Service ImagePath is not properly quoted: $regImg"
    }
    Start-Service PrivacyHelperElevator -ErrorAction SilentlyContinue
    $svcStatus = (Get-Service PrivacyHelperElevator).Status
    Write-Host "Elevator service status: $svcStatus" -ForegroundColor Green
}

$commonDesktop = [Environment]::GetFolderPath("CommonDesktopDirectory")
$lnkPath = Join-Path $commonDesktop "PrivacyHelper.lnk"
$shortcut = (New-Object -ComObject WScript.Shell).CreateShortcut($lnkPath)
$shortcut.TargetPath = $shortcutTarget
$shortcut.WorkingDirectory = $installDir
$shortcut.Description = "Remote Desktop Privacy Screen"
$shortcut.Save()

$userDesktopLnk = Join-Path ([Environment]::GetFolderPath("Desktop")) "PrivacyHelper.lnk"
if (($userDesktopLnk -ine $lnkPath) -and (Test-Path $userDesktopLnk)) {
    Remove-Item $userDesktopLnk -Force -ErrorAction SilentlyContinue
}

Write-Host "Installation complete: $installDir" -ForegroundColor Green
if (-not $Silent) { Read-Host "Press Enter to exit" }