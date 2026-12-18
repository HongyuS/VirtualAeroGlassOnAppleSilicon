param(
  [int]$Minor = 58200,
  [string]$Date = (Get-Date).ToUniversalTime().ToString('MM/dd/yyyy'),
  [string]$WorkDir = '',
  [string]$OutDir = '',
  [string]$PfxPath = '',
  [string]$PfxPassword = $env:VAG_PFX_PASSWORD,
  [string]$CertThumbprint = '',
  [string]$Wdk22621KmX86 = $env:WDK22621_KM_X86,
  [switch]$SkipFetch,
  [switch]$BuildProbe
)

$ErrorActionPreference = 'Stop'

$SourceDir = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$RepoRoot = (Resolve-Path (Join-Path $SourceDir '..')).Path
$SigningHelperPath = Join-Path $PSScriptRoot 'Win7DriverSigning.ps1'
if (-not (Test-Path -LiteralPath $SigningHelperPath)) {
  throw "Signing helper not found: $SigningHelperPath"
}
. $SigningHelperPath
$PeValidatorScript = Join-Path $PSScriptRoot 'win7_pe_validation.py'
if (-not (Test-Path -LiteralPath $PeValidatorScript)) {
  throw "Win7 PE validator not found: $PeValidatorScript"
}
if (-not $WorkDir) { $WorkDir = Join-Path $SourceDir 'Build\CI-Win7-Work' }
if (-not $OutDir) { $OutDir = Join-Path $SourceDir 'Build\Win7-Drivers' }

$ManifestPath = Join-Path $SourceDir 'vendor\upstream-sources.json'
if (-not (Test-Path $ManifestPath)) {
  throw "Manifest not found: $ManifestPath"
}
$Manifest = Get-Content -LiteralPath $ManifestPath -Raw | ConvertFrom-Json

function Invoke-Checked {
  param(
    [Parameter(Mandatory=$true)][string]$Exe,
    [string[]]$CmdArgs = @(),
    [string]$WorkingDirectory = ''
  )
  $displayArgs = @()
  for ($i = 0; $i -lt $CmdArgs.Count; $i++) {
    if ($i -gt 0 -and $CmdArgs[$i - 1] -eq '/p') {
      $displayArgs += '***'
    } else {
      $displayArgs += $CmdArgs[$i]
    }
  }
  Write-Host ("+ {0} {1}" -f $Exe, ($displayArgs -join ' '))
  if ($WorkingDirectory) { Push-Location $WorkingDirectory }
  try {
    & $Exe @CmdArgs | Out-Host
    if ($LASTEXITCODE -ne 0) {
      throw ("Command failed with exit code {0}: {1}" -f $LASTEXITCODE, $Exe)
    }
  } finally {
    if ($WorkingDirectory) { Pop-Location }
  }
}

function Find-VisualStudio {
  $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
  if (-not (Test-Path $vswhere)) {
    throw "vswhere.exe not found at $vswhere"
  }
  $vsInstall = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
  if (-not $vsInstall) {
    $vsInstall = & $vswhere -latest -products * -property installationPath | Select-Object -First 1
  }
  if (-not $vsInstall) {
    throw 'Visual Studio installation not found.'
  }
  $msbuild = & $vswhere -path $vsInstall -find 'MSBuild\**\Bin\MSBuild.exe' | Select-Object -First 1
  if (-not $msbuild -or -not (Test-Path $msbuild)) {
    throw "MSBuild.exe not found under $vsInstall"
  }
  $vcvars = Join-Path $vsInstall 'VC\Auxiliary\Build\vcvarsall.bat'
  if (-not (Test-Path $vcvars)) {
    throw "vcvarsall.bat not found at $vcvars"
  }
  return @{
    InstallPath = $vsInstall
    MSBuild = $msbuild
    VcVarsAll = $vcvars
  }
}

function Find-Wdk {
  $kitsRoot = Join-Path ${env:ProgramFiles(x86)} 'Windows Kits\10'
  $binRoot = Join-Path $kitsRoot 'bin'
  $incRoot = Join-Path $kitsRoot 'Include'
  $libRoot = Join-Path $kitsRoot 'Lib'

  $binVerDir = Get-ChildItem -Path $binRoot -Directory -ErrorAction SilentlyContinue |
    Where-Object {
      $_.Name -match '^10\.0\.' -and
      (Test-Path (Join-Path $_.FullName 'x86\Inf2Cat.exe')) -and
      (Test-Path (Join-Path $_.FullName 'x64\signtool.exe'))
    } |
    Sort-Object { [version]$_.Name } -Descending |
    Select-Object -First 1
  if (-not $binVerDir) {
    throw "Windows Kits 10 bin with x86\Inf2Cat.exe and x64\signtool.exe not found under $binRoot. Install WDK 10.0.26100+."
  }

  $incVerDir = Get-ChildItem -Path $incRoot -Directory -ErrorAction SilentlyContinue |
    Where-Object {
      $_.Name -match '^10\.0\.' -and
      (Test-Path (Join-Path $_.FullName 'um\d3d10umddi.h')) -and
      (Test-Path (Join-Path $_.FullName 'shared\d3dkmthk.h'))
    } |
    Sort-Object { [version]$_.Name } -Descending |
    Select-Object -First 1
  if (-not $incVerDir) {
    throw "WDK headers (d3d10umddi.h / d3dkmthk.h) not found under $incRoot. Install Windows WDK."
  }

  return @{
    Version = $incVerDir.Name
    BinDir = $binVerDir.FullName
    Inf2Cat = Join-Path $binVerDir.FullName 'x86\Inf2Cat.exe'
    SignTool = Join-Path $binVerDir.FullName 'x64\signtool.exe'
    IncludeUm = Join-Path $incVerDir.FullName 'um'
    IncludeShared = Join-Path $incVerDir.FullName 'shared'
    IncludeKm = Join-Path $incVerDir.FullName 'km'
    LibUmRoot = Join-Path $libRoot ($incVerDir.Name + '\um')
  }
}

function Test-WdkKmX86Dir {
  param([string]$Path)
  if (-not $Path -or -not (Test-Path -LiteralPath $Path)) { return $false }
  foreach ($lib in @('displib.lib', 'BufferOverflowK.lib', 'ntoskrnl.lib')) {
    if (-not (Test-Path -LiteralPath (Join-Path $Path $lib))) { return $false }
  }
  return $true
}

