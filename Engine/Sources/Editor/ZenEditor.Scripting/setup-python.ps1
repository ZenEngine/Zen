<#
.SYNOPSIS
  Download an embeddable CPython (x64) into ZenEditor.Scripting\Python\ and install pip + numpy.
  Same approach as UE/Maya: bundle a real CPython. Run once (or when updating the version).

  NOTE: ASCII-only on purpose. Windows PowerShell 5.1 reads BOM-less .ps1 as the system
  code page (not UTF-8), so non-ASCII text would corrupt parsing.

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File setup-python.ps1
  powershell -ExecutionPolicy Bypass -File setup-python.ps1 -Version 3.11.9 -Packages numpy,scipy
#>
param(
    [string]   $Version  = "3.11.9",
    [string[]] $Packages = @("numpy"),
    # Optional HTTP(S) proxy, e.g. http://proxy.corp:8080 (for proxied networks).
    [string]   $Proxy    = "",
    # Optional path to an already-downloaded python-X.Y.Z-embed-amd64.zip (offline mode).
    [string]   $EmbedZip = ""
)

$ErrorActionPreference = "Stop"
# PowerShell 5.1 defaults to TLS1.0/1.1; python.org needs TLS1.2.
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12

# Make pip (inside get-pip.py and the package install) honor the proxy too.
if ($Proxy) {
    $env:HTTP_PROXY  = $Proxy
    $env:HTTPS_PROXY = $Proxy
}

$root = Split-Path -Parent $MyInvocation.MyCommand.Path
$dest = Join-Path $root "Python"

function Get-File($url, $out) {
    Write-Host "Downloading: $url"
    if ($Proxy) {
        Invoke-WebRequest -Uri $url -OutFile $out -UseBasicParsing -Proxy $Proxy -ProxyUseDefaultCredentials
    } else {
        Invoke-WebRequest -Uri $url -OutFile $out -UseBasicParsing
    }
}

Write-Host "Setting up CPython $Version (embeddable, amd64) in $dest ..."

if (Test-Path $dest) {
    Write-Host "Removing existing $dest"
    Remove-Item -Recurse -Force $dest
}
New-Item -ItemType Directory -Path $dest | Out-Null

if ($EmbedZip) {
    if (-not (Test-Path $EmbedZip)) { throw "EmbedZip not found: $EmbedZip" }
    Write-Host "Using local zip: $EmbedZip"
    $tmp = $EmbedZip
    $removeTmp = $false
} else {
    $tmp = Join-Path $env:TEMP "zen-python-$Version.zip"
    $url = "https://www.python.org/ftp/python/$Version/python-$Version-embed-amd64.zip"
    Get-File $url $tmp
    $removeTmp = $true
}

Write-Host "Extracting ..."
Expand-Archive -Path $tmp -DestinationPath $dest -Force
if ($removeTmp) { Remove-Item $tmp }

# The embeddable build disables site; rewrite ._pth to enable site / site-packages.
# -Filter "*._pth" can miss due to extension quirks, so use Where-Object.
$pth = Get-ChildItem -Path $dest | Where-Object { $_.Name -like "*._pth" } | Select-Object -First 1
$zip = Get-ChildItem -Path $dest -Filter "python3*.zip" | Select-Object -First 1
if ($pth) {
    $pthPath = $pth.FullName
} else {
    $tag = ($Version.Split('.')[0..1] -join '')   # 3.11.9 -> 311
    $pthPath = Join-Path $dest "python$tag._pth"
}
$content = @()
if ($zip) { $content += $zip.Name }
$content += "."
$content += "Lib\site-packages"
$content += "import site"
Set-Content -Path $pthPath -Value $content -Encoding ascii
Write-Host "Wrote ._pth: $pthPath"

$python = Join-Path $dest "python.exe"

# Bootstrap pip via get-pip.py.
$getpip = Join-Path $env:TEMP "get-pip.py"
Write-Host "Installing pip ..."
Get-File "https://bootstrap.pypa.io/get-pip.py" $getpip
& $python $getpip --no-warn-script-location
Remove-Item $getpip

if ($Packages.Count -gt 0) {
    Write-Host "Installing packages: $($Packages -join ', ')"
    if ($Proxy) {
        & $python -m pip install --no-warn-script-location --proxy $Proxy @Packages
    } else {
        & $python -m pip install --no-warn-script-location @Packages
    }
}

Write-Host ""
Write-Host "Done. $dest now has CPython $Version + [$($Packages -join ', ')]."
Write-Host "It will be copied next to the editor exe on the next ZenEditor.App build."
