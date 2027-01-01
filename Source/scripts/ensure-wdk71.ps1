<#
.SYNOPSIS
  Provision a self-contained WDK 7.1.0 (7600.16385.1, x86 + amd64) build tree for Windows XP driver builds.
.DESCRIPTION
  Downloads the official Microsoft WDK 7.1.0 ISO (`GRMWDK_EN_7600_1.ISO`), verifies exact byte size
  and SHA-256 digest, selectively extracts the 27 required x86 + amd64 MSI/CAB pairs via `7z`
  (falling back to `Mount-DiskImage` when `7z` is unavailable), unpacks them cleanly via zero-GUI
  `msiexec /a`, and writes a side-by-side `bin\selfsign\Inf2Cat.exe.config` shim so `Inf2Cat.exe`
  runs on inbox .NET Framework 4.x without requiring .NET Framework 3.5.

  Supports an optional mirror fallback (`-MirrorUrl`, `-MirrorAuthHeader`, `-MirrorArchiveSha256`)
  when the primary Microsoft CDN download is unavailable. All integrity checks fail closed.
#>
[CmdletBinding()]
param(
  [Parameter(Mandatory = $true)]
  [string]$InstallDir,
  [string]$MirrorUrl = '',
  [string]$MirrorAuthHeader = '',
  [string]$MirrorArchiveSha256 = '',
  [switch]$WriteGithubEnv,
  [switch]$Force
)

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
try {
  [Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12
} catch {}

if ([string]::IsNullOrWhiteSpace($InstallDir) -or ($InstallDir -match '\s')) {
  throw "InstallDir must be non-empty and must not contain whitespace (WDK 7.1 bin\setenv.bat fails on spaces): '$InstallDir'"
}

$OfficialIsoUrl    = 'https://download.microsoft.com/download/4/A/2/4A25C7D5-EFBE-4182-B6A9-AE6850409A78/GRMWDK_EN_7600_1.ISO'
$OfficialIsoSize   = 649877504L
$OfficialIsoSha256 = '5edc723b50ea28a070cad361dd0927df402b7a861a036bbcf11d27ebba77657d'

# Exact 27 MSIs providing a complete x86 + amd64 WDK 7.1 build and packaging environment
# (WXP x86, WNET x86/amd64, WLH x86/amd64, WIN7 x86/amd64, CRT, headers, signing/INF/PnP tools).
$CoreMsis = @(
  'buildtools_x86fre.msi',
  'buildtools_x64fre.msi',
  'headers.msi',
  'libs_x86fre.msi',
  'libs_x64fre.msi',
  'wxplibs_x86fre.msi',
  'wnetlibs_x86fre.msi',
  'wnetlibs_x64fre.msi',
  'vistalibs_x86fre.msi',
  'vistalibs_x64fre.msi',
  'offreg_x86fre.msi',
  'offreg_x64fre.msi',
  'setuptools_x86fre.msi',
  'setuptools_x64fre.msi',
  'tools_x86fre.msi',
  'tools_x64fre.msi',
  'generaltools_x86fre.msi',
  'generaltools_x64fre.msi',
  'drvtools_x86fre.msi',
  'drvtools_x64fre.msi',
  'chkinftool_x86fre.msi',
  'pnptools_x86fre.msi',
  'pnptools_x64fre.msi',
  'wdftools_x86fre.msi',
  'wdftools_x64fre.msi',
  'tracingtool_x86fre.msi',
  'tracingtool_x64fre.msi'
)

$RequiredSentinels = @(
  'bin\setenv.bat',
  'bin\x86\x86\cl.exe',
  'bin\x86\x86\link.exe',
  'bin\x86\amd64\cl.exe',
  'bin\x86\amd64\link.exe',
  'bin\x86\rc.exe',
  'bin\x86\nmake.exe',
  'bin\x86\build.exe',
  'bin\selfsign\Inf2Cat.exe',
  'bin\selfsign\Inf2Cat.exe.config',
  'inc\ddk\ntddk.h',
  'inc\api\d3d9.h',
  'inc\crt\stdio.h',
  'lib\wxp\i386\ntoskrnl.lib',
  'lib\wxp\i386\win32k.lib',
  'lib\wxp\i386\videoprt.lib',
  'lib\wnet\amd64\ntoskrnl.lib',
  'lib\Crt\i386\libcmt.lib',
  'lib\Crt\amd64\libcmt.lib'
)

function Find-SevenZip {
  $cmd = Get-Command 7z -ErrorAction SilentlyContinue
  if ($cmd) { return $cmd.Source }
  foreach ($cand in @('C:\Program Files\7-Zip\7z.exe', 'C:\Program Files (x86)\7-Zip\7z.exe')) {
    if (Test-Path -LiteralPath $cand) { return $cand }
  }
  return ''
}

function Write-Inf2CatConfig([string]$Root) {
  $cfgPath = Join-Path $Root 'bin\selfsign\Inf2Cat.exe.config'
  $cfgDir = Split-Path -Parent $cfgPath
  if ($cfgDir -and -not (Test-Path -LiteralPath $cfgDir)) {
    New-Item -ItemType Directory -Force -Path $cfgDir | Out-Null
  }
  $cfgXml = @"
<?xml version="1.0" encoding="utf-8"?>
<configuration>
  <startup useLegacyV2RuntimeActivationPolicy="true">
    <supportedRuntime version="v4.0" />
    <supportedRuntime version="v2.0.50727" />
  </startup>
</configuration>
"@ + "`r`n"
  $utf8NoBom = New-Object System.Text.UTF8Encoding($false)
  [System.IO.File]::WriteAllText($cfgPath, $cfgXml, $utf8NoBom)
}

function Test-Wdk71Tree([string]$Root) {
  $missing = @()
  foreach ($rel in $RequiredSentinels) {
    if (-not (Test-Path -LiteralPath (Join-Path $Root $rel))) {
      $missing += $rel
    }
  }
  return $missing
}

function Invoke-AtomicDownload {
  param(
    [Parameter(Mandatory = $true)][string]$Uri,
    [Parameter(Mandatory = $true)][string]$DestPath,
    [string]$AuthHeader = ''
  )
  $partPath = "$DestPath.part"
  if (Test-Path -LiteralPath $partPath) { Remove-Item -Force -LiteralPath $partPath -ErrorAction SilentlyContinue }
  $curlCfg = ''
  try {
    $curlCmd = Get-Command curl.exe -ErrorAction SilentlyContinue
    if ($curlCmd) {
      $curlArgs = @('-fL', '--retry', '3', '--retry-delay', '5', '--silent', '--show-error', '-o', $partPath)
      if ($AuthHeader) {
        $curlCfg = "$DestPath.curl.cfg"
        $escapedHdr = $AuthHeader.Replace('\', '\\').Replace('"', '\"')
        $utf8NoBom = New-Object System.Text.UTF8Encoding($false)
        [System.IO.File]::WriteAllText($curlCfg, ('header = "{0}"' -f $escapedHdr) + "`n", $utf8NoBom)
        $curlArgs += @('-K', $curlCfg)
      }
      $curlArgs += $Uri
      $prevEap = $ErrorActionPreference
      try {
        $ErrorActionPreference = 'Continue'
        & $curlCmd.Source @curlArgs 2>&1 | Out-Host
        $rc = $LASTEXITCODE
      } finally {
        $ErrorActionPreference = $prevEap
      }
      if ($rc -ne 0) {
        throw "curl.exe download failed with exit code $rc"
      }
    } else {
      $iwrCmd = Get-Command Invoke-WebRequest -ErrorAction Stop
      $iwrParams = @{ Uri = $Uri; OutFile = $partPath }
      if ($iwrCmd.Parameters.ContainsKey('UseBasicParsing')) {
        $iwrParams['UseBasicParsing'] = $true
      }
      if ($AuthHeader) {
        $colon = $AuthHeader.IndexOf(':')
        if ($colon -gt 0) {
          $hdrName = $AuthHeader.Substring(0, $colon).Trim()
          $hdrVal = $AuthHeader.Substring($colon + 1).Trim()
          $iwrParams['Headers'] = @{ $hdrName = $hdrVal }
        } else {
          $iwrParams['Headers'] = @{ 'Authorization' = $AuthHeader.Trim() }
        }
      }
      Invoke-WebRequest @iwrParams
    }
    if (-not (Test-Path -LiteralPath $partPath)) {
      throw "Downloaded file missing: $partPath"
    }
    Move-Item -Force -LiteralPath $partPath -Destination $DestPath
  } finally {
    if ($curlCfg -and (Test-Path -LiteralPath $curlCfg)) {
      Remove-Item -Force -LiteralPath $curlCfg -ErrorAction SilentlyContinue
    }
    if (Test-Path -LiteralPath $partPath) {
      Remove-Item -Force -LiteralPath $partPath -ErrorAction SilentlyContinue
    }
  }
}

function Expand-Wdk71FromIso([string]$IsoPath, [string]$TargetDir, [string]$ScratchDir) {
  $len = (Get-Item -LiteralPath $IsoPath).Length
  if ($len -ne $OfficialIsoSize) {
    throw "WDK 7.1 ISO size mismatch: expected=$OfficialIsoSize actual=$len"
  }
  $actualSha = (Get-FileHash -Algorithm SHA256 -LiteralPath $IsoPath).Hash.ToLowerInvariant()
  if ($actualSha -ne $OfficialIsoSha256) {
    throw "WDK 7.1 ISO SHA-256 mismatch: expected=$OfficialIsoSha256 actual=$actualSha"
  }
  Write-Host "[OK] WDK 7.1 ISO verified ($len bytes, sha256=$actualSha)"

  $resolvedIso = (Resolve-Path -LiteralPath $IsoPath).Path
  $isoExtract = Join-Path $ScratchDir 'iso-wdk'
  $msiStage   = Join-Path $ScratchDir 'msi-stage'
  New-Item -ItemType Directory -Force -Path $msiStage | Out-Null
  $mountedIso = $false

  try {
    $sevenZip = Find-SevenZip
    if ($sevenZip) {
      New-Item -ItemType Directory -Force -Path $isoExtract | Out-Null
      $extractTargets = @()
      foreach ($m in $CoreMsis) {
        $stem = [System.IO.Path]::GetFileNameWithoutExtension($m)
        $extractTargets += "WDK\$m"
        $extractTargets += "WDK\${stem}_cab*.cab"
      }
      Write-Host "Selectively extracting $($CoreMsis.Count) WDK 7.1 MSI+CAB pairs via 7z..."
      & $sevenZip x -y "-o$isoExtract" $resolvedIso @extractTargets | Out-Null
      if ($LASTEXITCODE -ne 0) {
        throw "7z selective ISO extraction failed with exit code $LASTEXITCODE"
      }
      $wdkDir = Join-Path $isoExtract 'WDK'
    } else {
      Write-Host '7z not found; falling back to Mount-DiskImage...'
      $img = Mount-DiskImage -ImagePath $resolvedIso -PassThru
      $mountedIso = $true
      $drv = ($img | Get-Volume).DriveLetter
      if (-not $drv) {
        throw "Failed to obtain mounted drive letter for $resolvedIso"
      }
      $wdkDir = "${drv}:\WDK"
    }

    Write-Host "Unpacking $($CoreMsis.Count) WDK 7.1 MSIs via msiexec /a..."
    foreach ($m in $CoreMsis) {
      $msiPath = Join-Path $wdkDir $m
      $cabPath = Join-Path $wdkDir (([System.IO.Path]::GetFileNameWithoutExtension($m)) + '_cab001.cab')
      if (-not (Test-Path -LiteralPath $msiPath)) { throw "Missing MSI in extracted/mounted WDK 7.1 ISO: $msiPath" }
      if (-not (Test-Path -LiteralPath $cabPath)) { throw "Missing CAB in extracted/mounted WDK 7.1 ISO: $cabPath" }
      $p = Start-Process -FilePath 'msiexec.exe' -ArgumentList @('/a', "`"$msiPath`"", '/qn', "TARGETDIR=`"$msiStage`"") -Wait -PassThru
      if ($p.ExitCode -ne 0 -and $p.ExitCode -ne 3010) {
        throw "msiexec /a failed on $m with exit code $($p.ExitCode)"
      }
    }

    $unpackedRoot = Get-ChildItem (Join-Path $msiStage 'WinDDK') -Directory | Select-Object -First 1
    if (-not $unpackedRoot) {
      throw "Expected WinDDK\<version> directory under $msiStage"
    }
    Write-Inf2CatConfig $unpackedRoot.FullName
    if (Test-Path -LiteralPath $TargetDir) { Remove-Item -Recurse -Force -LiteralPath $TargetDir }
    Move-Item -LiteralPath $unpackedRoot.FullName -Destination $TargetDir
  } finally {
    if ($mountedIso) {
      Dismount-DiskImage -ImagePath $resolvedIso -ErrorAction SilentlyContinue | Out-Null
    }
  }
}

function Expand-Wdk71FromArchive([string]$ArchivePath, [string]$ExpectedSha256, [string]$TargetDir, [string]$ScratchDir) {
  $actualSha = (Get-FileHash -Algorithm SHA256 -LiteralPath $ArchivePath).Hash.ToLowerInvariant()
  if ($actualSha -ne $ExpectedSha256.ToLowerInvariant()) {
    throw "WDK 7.1 mirror archive SHA-256 mismatch: expected=$ExpectedSha256 actual=$actualSha"
  }
  Write-Host "[OK] WDK 7.1 mirror archive verified (sha256=$actualSha)"

  $tmpExtract = Join-Path $ScratchDir 'archive-stage'
  New-Item -ItemType Directory -Force -Path $tmpExtract | Out-Null
  $sevenZip = Find-SevenZip
  if ($sevenZip) {
    & $sevenZip x -y "-o$tmpExtract" $ArchivePath | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "7z archive extraction failed with exit code $LASTEXITCODE" }
  } elseif (Get-Command tar.exe -ErrorAction SilentlyContinue) {
    & tar.exe -xf $ArchivePath -C $tmpExtract
    if ($LASTEXITCODE -ne 0) { throw "tar.exe archive extraction failed with exit code $LASTEXITCODE" }
  } else {
    Expand-Archive -LiteralPath $ArchivePath -DestinationPath $tmpExtract -Force
  }

  $stageRoot = $tmpExtract
  if (-not (Test-Path -LiteralPath (Join-Path $stageRoot 'bin\setenv.bat'))) {
    $nested = Get-ChildItem -LiteralPath $tmpExtract -Directory | Where-Object {
      Test-Path -LiteralPath (Join-Path $_.FullName 'bin\setenv.bat')
    } | Select-Object -First 1
    if ($nested) { $stageRoot = $nested.FullName }
  }
  Write-Inf2CatConfig $stageRoot
  if (Test-Path -LiteralPath $TargetDir) { Remove-Item -Recurse -Force -LiteralPath $TargetDir }
  Move-Item -LiteralPath $stageRoot -Destination $TargetDir
}

# --- Main ---
$needsProvision = $true
if (-not $Force -and (Test-Path -LiteralPath (Join-Path $InstallDir 'bin\setenv.bat'))) {
  if (-not (Test-Path -LiteralPath (Join-Path $InstallDir 'bin\selfsign\Inf2Cat.exe.config'))) {
    Write-Inf2CatConfig $InstallDir
  }
  $missing = Test-Wdk71Tree $InstallDir
  if ($missing.Count -eq 0) {
    Write-Host "WDK 7.1.0 cache ready: $InstallDir ($($RequiredSentinels.Count) sentinel files verified)"
    $needsProvision = $false
  } else {
    Write-Host ("Cached WDK 7.1.0 tree incomplete ({0} missing); re-provisioning..." -f $missing.Count)
  }
}

if ($needsProvision) {
  $parentDir = Split-Path -Parent $InstallDir
  if ($parentDir -and -not (Test-Path -LiteralPath $parentDir)) {
    New-Item -ItemType Directory -Force -Path $parentDir | Out-Null
  }

  $scratchDir = $InstallDir + '.work-' + [Guid]::NewGuid().ToString('N')
  New-Item -ItemType Directory -Force -Path $scratchDir | Out-Null
  try {
    $downloadedFile = Join-Path $scratchDir 'GRMWDK_EN_7600_1.ISO'
    $usedMirror = $false
    try {
      Write-Host 'Downloading official Microsoft WDK 7.1.0 ISO...'
      Invoke-AtomicDownload -Uri $OfficialIsoUrl -DestPath $downloadedFile
    } catch {
      if ([string]::IsNullOrWhiteSpace($MirrorUrl)) {
        throw "Official Microsoft WDK 7.1.0 ISO download failed and no MirrorUrl fallback is configured: $($_.Exception.Message)"
      }
      Write-Warning ("Official Microsoft WDK 7.1.0 ISO download failed ({0}); falling back to configured MirrorUrl." -f $_.Exception.Message)
      $downloadedFile = Join-Path $scratchDir 'wdk71-mirror.bin'
      Invoke-AtomicDownload -Uri $MirrorUrl.Trim() -DestPath $downloadedFile -AuthHeader $MirrorAuthHeader
      $usedMirror = $true
    }

    if ($usedMirror -and -not [string]::IsNullOrWhiteSpace($MirrorArchiveSha256)) {
      $mirrorSha = (Get-FileHash -Algorithm SHA256 -LiteralPath $downloadedFile).Hash.ToLowerInvariant()
      if ($mirrorSha -eq $OfficialIsoSha256) {
        Expand-Wdk71FromIso $downloadedFile $InstallDir $scratchDir
      } else {
        Expand-Wdk71FromArchive $downloadedFile $MirrorArchiveSha256.Trim() $InstallDir $scratchDir
      }
    } else {
      Expand-Wdk71FromIso $downloadedFile $InstallDir $scratchDir
    }
  } finally {
    if (Test-Path -LiteralPath $scratchDir) {
      Remove-Item -Recurse -Force -LiteralPath $scratchDir -ErrorAction SilentlyContinue
    }
  }

  $missingAfter = Test-Wdk71Tree $InstallDir
  if ($missingAfter.Count -gt 0) {
    throw ("Provisioned WDK 7.1.0 tree at $InstallDir is incomplete; missing: " + ($missingAfter -join ', '))
  }
  Write-Host "WDK 7.1.0 provisioned cleanly at $InstallDir"
}

if ($WriteGithubEnv) {
  if (-not $env:GITHUB_ENV) {
    throw '-WriteGithubEnv was requested, but GITHUB_ENV is not set.'
  }
  "WDK7_PATH=$InstallDir" | Out-File -FilePath $env:GITHUB_ENV -Encoding utf8 -Append
}