function Resolve-Wdk22621KmX86 {
  param(
    [string]$ExplicitPath,
    [string]$WorkDir,
    [switch]$SkipFetch
  )
  $cachedKmX86 = Join-Path $WorkDir 'wdk-22621\km\x86'
  $candidates = @()
  if ($ExplicitPath) { $candidates += $ExplicitPath }
  $candidates += @(
    (Join-Path ${env:ProgramFiles(x86)} 'Windows Kits\10\Lib\10.0.22621.0\km\x86'),
    'C:\Dev\wdk-22621\kit\Windows Kits\10\Lib\10.0.22621.0\km\x86',
    $cachedKmX86
  )
  foreach ($cand in $candidates) {
    if (Test-WdkKmX86Dir $cand) {
      return (Resolve-Path -LiteralPath $cand).Path
    }
  }

  if ($SkipFetch) {
    throw "WDK 10.0.22621.0 km\x86 libraries (displib.lib, BufferOverflowK.lib, ntoskrnl.lib) not found and -SkipFetch was set. Pass -Wdk22621KmX86 or set WDK22621_KM_X86."
  }

  Write-Host 'WDK 10.0.22621.0 km\x86 libraries not found locally; downloading official WDK 22621 layout for 32-bit KMD linkage...'
  $tmpRoot = Join-Path $WorkDir 'wdk-22621-tmp'
  $layoutDir = Join-Path $tmpRoot 'layout'
  $extractDir = Join-Path $tmpRoot 'extract'
  $setupExe = Join-Path $tmpRoot 'wdksetup-22621.exe'
  if (Test-Path -LiteralPath $tmpRoot) { Remove-Item -Recurse -Force -LiteralPath $tmpRoot }
  New-Item -ItemType Directory -Force -Path $layoutDir, $extractDir, $cachedKmX86 | Out-Null

  try {
    Invoke-WebRequest -Uri 'https://go.microsoft.com/fwlink/?linkid=2330411' -OutFile $setupExe
    $layoutProc = Start-Process -FilePath $setupExe -ArgumentList "/layout `"$layoutDir`" /quiet /norestart" -Wait -PassThru
    if ($layoutProc.ExitCode -ne 0 -and $layoutProc.ExitCode -ne 3010) {
      throw "WDK 22621 /layout failed with exit code $($layoutProc.ExitCode)"
    }

    $installersDir = Join-Path $layoutDir 'Installers'
    $allMsis = Get-ChildItem -Path $installersDir -Filter '*.msi' -ErrorAction SilentlyContinue
    if (-not $allMsis) {
      $allMsis = Get-ChildItem -Path $layoutDir -Filter '*.msi' -Recurse -ErrorAction SilentlyContinue
    }
    if (-not $allMsis) {
      throw "No MSI files found in WDK 22621 layout under $layoutDir"
    }

    # Prioritize x86 header/library MSIs so extraction completes quickly without unpacking unrelated kits.
    $seenMsis = @{}
    $orderedMsis = New-Object System.Collections.Generic.List[object]
    foreach ($pattern in @('(?i)(headers|libraries).*x86', '(?i)driver.*kit.*x86', '(?i)(headers|libraries)', '.*')) {
      foreach ($msi in ($allMsis | Where-Object { $_.Name -match $pattern })) {
        if ($msi -and -not $seenMsis.ContainsKey($msi.FullName)) {
          $seenMsis[$msi.FullName] = $true
          $orderedMsis.Add($msi)
        }
      }
    }

    $foundKmX86 = ''
    foreach ($msi in $orderedMsis) {
      Write-Host ("Extracting WDK 22621 MSI: {0}" -f $msi.Name)
      $msiProc = Start-Process -FilePath 'msiexec.exe' -ArgumentList "/a `"$($msi.FullName)`" /qn TARGETDIR=`"$extractDir`"" -Wait -PassThru
      if ($msiProc.ExitCode -ne 0 -and $msiProc.ExitCode -ne 3010) {
        Write-Host ("  Skipping {0} (msiexec exit {1})" -f $msi.Name, $msiProc.ExitCode)
        continue
      }
      $displib = Get-ChildItem -Path $extractDir -Filter 'displib.lib' -Recurse -ErrorAction SilentlyContinue |
        Where-Object { $_.DirectoryName -match '(?i)[\\/]km[\\/]x86$' } |
        Select-Object -First 1
      if ($displib -and (Test-WdkKmX86Dir $displib.DirectoryName)) {
        $foundKmX86 = $displib.DirectoryName
        break
      }
    }

    if (-not $foundKmX86) {
      throw "Failed to extract WDK 10.0.22621.0 km\x86 libraries (displib.lib / BufferOverflowK.lib / ntoskrnl.lib) from $layoutDir"
    }

    Copy-Item -Force -Recurse -Path (Join-Path $foundKmX86 '*') -Destination $cachedKmX86
    if (-not (Test-WdkKmX86Dir $cachedKmX86)) {
      throw "Copied WDK 22621 km\x86 directory failed verification: $cachedKmX86"
    }
    return (Resolve-Path -LiteralPath $cachedKmX86).Path
  } finally {
    if (Test-Path -LiteralPath $tmpRoot) {
      Remove-Item -Recurse -Force -LiteralPath $tmpRoot -ErrorAction SilentlyContinue
    }
  }
}

