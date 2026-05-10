param(
  [Parameter(Mandatory=$true)]
  [string]$Mode,

  [string]$Target = ""
)

function Invoke-Cmd([string]$Cmd) {
  Write-Host $Cmd
  iex $Cmd
  if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

if ($Mode -eq "prune") {
  Invoke-Cmd "cmake -P tools/prune.cmake"
  exit 0
}

if ($Mode -notin @("dev","release","tests","coverage","bench")) {
  Write-Error "Mode must be one of: dev, release, tests, coverage, bench, prune"
  exit 1
}

$Preset = $Mode

Invoke-Cmd "cmake --preset $Preset"

if ($Target -ne "") {
  Invoke-Cmd "cmake --build --preset $Preset --target $Target"
} else {
  Invoke-Cmd "cmake --build --preset $Preset"
}

if ($Preset -eq "tests") {
  Invoke-Cmd "ctest --preset tests"
}
elseif ($Preset -eq "coverage" -and $Target -ne "coverage") {
  Write-Host "Hint: run: cmake --build --preset coverage --target coverage"
}
