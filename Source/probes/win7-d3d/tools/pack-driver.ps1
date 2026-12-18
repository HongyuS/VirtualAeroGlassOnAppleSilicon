param(
  [Parameter(Mandatory=$true)][string]$Minor,   # e.g. 58074
  [ValidateSet('x64','x86')][string]$Arch = 'x64',
  [string]$Date = (Get-Date).ToUniversalTime().ToString('MM/dd/yyyy'),
  [string]$Repo = '',
  [string]$SrcDir = '',
  [string]$OutPkgDir = '',
  [string]$KmdPath = '',
  [string]$Umd64Path = '',
  [string]$Umd86Path = '',
  [string]$VgpusrvPath = '',
  [string]$ViogpuapPath = '',
  [string]$Pfx = '',
  [string]$PfxPassword = $env:VAG_PFX_PASSWORD
)
$ErrorActionPreference = 'Stop'
$ver = "8.17.1.$Minor"
if (-not $Repo) {
  if ($env:VAG_REPO) {
    $Repo = $env:VAG_REPO
  } else {
    $Repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path
  }
}
$SigningHelperPath = Join-Path $PSScriptRoot '..\..\..\scripts\Win7DriverSigning.ps1'
if (-not (Test-Path -LiteralPath $SigningHelperPath)) {
  $SigningHelperPath = Join-Path $Repo 'Source\scripts\Win7DriverSigning.ps1'
}
if (-not (Test-Path -LiteralPath $SigningHelperPath)) {
  throw "Signing helper not found: $SigningHelperPath"
}
. $SigningHelperPath

# Validate explicit -Pfx BEFORE creating output directories, copying binaries, or running Inf2Cat.
$explicitPfxInfo = $null
if ($Pfx) {
  $explicitPfxInfo = Assert-Win7DriverPfxFile -PfxPath $Pfx -PfxPassword $PfxPassword
}
if (-not $SrcDir) { $SrcDir = Join-Path $Repo 'Source\Build\Win7-Drivers\viogpu3d' }
if (-not $OutPkgDir) {
  $pkgSuffix = if ($Arch -eq 'x86') { '-x86' } else { '' }
  $OutPkgDir = Join-Path $Repo ("Source\Build\Win7-Drivers\pkg" + $Minor + $pkgSuffix)
}
if (-not $KmdPath) {
  if ($Arch -eq 'x86') {
    $KmdPath = Join-Path $Repo 'Source\Build\GPU-src\viogpu-wddm\viogpu3d\objfre_win10_x86\i386\viogpu3d.sys'
  } else {
    $KmdPath = Join-Path $Repo 'Source\Build\GPU-src\viogpu-wddm\viogpu3d\objfre_win10_amd64\amd64\viogpu3d.sys'
  }
}
if (-not $Umd64Path) {
  if ($env:VAG_UMD64_PATH) {
    $Umd64Path = $env:VAG_UMD64_PATH
  } else {
    $umd64Candidates = @(
      (Join-Path $Repo 'Source\Build\CI-Win7-Work\build\mesa-win7-x64\src\virtio\neptune\triton\neptune_umd.dll'),
      (Join-Path $Repo 'Source\Build\GPU-src\mesa\build-win7-x64\src\virtio\neptune\triton\neptune_umd.dll'),
      (Join-Path $SrcDir 'neptune_umd.dll')
    )
    $Umd64Path = $umd64Candidates | Where-Object { Test-Path $_ } | Select-Object -First 1
  }
}
if (-not $Umd86Path) {
  if ($env:VAG_UMD86_PATH) {
    $Umd86Path = $env:VAG_UMD86_PATH
  } else {
    $umd86Candidates = @(
      (Join-Path $Repo 'Source\Build\CI-Win7-Work\build\mesa-win7-x86\src\virtio\neptune\triton\neptune_umd.dll'),
      (Join-Path $Repo 'Source\Build\GPU-src\mesa\build-win7-x86\src\virtio\neptune\triton\neptune_umd.dll'),
      (Join-Path $SrcDir 'neptune_umd_x86.dll')
    )
    $Umd86Path = $umd86Candidates | Where-Object { Test-Path $_ } | Select-Object -First 1
  }
}

