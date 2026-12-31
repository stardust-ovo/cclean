# cclean build: compile CLI + GUI, then run the regression test.
# Requirements: w64devkit (or another MinGW-w64 toolchain) with gcc and windres on PATH.
# Override compiler path with the CC environment variable if needed.
param([switch]$Candidate)
$ErrorActionPreference = 'Stop'

function Find-Tool([string]$name, [string]$preferred) {
    if ($preferred -and (Test-Path -LiteralPath $preferred -PathType Leaf)) { return $preferred }
    $cmd = Get-Command $name -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($cmd) { return $cmd.Source }
    return $null
}

$gcc = Find-Tool 'gcc.exe' $env:CC
if (-not $gcc) { throw 'gcc.exe not found. Install w64devkit and add its bin directory to PATH, or set CC to the full gcc.exe path.' }
$windresCandidate = Join-Path (Split-Path -Parent $gcc) 'windres.exe'
$windres = Find-Tool 'windres.exe' $windresCandidate
if (-not $windres) { throw 'windres.exe not found next to gcc or on PATH. Use a complete MinGW-w64 toolchain.' }

$root = $PSScriptRoot
$src  = Join-Path $root 'src\cclean.c'
$exe  = Join-Path $root 'build/v3/cclean.exe'
$gsrc = Join-Path $root 'src\cclean_gui.c'
$grc  = Join-Path $root 'src\cclean_gui.rc'
$gres = Join-Path $root 'build/v3/cclean_gui.res'
$gexe = Join-Path $root 'build/v3/cclean-app.exe'
$tsrc = Join-Path $root 'test\test_deep.c'
$texe = Join-Path $root 'build/v3/test_deep.exe'

$suite=Join-Path $root 'build/v3/test3.exe'
New-Item -ItemType Directory -Force -Path (Join-Path $root 'bin'), (Join-Path $root 'build/v3') | Out-Null
foreach ($p in @($src, $gsrc, $grc, $tsrc)) {
    if (-not (Test-Path -LiteralPath $p -PathType Leaf)) { throw "Missing source file: $p" }
}

Write-Host '[1/4] Building cclean.exe ...'
& $gcc -O2 "-Wl,--no-insert-timestamp" -Wall -Wextra -s -Wno-unused-function -municode -o $exe $src -lpsapi
if ($LASTEXITCODE -ne 0) { throw 'cclean build failed' }

Write-Host '[2/4] Building cclean-app.exe ...'
& $windres --target=pe-x86-64 -O coff -i $grc -o $gres
if ($LASTEXITCODE -ne 0) { throw 'GUI resource build failed' }
& $gcc -O2 "-Wl,--no-insert-timestamp" -Wall -Wextra -Wno-unused-function -s -mwindows -o $gexe $gsrc $gres -lcomctl32 -lpsapi
if ($LASTEXITCODE -ne 0) { throw 'GUI build failed' }

Write-Host '[3/4] Building regression tests ...'
& $gcc -O2 "-Wl,--no-insert-timestamp" -Wall -Wextra -Wno-unused-function -o $texe $tsrc -lpsapi
if ($LASTEXITCODE -ne 0) { throw 'test build failed' }

Write-Host '[4/4] Running regression tests ...'
& $texe
if ($LASTEXITCODE -ne 0) { throw 'regression tests failed' }

& $gcc -O2 -Wall -Wextra -Wno-unused-function -o $suite (Join-Path $root 'test/test_v3.c') -lcomctl32 -lgdi32 -lpsapi
if ($LASTEXITCODE) { throw 'fixture compile failed' }
& $suite
if ($LASTEXITCODE) { throw 'fixture failed' }
if (!$Candidate) { Copy-Item -LiteralPath $exe,$gexe -Destination (Join-Path $root 'bin') }
Write-Host ("Build OK: {0} ({1:N0} bytes); {2} ({3:N0} bytes)" -f $exe, (Get-Item -LiteralPath $exe).Length, $gexe, (Get-Item -LiteralPath $gexe).Length)
