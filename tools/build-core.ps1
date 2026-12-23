param(
  [string]$Configuration = "Release",
  [string]$Platform = "Win32"
)
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$proj = Join-Path $root "core\MurphyAIModule.vcxproj"
$bwapiRoot = Join-Path $root "Runtime\BWAPI\Release_Binary"
if (-not (Test-Path (Join-Path $bwapiRoot "BWAPILIB\BWAPILIB.vcxproj"))) {
  throw "BWAPI 4.4.0 Release_Binary not found at $bwapiRoot. Place the official BWAPI 4.4.0 Release_Binary folder there first."
}

$msbuild = $null
$vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
if (Test-Path $vswhere) {
  $install = & $vswhere -latest -products * -requires Microsoft.Component.MSBuild -property installationPath 2>$null
  if ($install) {
    $cand = Join-Path $install "MSBuild\Current\Bin\MSBuild.exe"
    if (Test-Path $cand) { $msbuild = $cand }
  }
}
if (-not $msbuild) {
  $cand = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\2022\BuildTools\MSBuild\Current\Bin\MSBuild.exe"
  if (Test-Path $cand) { $msbuild = $cand }
}
if (-not $msbuild) { throw "MSBuild.exe not found. Install Visual Studio Build Tools 2022 (v143, C++ x86/x64)." }

Write-Host "MSBuild: $msbuild"
& $msbuild $proj "/p:Configuration=$Configuration" "/p:Platform=$Platform" /m /v:minimal /nologo
if ($LASTEXITCODE -ne 0) { throw "MSBuild failed with exit code $LASTEXITCODE" }

$dll = Join-Path $root "core\$Configuration\Mph.StarCraft1.AIProject.dll"
if (Test-Path $dll) {
  $hash = (Get-FileHash -LiteralPath $dll -Algorithm SHA256).Hash.Substring(0, 16)
  Write-Host "Built: $dll"
  Write-Host "Size:  $((Get-Item -LiteralPath $dll).Length) bytes, SHA256: $hash..."
}