New-Item -ItemType Directory -Force -Path $OutPkgDir | Out-Null
$infName = if ($Arch -eq 'x86') { 'viogpu3d_x86.inf' } else { 'viogpu3d.inf' }
$infSrc = Join-Path $Repo ("Source\vendor\win7-drivers\" + $infName)
if (-not (Test-Path $infSrc)) {
  $infSrc = Join-Path $SrcDir $infName
}
Copy-Item -Force $infSrc (Join-Path $OutPkgDir 'viogpu3d.inf')
Copy-Item -Force $KmdPath (Join-Path $OutPkgDir 'viogpu3d.sys')

if ($Umd64Path -and (Test-Path $Umd64Path)) {
  New-Item -ItemType Directory -Force -Path $SrcDir | Out-Null
  $dst64 = [System.IO.Path]::GetFullPath((Join-Path $SrcDir 'neptune_umd.dll'))
  $src64 = [System.IO.Path]::GetFullPath((Resolve-Path $Umd64Path).Path)
  if ($src64 -ne $dst64) {
    Copy-Item -Force $src64 $dst64
  }
}
if ($Umd86Path -and (Test-Path $Umd86Path)) {
  New-Item -ItemType Directory -Force -Path $SrcDir | Out-Null
  $dst86 = [System.IO.Path]::GetFullPath((Join-Path $SrcDir 'neptune_umd_x86.dll'))
  $src86 = [System.IO.Path]::GetFullPath((Resolve-Path $Umd86Path).Path)
  if ($src86 -ne $dst86) {
    Copy-Item -Force $src86 $dst86
  }
}
if ($Arch -eq 'x86') {
  if (-not $VgpusrvPath) { $VgpusrvPath = Join-Path $Repo 'Source\Build\GPU-src\viogpu-wddm\viogpusc\objfre_win10_x86\i386\vgpusrv.exe' }
  if (-not $ViogpuapPath) { $ViogpuapPath = Join-Path $Repo 'Source\Build\GPU-src\viogpu-wddm\viogpuap\objfre_win10_x86\i386\viogpuap.exe' }
  $umd86Src = if ($Umd86Path -and (Test-Path $Umd86Path)) { $Umd86Path } else { Join-Path $SrcDir 'neptune_umd_x86.dll' }
  Copy-Item -Force $umd86Src (Join-Path $OutPkgDir 'neptune_umd.dll')
  Copy-Item -Force $VgpusrvPath (Join-Path $OutPkgDir 'vgpusrv.exe')
  Copy-Item -Force $ViogpuapPath (Join-Path $OutPkgDir 'viogpuap.exe')
  $hashFiles = @('viogpu3d.sys','neptune_umd.dll','vgpusrv.exe','viogpuap.exe')
  $infOs = '7_X86'
} else {
  foreach ($f in @('neptune_umd.dll','neptune_umd_x86.dll','vgpusrv.exe','viogpuap.exe')) {
    Copy-Item -Force (Join-Path $SrcDir $f) (Join-Path $OutPkgDir $f)
  }
  $hashFiles = @('viogpu3d.sys','neptune_umd.dll','neptune_umd_x86.dll')
  $infOs = '7_X64'
}
foreach ($f in $hashFiles) {
  $p = Join-Path $OutPkgDir $f
  $h = (Get-FileHash -Algorithm SHA256 $p).Hash.Substring(0,12)
  $fi = Get-Item $p
  Write-Output ("  {0,-20} {1,9} bytes  sha256={2}  mtime={3}" -f $f, $fi.Length, $h, $fi.LastWriteTime.ToString('s'))
}
$inf = Join-Path $OutPkgDir 'viogpu3d.inf'
(Get-Content -LiteralPath $inf) | ForEach-Object { if ($_ -match '^DriverVer=') { 'DriverVer=' + $Date + ',' + $ver } else { $_ } } | Set-Content -LiteralPath $inf -Encoding ascii

$kitsBinRoot = 'C:\Program Files (x86)\Windows Kits\10\bin'
$kits = Get-ChildItem -Path $kitsBinRoot -Directory -ErrorAction SilentlyContinue |
  Where-Object {
    $_.Name -match '^10\.0\.' -and
    (Test-Path (Join-Path $_.FullName 'x86\Inf2Cat.exe')) -and
    (Test-Path (Join-Path $_.FullName 'x64\signtool.exe'))
  } |
  Sort-Object { [version]$_.Name } -Descending |
  Select-Object -First 1 -ExpandProperty FullName
if (-not $kits) {
  throw "Windows Kits 10 bin directory with x86\Inf2Cat.exe and x64\signtool.exe not found under $kitsBinRoot"
}

& (Join-Path $kits 'x86\Inf2Cat.exe') ('/os:' + $infOs) ('/driver:' + $OutPkgDir) | Select-Object -Last 2
if ($LASTEXITCODE -ne 0) { throw 'Inf2Cat failed' }

$cat = Join-Path $OutPkgDir 'viogpu3d.cat'
$signtool = Join-Path $kits 'x64\signtool.exe'
$signed = $false
$chainCertBase64 = @()

function Invoke-PackSignTool {
  param([string[]]$SignArgs)
  $out = & $signtool @SignArgs 2>&1 | Out-String
  if ($LASTEXITCODE -ne 0) {
    throw ("signtool failed with exit code {0}:`n{1}" -f $LASTEXITCODE, $out.Trim())
  }
}

try {
  if ($Pfx) {
    # Explicit PFX path was pre-validated before Inf2Cat and must always fail closed.
    $signArgs = @('sign', '/f', $Pfx)
    if ($PfxPassword) { $signArgs += @('/p', $PfxPassword) }
    $signArgs += @('/fd', 'sha1', $cat)
    Invoke-PackSignTool -SignArgs $signArgs
    $chainCertBase64 = $explicitPfxInfo.ChainCertBase64
    $signed = $true
    Write-Output ('signed with PFX ' + $Pfx + ' (' + $explicitPfxInfo.Thumbprint + ')')
  }

  if (-not $signed) {
    $storePool = Get-Win7StoreChainPool
    $wdkCandidates = @(Get-ChildItem Cert:\CurrentUser\My -ErrorAction SilentlyContinue |
      Where-Object { $_.Subject -match 'WDKTestCert' })
    foreach ($wdk in $wdkCandidates) {
      $check = Test-Win7DriverSigningCertificate -Certificate $wdk -AdditionalCertificates $storePool -RequirePrivateKey
      if ($check.Valid) {
        foreach ($w in $check.Warnings) { Write-Warning $w }
        Invoke-PackSignTool -SignArgs @('sign', '/sha1', $wdk.Thumbprint, '/fd', 'sha1', $cat)
        $chainCertBase64 = $check.ChainCertBase64
        $signed = $true
        Write-Output ('signed with WDK test cert ' + $wdk.Thumbprint)
        break
      }
      Write-Warning ("Skipping invalid/expired WDK test cert {0} ({1}): {2}" -f $wdk.Subject, $wdk.Thumbprint, ($check.Errors -join '; '))
    }
  }

  $repoCert = Join-Path $Repo 'Source\Build\GPU-src\viogpu-wddm\build\VirtIOTestCert.pfx'
  if (-not $signed -and (Test-Path -LiteralPath $repoCert)) {
    try {
      $repoInfo = Assert-Win7DriverPfxFile -PfxPath $repoCert -PfxPassword ''
      Invoke-PackSignTool -SignArgs @('sign', '/f', $repoCert, '/fd', 'sha1', $cat)
      $chainCertBase64 = $repoInfo.ChainCertBase64
      $signed = $true
      Write-Output ('signed with ' + $repoInfo.Subject + ' (' + $repoInfo.Thumbprint + ')')
    } catch {
      Write-Warning ("Skipping invalid repo test cert {0}: {1}" -f $repoCert, $_.Exception.Message)
    }
  }

  if (-not $signed) {
    $storePool = Get-Win7StoreChainPool
    $cert = $null
    $selfCandidates = @(Get-ChildItem Cert:\CurrentUser\My -ErrorAction SilentlyContinue |
      Where-Object { $_.Subject -eq 'CN=Virtual Aero Glass Test Signing' -or $_.Subject -eq 'CN=VAG Test Signing' })
    foreach ($cand in $selfCandidates) {
      $check = Test-Win7DriverSigningCertificate -Certificate $cand -AdditionalCertificates $storePool -RequirePrivateKey
      if ($check.Valid) {
        foreach ($w in $check.Warnings) { Write-Warning $w }
        $cert = $cand
        $chainCertBase64 = $check.ChainCertBase64
        break
      }
      Write-Warning ("Skipping invalid/expired self-signed cert {0} ({1}): {2}" -f $cand.Subject, $cand.Thumbprint, ($check.Errors -join '; '))
    }
    if (-not $cert) {
      $cert = New-Win7TestSigningCertificate -Subject 'CN=Virtual Aero Glass Test Signing'
      $chainCertBase64 = @()
    }
    Invoke-PackSignTool -SignArgs @('sign', '/sha1', $cert.Thumbprint, '/fd', 'sha1', $cat)
    $signed = $true
    Write-Output ('signed with ' + $cert.Subject + ' (' + $cert.Thumbprint + ')')
  }

  if (-not $signed) { throw 'Failed to sign viogpu3d.cat' }

  if ($chainCertBase64 -and $chainCertBase64.Count -gt 0) {
    # signtool omits untrusted self-signed Root CAs (SIGNER_CERT_POLICY_CHAIN_NO_ROOT);
    # append missing chain CA certs directly into the CMS SignedData certificate bag.
    $addedCount = Add-Win7CatalogChainCertificates -CatPath $cat -ChainCertBase64 $chainCertBase64
    if ($addedCount -gt 0) {
      Write-Output ('embedded ' + $addedCount + ' CA certificate(s) into ' + $cat)
    }
  }

  $verified = Assert-Win7CatalogSignature -CatPath $cat
  Write-Output ("packed " + $OutPkgDir + " signed=" + $signed + " cert_mode=" + $verified.Mode + " sha1=" + $verified.Thumbprint)
} catch {
  if (Test-Path -LiteralPath $cat) {
    Remove-Item -LiteralPath $cat -Force -ErrorAction SilentlyContinue
  }
  throw
}