function Ensure-PatchedRepo {
  param(
    [string]$Name,
    [object]$Spec,
    [string]$SrcRoot
  )
  $dest = Join-Path $SrcRoot $Name
  if (-not $SkipFetch) {
    if (-not (Test-Path (Join-Path $dest '.git'))) {
      New-Item -ItemType Directory -Force -Path $dest | Out-Null
      Invoke-Checked 'git' @('init') $dest
      Invoke-Checked 'git' @('remote', 'add', 'origin', $Spec.url) $dest
      & git -C $dest fetch --depth=1 --filter=tree:0 origin $Spec.commit | Out-Host
      if ($LASTEXITCODE -ne 0) {
        if ($Spec.branch) {
          Invoke-Checked 'git' @('fetch', '--depth=1', '--filter=tree:0', 'origin', $Spec.branch) $dest
        }
        Invoke-Checked 'git' @('fetch', 'origin', $Spec.commit) $dest
      }
      Invoke-Checked 'git' @('checkout', '--detach', $Spec.commit) $dest
    }
    if ($Spec.patch) {
      $patchPath = Join-Path $RepoRoot ($Spec.patch -replace '/', '\')
      if (-not (Test-Path $patchPath)) {
        throw "Patch not found: $patchPath"
      }
      # Normalize CRLF -> LF into a temporary patch file if the repo was checked
      # out without .gitattributes LF enforcement, and apply with
      # core.autocrlf=input so both LF-enforced subtrees (mesa/neptune-protocol)
      # and mixed CRLF upstream blobs (viogpu-wddm) match cleanly.
      $applyPatchPath = $patchPath
      $tempPatchPath = ''
      $patchBytes = [IO.File]::ReadAllBytes($patchPath)
      if ([Array]::IndexOf($patchBytes, [byte]0x0D) -ge 0) {
        $utf8NoBom = New-Object System.Text.UTF8Encoding($false)
        $tempPatchPath = Join-Path ([IO.Path]::GetTempPath()) ("vag-patch-{0}-{1}.patch" -f $Name, [Guid]::NewGuid().ToString('N'))
        $normalized = $utf8NoBom.GetString($patchBytes).Replace("`r`n", "`n")
        [IO.File]::WriteAllBytes($tempPatchPath, $utf8NoBom.GetBytes($normalized))
        $applyPatchPath = $tempPatchPath
      }
      try {
        & git -C $dest -c core.autocrlf=input apply --reverse --check $applyPatchPath *> $null
        if ($LASTEXITCODE -ne 0) {
          Invoke-Checked 'git' @('-c', 'core.autocrlf=input', 'apply', $applyPatchPath) $dest
        } else {
          Write-Host ("Patch already applied in {0}: {1}" -f $dest, $Spec.patch)
        }
      } finally {
        if ($tempPatchPath -and (Test-Path $tempPatchPath)) {
          Remove-Item -Force $tempPatchPath
        }
      }
    }
  }
  if (-not (Test-Path $dest)) {
    throw "Source directory missing: $dest"
  }
  return $dest
}

function Invoke-VcCmd {
  param(
    [string]$VcVarsAll,
    [string]$VcArch,
    [hashtable]$Wdk,
    [string]$Body,
    [string]$WrapperPath
  )
  $lines = @(
    '@echo off',
    'setlocal enabledelayedexpansion',
    ('call "{0}" {1} >nul' -f $VcVarsAll, $VcArch),
    'if errorlevel 1 exit /b 1',
    ('set "INCLUDE={0};{1};{2};%INCLUDE%"' -f $Wdk.IncludeUm, $Wdk.IncludeShared, $Wdk.IncludeKm),
    $Body,
    'exit /b %ERRORLEVEL%'
  )
  Set-Content -LiteralPath $WrapperPath -Value $lines -Encoding ascii
  Invoke-Checked 'cmd.exe' @('/c', $WrapperPath)
}

function Find-Python3 {
  $candidates = New-Object System.Collections.Generic.List[hashtable]
  foreach ($entry in @(
    @{ Exe = 'python'; Prefix = @() },
    @{ Exe = 'python3'; Prefix = @() },
    @{ Exe = 'py'; Prefix = @('-3') }
  )) {
    $candidates.Add($entry)
  }
  $mesonCmd = Get-Command meson -ErrorAction SilentlyContinue
  if ($mesonCmd -and $mesonCmd.Source) {
    $scriptsDir = Split-Path -Parent $mesonCmd.Source
    $venvRoot = Split-Path -Parent $scriptsDir
    foreach ($candPy in @((Join-Path $scriptsDir 'python.exe'), (Join-Path $venvRoot 'python.exe'))) {
      if (Test-Path -LiteralPath $candPy) {
        $candidates.Add(@{ Exe = $candPy; Prefix = @() })
      }
    }
  }
  foreach ($cand in $candidates) {
    $cmd = Get-Command $cand.Exe -ErrorAction SilentlyContinue
    if (-not $cmd) { continue }
    try {
      $probeArgs = @()
      if ($cand.Prefix) { $probeArgs += $cand.Prefix }
      $probeArgs += @('-c', 'import sys; print(sys.version_info[0])')
      $prevEap = $ErrorActionPreference
      $ErrorActionPreference = 'Continue'
      try {
        $ver = & $cmd.Source @probeArgs 2>$null
        $rc = $LASTEXITCODE
      } finally {
        $ErrorActionPreference = $prevEap
      }
      if ($rc -eq 0 -and (($ver -join '').Trim() -eq '3')) {
        return @{
          Exe = $cmd.Source
          Prefix = $cand.Prefix
        }
      }
    } catch {
      continue
    }
  }
  return $null
}

function Verify-Win7PeBinary {
  param(
    [Parameter(Mandatory=$true)][string]$BinaryPath,
    [Parameter(Mandatory=$true)][string]$Role,
    [Parameter(Mandatory=$true)][ValidateSet('x64','x86')][string]$Arch,
    [hashtable]$Python3,
    [string]$PeValidatorScript,
    [string]$VcVarsAll,
    [string]$VcArch,
    [hashtable]$Wdk,
    [string]$WrapperPath
  )
  if (-not (Test-Path -LiteralPath $BinaryPath)) {
    throw "Missing PE binary for Win7 validation: $BinaryPath"
  }
  if ($Python3 -and $PeValidatorScript -and (Test-Path -LiteralPath $PeValidatorScript)) {
    $pyArgs = @()
    if ($Python3.Prefix) { $pyArgs += $Python3.Prefix }
    $pyArgs += @($PeValidatorScript, '--file', $BinaryPath, '--role', $Role, '--arch', $Arch)
    Invoke-Checked $Python3.Exe $pyArgs
    return
  }

  # Fail-closed fallback if Python 3 is unexpectedly absent from PATH.
  Write-Warning ("Python 3 not found for {0}; falling back to hardened dumpbin check for {1}" -f $PeValidatorScript, $BinaryPath)
  $impFile = "$WrapperPath.imp"
  $expFile = "$WrapperPath.exp"
  $isUmd = ($Role -eq 'neptune_umd' -or $Role -eq 'neptune_umd_x86')
  if ($isUmd) {
    $script = @"
dumpbin /nologo /imports "$BinaryPath" > "$impFile"
if errorlevel 1 exit /b 1
dumpbin /nologo /exports "$BinaryPath" > "$expFile"
if errorlevel 1 exit /b 1
"@
  } else {
    $script = @"
dumpbin /nologo /imports "$BinaryPath" > "$impFile"
if errorlevel 1 exit /b 1
"@
  }
  Invoke-VcCmd -VcVarsAll $VcVarsAll -VcArch $VcArch -Wdk $Wdk -Body $script -WrapperPath $WrapperPath
  $impText = Get-Content -LiteralPath $impFile -Raw
  $impScanText = ($impText -replace '(?m)^[ \t]*Dump of file\b[^\r\n]*[\r\n]*', '')
  $forbiddenPattern = '(?i)(api-ms-win-|ext-ms-win-|VCRUNTIME|UCRTBASE|MSVCP|MSVCR|CONCRT|VCCORLIB|OneCore|mincore|WindowsApp|WakeByAddress|WaitOnAddress|GetSystemTimePreciseAsFileTime|GetCurrentThreadStackLimits|DiscardVirtualMemory|OfferVirtualMemory|ReclaimVirtualMemory|VirtualAlloc2|VirtualAllocFromApp|CreateFile2|SetThreadDescription|GetThreadDescription|AddDllDirectory|RemoveDllDirectory|SetDefaultDllDirectories|LoadPackagedLibrary|PrefetchVirtualMemory|SetProcessMitigationPolicy|GetProcessMitigationPolicy|GetDpiForWindow|GetDpiForSystem|SetProcessDpiAwareness|ExAllocatePool2|ExAllocatePoolZero|ExAllocatePoolUninitialized|MmMapIoSpaceEx|KeQueryUnbiasedInterruptTimePrecise)'
  if ($impScanText -match $forbiddenPattern) {
    throw "Forbidden non-Win7-SP1 or dynamic CRT import detected in $BinaryPath (role=$Role, arch=$Arch): matched '$($Matches[0])'`n$impText"
  }
  if ($isUmd) {
    $expText = Get-Content -LiteralPath $expFile -Raw
    foreach ($sym in @('OpenAdapter', 'OpenAdapter10', 'OpenAdapter10_2', 'OpenAdapter12')) {
      if ($expText -notmatch "\b$sym\b") {
        throw "Missing export '$sym' in $BinaryPath`n$expText"
      }
    }
  }
}

function Resolve-SigningContext {
  param(
    [string]$PfxPath,
    [string]$PfxPassword,
    [string]$CertThumbprint
  )
  if ($PfxPath) {
    $pfxInfo = Assert-Win7DriverPfxFile -PfxPath $PfxPath -PfxPassword $PfxPassword
    Write-Host ("Validated signing PFX: {0} (mode={1}, sha1={2})" -f $pfxInfo.Subject, $pfxInfo.Mode, $pfxInfo.Thumbprint)
    return @{
      Mode = 'pfx'
      PfxPath = $PfxPath
      PfxPassword = $PfxPassword
      Thumbprint = $pfxInfo.Thumbprint
      Subject = $pfxInfo.Subject
      ChainCertBase64 = $pfxInfo.ChainCertBase64
    }
  }
  if ($CertThumbprint) {
    $normThumb = ($CertThumbprint -replace '[^0-9A-Fa-f]', '').ToUpperInvariant()
    $cert = Get-ChildItem Cert:\CurrentUser\My -ErrorAction SilentlyContinue |
      Where-Object { $_.Thumbprint -eq $normThumb } | Select-Object -First 1
    if (-not $cert) {
      throw "Certificate with thumbprint $normThumb not found in Cert:\CurrentUser\My"
    }
    $storePool = Get-Win7StoreChainPool
    $info = Assert-Win7DriverSigningCertificate -Certificate $cert -AdditionalCertificates $storePool -RequirePrivateKey -Context "Cert:\CurrentUser\My\$normThumb"
    Write-Host ("Validated signing cert: {0} (mode={1}, sha1={2})" -f $cert.Subject, $info.Mode, $cert.Thumbprint)
    return @{
      Mode = 'sha1'
      Thumbprint = $cert.Thumbprint
      Subject = $cert.Subject
      ChainCertBase64 = $info.ChainCertBase64
    }
  }

  $storePool = Get-Win7StoreChainPool
  $wdkCandidates = @(Get-ChildItem Cert:\CurrentUser\My -ErrorAction SilentlyContinue |
    Where-Object { $_.Subject -match 'WDKTestCert' })
  foreach ($cand in $wdkCandidates) {
    $check = Test-Win7DriverSigningCertificate -Certificate $cand -AdditionalCertificates $storePool -RequirePrivateKey
    if ($check.Valid) {
      foreach ($w in $check.Warnings) { Write-Warning $w }
      Write-Host ("Using validated WDK test cert: {0} (sha1={1})" -f $cand.Subject, $cand.Thumbprint)
      return @{
        Mode = 'sha1'
        Thumbprint = $cand.Thumbprint
        Subject = $cand.Subject
        ChainCertBase64 = $check.ChainCertBase64
      }
    }
    Write-Warning ("Skipping invalid/expired WDK test cert {0} ({1}): {2}" -f $cand.Subject, $cand.Thumbprint, ($check.Errors -join '; '))
  }

  $selfCandidates = @(Get-ChildItem Cert:\CurrentUser\My -ErrorAction SilentlyContinue |
    Where-Object { $_.Subject -eq 'CN=Virtual Aero Glass Test Signing' })
  foreach ($cand in $selfCandidates) {
    $check = Test-Win7DriverSigningCertificate -Certificate $cand -AdditionalCertificates $storePool -RequirePrivateKey
    if ($check.Valid) {
      foreach ($w in $check.Warnings) { Write-Warning $w }
      Write-Host ("Reusing validated self-signed test cert: {0} (sha1={1})" -f $cand.Subject, $cand.Thumbprint)
      return @{
        Mode = 'sha1'
        Thumbprint = $cand.Thumbprint
        Subject = $cand.Subject
        ChainCertBase64 = $check.ChainCertBase64
      }
    }
    Write-Warning ("Skipping invalid/expired self-signed cert {0} ({1}): {2}" -f $cand.Subject, $cand.Thumbprint, ($check.Errors -join '; '))
  }

  $selfCert = New-Win7TestSigningCertificate -Subject 'CN=Virtual Aero Glass Test Signing'
  Write-Host ("Created and validated Win7 test signing cert: {0} (sha1={1})" -f $selfCert.Subject, $selfCert.Thumbprint)
  return @{
    Mode = 'sha1'
    Thumbprint = $selfCert.Thumbprint
    Subject = $selfCert.Subject
    ChainCertBase64 = @()
  }
}

function Sign-CatalogFile {
  param(
    [hashtable]$Wdk,
    [hashtable]$SignContext,
    [string]$CatPath
  )
  if (-not (Test-Path -LiteralPath $CatPath)) {
    throw "Catalog file not found: $CatPath"
  }
  try {
    if ($SignContext.Mode -eq 'pfx') {
      $signArgs = @('sign', '/f', $SignContext.PfxPath)
      if ($SignContext.PfxPassword) { $signArgs += @('/p', $SignContext.PfxPassword) }
      $signArgs += @('/fd', 'sha1', $CatPath)
      Invoke-Checked $Wdk.SignTool $signArgs
    } else {
      Invoke-Checked $Wdk.SignTool @('sign', '/sha1', $SignContext.Thumbprint, '/fd', 'sha1', $CatPath)
    }

    if ($SignContext.ContainsKey('ChainCertBase64') -and $SignContext.ChainCertBase64 -and $SignContext.ChainCertBase64.Count -gt 0) {
      # signtool omits untrusted self-signed Root CAs (SIGNER_CERT_POLICY_CHAIN_NO_ROOT);
      # append missing chain CA certs directly into the CMS SignedData certificate bag.
      $addedCount = Add-Win7CatalogChainCertificates -CatPath $CatPath -ChainCertBase64 $SignContext.ChainCertBase64
      if ($addedCount -gt 0) {
        Write-Host ("Embedded {0} CA certificate(s) into {1}" -f $addedCount, $CatPath)
      }
    }

    $verified = Assert-Win7CatalogSignature -CatPath $CatPath
    Write-Host ("Verified catalog signature: {0} (mode={1}, sha1={2})" -f $CatPath, $verified.Mode, $verified.Thumbprint)
    return $verified.Signature
  } catch {
    if (Test-Path -LiteralPath $CatPath) {
      Remove-Item -LiteralPath $CatPath -Force -ErrorAction SilentlyContinue
    }
    throw
  }
}

$HostArch = $env:PROCESSOR_ARCHITECTURE
$regArch = (Get-ItemProperty -Path 'HKLM:\SYSTEM\CurrentControlSet\Control\Session Manager\Environment' -Name PROCESSOR_ARCHITECTURE -ErrorAction SilentlyContinue).PROCESSOR_ARCHITECTURE
if ($regArch) { $HostArch = $regArch }
$IsArm64Host = ($HostArch -eq 'ARM64')

# Fail fast on invalid explicit signing PFX/thumbprint before spending minutes compiling.
$PrevalidatedSignContext = $null
if ($PfxPath -or $CertThumbprint) {
  $PrevalidatedSignContext = Resolve-SigningContext -PfxPath $PfxPath -PfxPassword $PfxPassword -CertThumbprint $CertThumbprint
}

$VcX64 = if ($IsArm64Host) { 'arm64_amd64' } else { 'x64' }
$VcX86 = if ($IsArm64Host) { 'arm64_x86' } else { 'x86' }

$VS = Find-VisualStudio
$Wdk = Find-Wdk
$Python3 = Find-Python3
Write-Host ("VS: {0}" -f $VS.InstallPath)
Write-Host ("WDK: {0} (Version: {1}, Include: {2})" -f $Wdk.BinDir, $Wdk.Version, $Wdk.IncludeUm)
Write-Host ("Python3: {0}" -f $(if ($Python3) { $Python3.Exe } else { '<not found; dumpbin fallback>' }))

$SrcRoot = Join-Path $WorkDir 'src'
$BuildRoot = Join-Path $WorkDir 'build'
New-Item -ItemType Directory -Force -Path $SrcRoot, $BuildRoot, $OutDir | Out-Null

$ResolvedWdkKmX86 = Resolve-Wdk22621KmX86 -ExplicitPath $Wdk22621KmX86 -WorkDir $WorkDir -SkipFetch:$SkipFetch
Write-Host ("WDK 22621 km\x86: {0}" -f $ResolvedWdkKmX86)

$ViogpuDir = Ensure-PatchedRepo -Name 'viogpu-wddm' -Spec $Manifest.viogpu_wddm -SrcRoot $SrcRoot
$MesaDir = Ensure-PatchedRepo -Name 'mesa' -Spec $Manifest.mesa -SrcRoot $SrcRoot

# 1a. Build x64 KMD + services (viogpu3d.sys, viogpuap.exe, vgpusrv.exe)
$msbuildX64Args = @(
  (Join-Path $ViogpuDir 'viogpu.sln'),
  '/t:viogpu3d',
  '/p:Configuration=Win10 Release',
  '/p:Platform=x64',
  "/p:_BUILD_MINOR_VERSION_=$Minor",
  '/p:SkipPackageVerification=true',
  '/p:ApiValidator_Enable=false',
  '/m',
  '/v:m',
  '/nologo'
)
Invoke-Checked $VS.MSBuild $msbuildX64Args

$KmdSys64 = Join-Path $ViogpuDir 'viogpu3d\objfre_win10_amd64\amd64\viogpu3d.sys'
$ViogpuAp64 = Join-Path $ViogpuDir 'viogpuap\objfre_win10_amd64\amd64\viogpuap.exe'
$VgpusRv64 = Join-Path $ViogpuDir 'viogpusc\objfre_win10_amd64\amd64\vgpusrv.exe'
foreach ($f in @($KmdSys64, $ViogpuAp64, $VgpusRv64)) {
  if (-not (Test-Path -LiteralPath $f)) { throw "Missing x64 KMD build artifact: $f" }
}
Verify-Win7PeBinary -BinaryPath $KmdSys64 -Role 'viogpu3d_sys' -Arch 'x64' -Python3 $Python3 -PeValidatorScript $PeValidatorScript -VcVarsAll $VS.VcVarsAll -VcArch $VcX64 -Wdk $Wdk -WrapperPath (Join-Path $BuildRoot 'verify-kmd-x64.cmd')
Verify-Win7PeBinary -BinaryPath $ViogpuAp64 -Role 'viogpuap' -Arch 'x64' -Python3 $Python3 -PeValidatorScript $PeValidatorScript -VcVarsAll $VS.VcVarsAll -VcArch $VcX64 -Wdk $Wdk -WrapperPath (Join-Path $BuildRoot 'verify-viogpuap-x64.cmd')
Verify-Win7PeBinary -BinaryPath $VgpusRv64 -Role 'vgpusrv' -Arch 'x64' -Python3 $Python3 -PeValidatorScript $PeValidatorScript -VcVarsAll $VS.VcVarsAll -VcArch $VcX64 -Wdk $Wdk -WrapperPath (Join-Path $BuildRoot 'verify-vgpusrv-x64.cmd')

# 1b. Build x86 (Win32) KMD + services using WDK 22621 km\x86 libs side-by-side
# Use a .cmd wrapper matching Source/probes/win7-d3d/tools/build-kmd.cmd so the
# trailing backslash in DDK_LIB_PATH is preserved safely even if the path has spaces.
$WdkKmX86Clean = $ResolvedWdkKmX86.TrimEnd('\')
$KmdX86Wrapper = Join-Path $BuildRoot 'build-kmd-x86.cmd'
$KmdX86Lines = @(
  '@echo off',
  'setlocal',
  ('"{0}" "{1}" /p:Configuration="Win10 Release" /p:Platform=Win32 /p:_BUILD_MINOR_VERSION_={2} /p:TargetPlatformVersion_CO={3} /v:m /nologo' -f $VS.MSBuild, (Join-Path $ViogpuDir 'VirtIO\VirtioLib.vcxproj'), $Minor, $Wdk.Version),
  'if errorlevel 1 exit /b 1',
  ('"{0}" "{1}" /p:Configuration="Win10 Release" /p:Platform=Win32 /p:_BUILD_MINOR_VERSION_={2} /v:m /nologo' -f $VS.MSBuild, (Join-Path $ViogpuDir 'viogpuap\viogpuap.vcxproj'), $Minor),
  'if errorlevel 1 exit /b 1',
  ('"{0}" "{1}" /p:Configuration="Win10 Release" /p:Platform=Win32 /p:_BUILD_MINOR_VERSION_={2} /v:m /nologo' -f $VS.MSBuild, (Join-Path $ViogpuDir 'viogpusc\viogpusc.vcxproj'), $Minor),
  'if errorlevel 1 exit /b 1',
  ('"{0}" "{1}" /p:Configuration="Win10 Release" /p:Platform=Win32 /p:_BUILD_MINOR_VERSION_={2} /p:SkipPackageVerification=true /p:ApiValidator_Enable=false /p:TargetPlatformVersion_CO={3} /p:DDK_LIB_PATH="{4}\\" /p:KM_LIB_PATH="{4}" /p:KernelBufferOverflowLib="{4}\BufferOverflowK.lib" /v:m /nologo' -f $VS.MSBuild, (Join-Path $ViogpuDir 'viogpu3d\viogpu3d.vcxproj'), $Minor, $Wdk.Version, $WdkKmX86Clean),
  'exit /b %ERRORLEVEL%'
)
Set-Content -LiteralPath $KmdX86Wrapper -Value $KmdX86Lines -Encoding ascii
Invoke-Checked 'cmd.exe' @('/c', $KmdX86Wrapper)

$KmdSys86 = Join-Path $ViogpuDir 'viogpu3d\objfre_win10_x86\i386\viogpu3d.sys'
$ViogpuAp86 = Join-Path $ViogpuDir 'viogpuap\objfre_win10_x86\i386\viogpuap.exe'
$VgpusRv86 = Join-Path $ViogpuDir 'viogpusc\objfre_win10_x86\i386\vgpusrv.exe'
foreach ($f in @($KmdSys86, $ViogpuAp86, $VgpusRv86)) {
  if (-not (Test-Path -LiteralPath $f)) { throw "Missing x86 KMD build artifact: $f" }
}
Verify-Win7PeBinary -BinaryPath $KmdSys86 -Role 'viogpu3d_sys' -Arch 'x86' -Python3 $Python3 -PeValidatorScript $PeValidatorScript -VcVarsAll $VS.VcVarsAll -VcArch $VcX64 -Wdk $Wdk -WrapperPath (Join-Path $BuildRoot 'verify-kmd-x86.cmd')
Verify-Win7PeBinary -BinaryPath $ViogpuAp86 -Role 'viogpuap' -Arch 'x86' -Python3 $Python3 -PeValidatorScript $PeValidatorScript -VcVarsAll $VS.VcVarsAll -VcArch $VcX64 -Wdk $Wdk -WrapperPath (Join-Path $BuildRoot 'verify-viogpuap-x86.cmd')
Verify-Win7PeBinary -BinaryPath $VgpusRv86 -Role 'vgpusrv' -Arch 'x86' -Python3 $Python3 -PeValidatorScript $PeValidatorScript -VcVarsAll $VS.VcVarsAll -VcArch $VcX64 -Wdk $Wdk -WrapperPath (Join-Path $BuildRoot 'verify-vgpusrv-x86.cmd')

# 2. Build Neptune/Triton UMD x64 & x86 (static /MT, Windows 7 SP1 target)
# Mesa defaults min-windows-version to 8, which links synchronization.lib and emits
# static imports from api-ms-win-core-synch-l1-2-0.dll (WaitOnAddress / WakeByAddress*),
# breaking clean Windows 7 SP1 guests (Issue #24). Pinning 7 defines WINDOWS_NO_FUTEX.
$UmdVer = "8.17.1.$Minor"
$CommonMesonArgs = @(
  '--buildtype=release',
  '-Db_vscrt=mt',
  '-Dmin-windows-version=7',
  '-Dc_args=/experimental:c11atomics',
  '-Dplatforms=windows',
  '-Dneptune=true',
  '-Dnpt_wine=false',
  '-Dnpt_umd=ddi',
  "-Dnpt_umd_version=$UmdVer",
  '-Dgallium-drivers=',
  '-Dvulkan-drivers=',
  '-Dopengl=false',
  '-Dgles1=disabled',
  '-Dgles2=disabled',
  '-Dglx=disabled',
  '-Degl=disabled',
  '-Dllvm=disabled',
  '-Dzlib=disabled',
  '-Dzstd=disabled',
  '-Dbuild-tests=false'
) -join ' '

$MesaX64Build = Join-Path $BuildRoot 'mesa-win7-x64'
if (Test-Path $MesaX64Build) { Remove-Item -Recurse -Force $MesaX64Build }
Invoke-VcCmd -VcVarsAll $VS.VcVarsAll -VcArch $VcX64 -Wdk $Wdk -WrapperPath (Join-Path $BuildRoot 'build-umd-x64.cmd') -Body @"
meson setup "$MesaX64Build" "$MesaDir" $CommonMesonArgs
if errorlevel 1 exit /b 1
ninja -C "$MesaX64Build" src/virtio/neptune/triton/neptune_umd.dll
"@
$Umd64Dll = Join-Path $MesaX64Build 'src\virtio\neptune\triton\neptune_umd.dll'
if (-not (Test-Path $Umd64Dll)) { throw "Missing x64 UMD: $Umd64Dll" }
Verify-Win7PeBinary -BinaryPath $Umd64Dll -Role 'neptune_umd' -Arch 'x64' -Python3 $Python3 -PeValidatorScript $PeValidatorScript -VcVarsAll $VS.VcVarsAll -VcArch $VcX64 -Wdk $Wdk -WrapperPath (Join-Path $BuildRoot 'verify-umd-x64.cmd')

$MesaX86Build = Join-Path $BuildRoot 'mesa-win7-x86'
if (Test-Path $MesaX86Build) { Remove-Item -Recurse -Force $MesaX86Build }
Invoke-VcCmd -VcVarsAll $VS.VcVarsAll -VcArch $VcX86 -Wdk $Wdk -WrapperPath (Join-Path $BuildRoot 'build-umd-x86.cmd') -Body @"
meson setup "$MesaX86Build" "$MesaDir" $CommonMesonArgs
if errorlevel 1 exit /b 1
ninja -C "$MesaX86Build" src/virtio/neptune/triton/neptune_umd.dll
"@
$Umd86Dll = Join-Path $MesaX86Build 'src\virtio\neptune\triton\neptune_umd.dll'
if (-not (Test-Path $Umd86Dll)) { throw "Missing x86 UMD: $Umd86Dll" }
Verify-Win7PeBinary -BinaryPath $Umd86Dll -Role 'neptune_umd_x86' -Arch 'x86' -Python3 $Python3 -PeValidatorScript $PeValidatorScript -VcVarsAll $VS.VcVarsAll -VcArch $VcX64 -Wdk $Wdk -WrapperPath (Join-Path $BuildRoot 'verify-umd-x86.cmd')

# 3. Build Guest Agent x64 (vag-agent.exe) & x86 (vag-agent-x86.exe)
$AgentDir = Join-Path $OutDir 'agent'
New-Item -ItemType Directory -Force -Path $AgentDir | Out-Null
$AgentSrc = Join-Path $SourceDir 'tools\WinGuestAgent\vag_agent.cpp'
$AgentLibs = 'user32.lib gdi32.lib gdiplus.lib shell32.lib advapi32.lib iphlpapi.lib ws2_32.lib winhttp.lib mpr.lib ole32.lib shlwapi.lib crypt32.lib version.lib'

$AgentExe64 = Join-Path $AgentDir 'vag-agent.exe'
Invoke-VcCmd -VcVarsAll $VS.VcVarsAll -VcArch $VcX64 -Wdk $Wdk -WrapperPath (Join-Path $BuildRoot 'build-agent-x64.cmd') -Body @"
cl /nologo /utf-8 /std:c++17 /MT /O2 /W3 /EHsc /DUNICODE /D_UNICODE /D_WIN32_WINNT=0x0601 "$AgentSrc" /Fo"$BuildRoot\vag_agent_x64.obj" /Fe:"$AgentExe64" /link /SUBSYSTEM:WINDOWS,6.01 /OSVERSION:6.01 /OPT:REF /OPT:ICF $AgentLibs
"@
if (-not (Test-Path $AgentExe64)) { throw "Missing x64 vag-agent.exe: $AgentExe64" }
Verify-Win7PeBinary -BinaryPath $AgentExe64 -Role 'vag_agent' -Arch 'x64' -Python3 $Python3 -PeValidatorScript $PeValidatorScript -VcVarsAll $VS.VcVarsAll -VcArch $VcX64 -Wdk $Wdk -WrapperPath (Join-Path $BuildRoot 'verify-agent-x64.cmd')

$AgentExe86 = Join-Path $AgentDir 'vag-agent-x86.exe'
Invoke-VcCmd -VcVarsAll $VS.VcVarsAll -VcArch $VcX86 -Wdk $Wdk -WrapperPath (Join-Path $BuildRoot 'build-agent-x86.cmd') -Body @"
cl /nologo /utf-8 /std:c++17 /MT /O2 /W3 /EHsc /DUNICODE /D_UNICODE /D_WIN32_WINNT=0x0601 "$AgentSrc" /Fo"$BuildRoot\vag_agent_x86.obj" /Fe:"$AgentExe86" /link /SUBSYSTEM:WINDOWS,6.01 /OSVERSION:6.01 /OPT:REF /OPT:ICF $AgentLibs
"@
if (-not (Test-Path $AgentExe86)) { throw "Missing x86 vag-agent-x86.exe: $AgentExe86" }
Verify-Win7PeBinary -BinaryPath $AgentExe86 -Role 'vag_agent' -Arch 'x86' -Python3 $Python3 -PeValidatorScript $PeValidatorScript -VcVarsAll $VS.VcVarsAll -VcArch $VcX64 -Wdk $Wdk -WrapperPath (Join-Path $BuildRoot 'verify-agent-x86.cmd')

# 3b. Build Guest Tools GUI Installer (Setup.exe, universal x86)
$SetupDir = Join-Path $SourceDir 'tools\WinGuestTools\Setup'
$SetupSrc = Join-Path $SetupDir 'setup.cpp'
$SetupRc = Join-Path $SetupDir 'setup.rc'
$SetupRes = Join-Path $BuildRoot 'vag_setup_x86.res'
$SetupObj = Join-Path $BuildRoot 'vag_setup_x86.obj'
$SetupExe = Join-Path $AgentDir 'Setup.exe'
$SetupLibs = 'user32.lib gdi32.lib comctl32.lib shell32.lib advapi32.lib ole32.lib oleaut32.lib taskschd.lib uuid.lib crypt32.lib version.lib shlwapi.lib setupapi.lib cfgmgr32.lib'
Invoke-VcCmd -VcVarsAll $VS.VcVarsAll -VcArch $VcX86 -Wdk $Wdk -WrapperPath (Join-Path $BuildRoot 'build-setup-x86.cmd') -Body @"
rc /nologo /fo "$SetupRes" "$SetupRc"
if errorlevel 1 exit /b 1
cl /nologo /utf-8 /std:c++17 /MT /O2 /W3 /EHsc /DUNICODE /D_UNICODE /D_WIN32_WINNT=0x0600 "$SetupSrc" "$SetupRes" /Fo"$SetupObj" /Fe:"$SetupExe" /link /SUBSYSTEM:WINDOWS,6.00 /OSVERSION:6.00 /MANIFEST:NO /OPT:REF /OPT:ICF $SetupLibs
"@
if (-not (Test-Path $SetupExe)) { throw "Missing Setup.exe: $SetupExe" }
Verify-Win7PeBinary -BinaryPath $SetupExe -Role 'setup' -Arch 'x86' -Python3 $Python3 -PeValidatorScript $PeValidatorScript -VcVarsAll $VS.VcVarsAll -VcArch $VcX64 -Wdk $Wdk -WrapperPath (Join-Path $BuildRoot 'verify-setup-x86.cmd')

# 4. Optional d3dprobe.exe
if ($BuildProbe) {
  $ProbeDir = Join-Path $OutDir 'probe'
  New-Item -ItemType Directory -Force -Path $ProbeDir | Out-Null
  $ProbeSrc = Join-Path $SourceDir 'probes\win7-d3d\d3dprobe.cpp'
  $ProbeExe = Join-Path $ProbeDir 'd3dprobe.exe'
  Invoke-VcCmd -VcVarsAll $VS.VcVarsAll -VcArch $VcX64 -Wdk $Wdk -WrapperPath (Join-Path $BuildRoot 'build-probe.cmd') -Body @"
cl /nologo /utf-8 /MT /O2 /W3 /EHsc /D_WIN32_WINNT=0x0601 "$ProbeSrc" /Fo"$BuildRoot\d3dprobe.obj" /Fe:"$ProbeExe" /link /SUBSYSTEM:CONSOLE,6.01 /OSVERSION:6.01 user32.lib advapi32.lib dxguid.lib
"@
  if (-not (Test-Path $ProbeExe)) { throw "Missing d3dprobe.exe: $ProbeExe" }
  Verify-Win7PeBinary -BinaryPath $ProbeExe -Role 'd3dprobe' -Arch 'x64' -Python3 $Python3 -PeValidatorScript $PeValidatorScript -VcVarsAll $VS.VcVarsAll -VcArch $VcX64 -Wdk $Wdk -WrapperPath (Join-Path $BuildRoot 'verify-probe-x64.cmd')
}

# 5. Stage driver packages pkg<Minor> (x64) and pkg<Minor>-x86 (x86) + Inf2Cat + SignTool
$SignContext = if ($PrevalidatedSignContext) {
  $PrevalidatedSignContext
} else {
  Resolve-SigningContext -PfxPath $PfxPath -PfxPassword $PfxPassword -CertThumbprint $CertThumbprint
}

# 5a. x64 package (pkg<Minor>)
$PkgDir64 = Join-Path $OutDir ("pkg$Minor")
if (Test-Path -LiteralPath $PkgDir64) { Remove-Item -Recurse -Force -LiteralPath $PkgDir64 }
New-Item -ItemType Directory -Force -Path $PkgDir64 | Out-Null

$InfSrc64 = Join-Path $SourceDir 'vendor\win7-drivers\viogpu3d.inf'
$InfDst64 = Join-Path $PkgDir64 'viogpu3d.inf'
Copy-Item -Force $InfSrc64 $InfDst64
(Get-Content -LiteralPath $InfDst64) |
  ForEach-Object { if ($_ -match '^DriverVer=') { "DriverVer=$Date,$UmdVer" } else { $_ } } |
  Set-Content -LiteralPath $InfDst64 -Encoding ascii

Copy-Item -Force $KmdSys64 (Join-Path $PkgDir64 'viogpu3d.sys')
Copy-Item -Force $Umd64Dll (Join-Path $PkgDir64 'neptune_umd.dll')
Copy-Item -Force $Umd86Dll (Join-Path $PkgDir64 'neptune_umd_x86.dll')
Copy-Item -Force $VgpusRv64 (Join-Path $PkgDir64 'vgpusrv.exe')
Copy-Item -Force $ViogpuAp64 (Join-Path $PkgDir64 'viogpuap.exe')

Invoke-Checked $Wdk.Inf2Cat @('/os:7_X64', "/driver:$PkgDir64")
$CatPath64 = Join-Path $PkgDir64 'viogpu3d.cat'
$sig64 = Sign-CatalogFile -Wdk $Wdk -SignContext $SignContext -CatPath $CatPath64

# 5b. x86 package (pkg<Minor>-x86, matching pack-driver.ps1 & build-win7-guest-tools-iso.py)
$PkgDir86 = Join-Path $OutDir ("pkg$Minor-x86")
if (Test-Path -LiteralPath $PkgDir86) { Remove-Item -Recurse -Force -LiteralPath $PkgDir86 }
New-Item -ItemType Directory -Force -Path $PkgDir86 | Out-Null

$InfSrc86 = Join-Path $SourceDir 'vendor\win7-drivers\viogpu3d_x86.inf'
if (-not (Test-Path -LiteralPath $InfSrc86)) { throw "Missing x86 INF template: $InfSrc86" }
$InfDst86 = Join-Path $PkgDir86 'viogpu3d.inf'
Copy-Item -Force $InfSrc86 $InfDst86
(Get-Content -LiteralPath $InfDst86) |
  ForEach-Object { if ($_ -match '^DriverVer=') { "DriverVer=$Date,$UmdVer" } else { $_ } } |
  Set-Content -LiteralPath $InfDst86 -Encoding ascii

Copy-Item -Force $KmdSys86 (Join-Path $PkgDir86 'viogpu3d.sys')
Copy-Item -Force $Umd86Dll (Join-Path $PkgDir86 'neptune_umd.dll')
Copy-Item -Force $VgpusRv86 (Join-Path $PkgDir86 'vgpusrv.exe')
Copy-Item -Force $ViogpuAp86 (Join-Path $PkgDir86 'viogpuap.exe')

Invoke-Checked $Wdk.Inf2Cat @('/os:7_X86', "/driver:$PkgDir86")
$CatPath86 = Join-Path $PkgDir86 'viogpu3d.cat'
$sig86 = Sign-CatalogFile -Wdk $Wdk -SignContext $SignContext -CatPath $CatPath86

if ($sig64.SignerCertificate.Thumbprint -ne $sig86.SignerCertificate.Thumbprint) {
  throw ("x64 and x86 catalogs were signed with different certificates: {0} vs {1}" -f $sig64.SignerCertificate.Thumbprint, $sig86.SignerCertificate.Thumbprint)
}

Write-Host ("Driver packages ready: x64={0}, x86={1} (DriverVer={2},{3}, signer={4})" -f $PkgDir64, $PkgDir86, $Date, $UmdVer, $sig64.SignerCertificate.Subject)
Write-Host ("Guest Agents ready: x64={0}, x86={1}, setup={2}" -f $AgentExe64, $AgentExe86, $SetupExe)
