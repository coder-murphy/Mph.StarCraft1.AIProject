param(
  [int]$Port = 5173
)
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$editorDir = Join-Path $root "editor"

# Ensure default Node.js install directory is on PATH even in freshly opened terminals
if (-not (Get-Command node -ErrorAction SilentlyContinue)) {
  $nodeDir = "C:\Program Files\nodejs"
  if (Test-Path (Join-Path $nodeDir "node.exe")) {
    $env:Path = "$nodeDir;" + $env:Path
  } else {
    throw "Node.js not found. Install Node.js LTS first."
  }
}

Push-Location $editorDir
try {
  if (-not (Test-Path (Join-Path $editorDir "node_modules"))) {
    Write-Host "Installing editor dependencies..."
    & npm.cmd install
    if ($LASTEXITCODE -ne 0) { throw "npm install failed" }
  }
  Write-Host "Starting Murphy Block Editor on http://localhost:$Port ..."
  & npm.cmd run dev -- --port $Port --open
} finally {
  Pop-Location
}
