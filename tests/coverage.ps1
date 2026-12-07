$ErrorActionPreference = "Stop"

$sourceDir = Split-Path -Parent $PSScriptRoot
$buildDir = Join-Path $sourceDir "build-coverage"
$reportDir = Join-Path $buildDir "coverage"
$sourceDirPattern = [regex]::Escape($sourceDir.Replace('\', '/'))

if (-not (Get-Command python -ErrorAction SilentlyContinue)) {
    throw "gcovr is required. Install it with: python -m pip install -r tests\requirements.txt"
}

python -m gcovr --version
if ($LASTEXITCODE -ne 0) { throw "gcovr is required. Install it with: python -m pip install -r tests\requirements.txt" }

cmake -S $sourceDir -B $buildDir -G Ninja `
    -DBUILD_TESTING=ON -DFSTFRAME_ENABLE_COVERAGE=ON
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

$profileFiles = @(
    "CMakeFiles\fstframe.dir\src\dataframe.cpp.gcda",
    "CMakeFiles\fstframe.dir\src\read_csv.cpp.gcda",
    "CMakeFiles\fstframe.dir\src\task_scheduler.cpp.gcda",
    "CMakeFiles\read_csv_test.dir\tests\read_csv_test.cpp.gcda",
    "CMakeFiles\dataframe_test.dir\tests\dataframe_test.cpp.gcda",
    "CMakeFiles\task_scheduler_test.dir\tests\task_scheduler_test.cpp.gcda"
)
foreach ($profileFile in $profileFiles) {
    $profilePath = Join-Path $buildDir $profileFile
    if (Test-Path -LiteralPath $profilePath) {
        Remove-Item -LiteralPath $profilePath -Force
    }
}

cmake --build $buildDir --target read_csv_test dataframe_test task_scheduler_test
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

ctest --test-dir $buildDir --output-on-failure
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

New-Item -ItemType Directory -Force -Path $reportDir | Out-Null
# Exclude compiler-only and exception-control-flow arcs from source-level branches.
python -m gcovr --root $sourceDir --object-directory $buildDir `
    --gcov-executable gcov --filter "$sourceDirPattern/src/.*" `
    --gcov-ignore-parse-errors=negative_hits.warn --exclude-unreachable-branches `
    --exclude-throw-branches --delete --print-summary `
    --html-details (Join-Path $reportDir "index.html")
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Output "Coverage report: $(Join-Path $reportDir 'index.html')"
