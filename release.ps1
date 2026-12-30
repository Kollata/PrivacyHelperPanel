# release.ps1 - build C++ core + elevator + Tauri panel, package, commit, tag and push.
# Run from the repository root in "Developer PowerShell" (x64):
#   powershell -ExecutionPolicy Bypass -File .\release.ps1 -Version v0.4.3
param([Parameter(Mandatory = $true)][ValidatePattern('^v\d+\.\d+\.\d+$')][string]$Version)

$ErrorActionPreference = "Stop"
Set-Location $PSScriptRoot

function Run([string]$exe, [string[]]$arguments) {
    & $exe @arguments
    if ($LASTEXITCODE -ne 0) { throw "$exe $($arguments -join ' ') failed (exit code $LASTEXITCODE)" }
}

# 1. Pre-flight checks
$files = @(
    "PrivacyHelper_en.cpp", "PrivacyHelperElevator.cpp", "PrivacyHelper.cfg",
    "install_privacyhelper.ps1", "Install_PrivacyHelper.bat",
    "README.md", "README-ZH.md", "LICENSE", "release.ps1",
    "docs/release-notes/$Version-en.md", "docs/release-notes/$Version-zh.md"
)
foreach ($f in $files) { if (-not (Test-Path $f)) { throw "Missing file: $f" } }
if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) { throw "cl.exe not found. Use Developer PowerShell (x64)." }
if ($env:VSCMD_ARG_TGT_ARCH -and $env:VSCMD_ARG_TGT_ARCH -ne "x64") { throw "This is not an x64 build environment." }
if (-not (Get-Command npm.cmd -ErrorAction SilentlyContinue)) { throw "npm.cmd not found." }
if ((git branch --show-current) -ne "main") { throw "Not on branch main." }
if (git tag -l $Version) { throw "Tag $Version already exists." }
if (Select-String -Path "PrivacyHelper.cfg" -Pattern 'C:\\Users\\(?!YourName)' -Quiet) {
    throw "PrivacyHelper.cfg contains a personal user path. Replace it before publishing."
}
$verNum = $Version.TrimStart('v')
if ((Get-Content "panel\src-tauri\tauri.conf.json" -Raw | ConvertFrom-Json).version -ne $verNum) { throw "tauri.conf.json version mismatch" }
if ((Get-Content "panel\package.json" -Raw | ConvertFrom-Json).version -ne $verNum) { throw "package.json version mismatch" }
if (-not (Select-String -Path "panel\src-tauri\Cargo.toml" -Pattern "^version = `"$verNum`"" -Quiet)) { throw "Cargo.toml version mismatch" }
if (-not (Select-String -Path "panel\src\App.vue" -Pattern "v$verNum" -Quiet)) { throw "App.vue version mismatch" }

# 2. Build C++ core + Elevator service + Tauri panel
$dist = Join-Path $PSScriptRoot "dist"
$pkg  = Join-Path $dist "package"
if (Test-Path $dist) { Remove-Item $dist -Recurse -Force }
New-Item -ItemType Directory -Force -Path $pkg | Out-Null

Run "cl.exe" @(
    "/utf-8", "/EHsc", "/O2", "/std:c++17", "/DUNICODE", "/D_UNICODE", "PrivacyHelper_en.cpp",
    "/Fo$dist\", "/Fe$pkg\PrivacyHelper.exe",
    "/link", "/SUBSYSTEM:WINDOWS", "/MANIFEST:EMBED", "/MANIFESTUAC:level='asInvoker' uiAccess='true'"
)

Run "cl.exe" @(
    "/utf-8", "/EHsc", "/O2", "/std:c++17", "/DUNICODE", "/D_UNICODE", "PrivacyHelperElevator.cpp",
    "/Fo$dist\", "/Fe$pkg\PrivacyHelperElevator.exe",
    "/link", "advapi32.lib", "userenv.lib", "wtsapi32.lib"
)

Push-Location (Join-Path $PSScriptRoot "panel")
try {
    Run "npx.cmd" @("vue-tsc", "--noEmit")
    Run "npm.cmd" @("run", "tauri", "build", "--", "--no-bundle")
} finally {
    Pop-Location
}

$panelExe = Join-Path $PSScriptRoot "panel\src-tauri\target\release\privacyhelper-panel.exe"
if (-not (Test-Path $panelExe)) { throw "Panel binary not found: $panelExe" }
Copy-Item $panelExe (Join-Path $pkg "PrivacyHelperPanel.exe") -Force
Copy-Item "PrivacyHelper.cfg", "install_privacyhelper.ps1", "Install_PrivacyHelper.bat", "LICENSE" $pkg

$zip = Join-Path $dist "PrivacyHelperPanel-$Version-Windows-x64.zip"
Compress-Archive -Path "$pkg\*" -DestinationPath $zip -Force

# 3. Stage & commit
Run "git" @("add", "-A")
git status --short
if ((Read-Host "Commit, tag $Version and push? (y/N)") -ne "y") {
    git reset -q
    Write-Host "Cancelled. Build output kept at: $zip"
    exit 0
}
git diff --cached --quiet
if ($LASTEXITCODE -ne 0) { Run "git" @("commit", "-m", "Release $Version") }
Run "git" @("tag", "-a", $Version, "-m", "PrivacyHelper Panel $Version")
Run "git" @("push", "origin", "main")
Run "git" @("push", "origin", $Version)

Write-Host "`nPushed $Version! Upload this zip to GitHub Releases:" -ForegroundColor Green
Write-Host $zip