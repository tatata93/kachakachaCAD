# Package V2 with runtime libraries, editable samples, manual and license notices.
# Require complete self-tests and reopened sample screenshots before creating the ZIP.
# Keep this entry script ASCII: Windows PowerShell 5.1 reads BOM-less files using ACP.

param(
    [string]$BuildDir = "build-msvc2022-x64",
    [string]$Config = "Release",
    [string]$OutputDir = "",
    [switch]$SkipBuild
)

$ErrorActionPreference = "Stop"

$PythonExe = (Get-Command python -ErrorAction Stop).Source

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
if ([System.IO.Path]::IsPathRooted($BuildDir)) {
    $BuildRoot = $BuildDir
} else {
    $BuildRoot = Join-Path $RepoRoot $BuildDir
}
$ExeName = "kachakacha_cad_next.exe"
$BuiltExe = Join-Path $BuildRoot "$Config\$ExeName"
$SampleWriter = Join-Path $BuildRoot "$Config\kachakacha_v2_write_sample.exe"
$cacheFile = Join-Path $BuildRoot "CMakeCache.txt"
$qtLine = Get-Content -LiteralPath $cacheFile | Where-Object { $_ -match '^Qt6_DIR:[^=]+=' } | Select-Object -First 1
$qtCmake = if ($qtLine) { ($qtLine -split '=', 2)[1] } else { "" }
$qtRoot = if ($qtCmake) { Split-Path (Split-Path (Split-Path $qtCmake -Parent) -Parent) -Parent } else { $env:KACHACAD_QT_ROOT }
$DeployTool = if ($env:KACHACAD_WINDEPLOYQT) { $env:KACHACAD_WINDEPLOYQT } elseif ($qtRoot) { Join-Path $qtRoot "bin\windeployqt.exe" } else { (Get-Command windeployqt.exe -ErrorAction Stop).Source }
$QtPrefix = Split-Path (Split-Path $DeployTool -Parent) -Parent

if (-not $SkipBuild) {
    cmake --build $BuildRoot --config $Config --target kachakacha_cad_next kachakacha_v2_write_sample
    if ($LASTEXITCODE -ne 0) { throw "Build failed" }
}
if (-not (Test-Path -LiteralPath $BuiltExe)) {
    # Ninja uses a single configuration directory; MSVC uses Release/Debug.
    $BuiltExe = Join-Path $BuildRoot $ExeName
    $SampleWriter = Join-Path $BuildRoot "kachakacha_v2_write_sample.exe"
}

foreach ($needed in @($BuiltExe, $SampleWriter, $DeployTool)) {
    if (-not (Test-Path $needed)) {
        Write-Host "Cannot package: missing dependency ($needed)"
        exit 77
    }
}

if ([string]::IsNullOrWhiteSpace($OutputDir)) {
    if ($env:KACHACAD_VERIFICATION_RUN_DIR) { $OutputDir = Join-Path $env:KACHACAD_VERIFICATION_RUN_DIR "package" }
    else { $OutputDir = "out\packages\$([DateTime]::UtcNow.ToString('yyyyMMddTHHmmss'))-$([Guid]::NewGuid().ToString('N').Substring(0,8))" }
}
$Output = if ([System.IO.Path]::IsPathRooted($OutputDir)) { [System.IO.Path]::GetFullPath($OutputDir) } else { [System.IO.Path]::GetFullPath((Join-Path $RepoRoot $OutputDir)) }
$OutputRoot = [System.IO.Path]::GetFullPath((Join-Path $RepoRoot "out"))
if (-not $Output.StartsWith($OutputRoot.TrimEnd('\') + '\', [System.StringComparison]::OrdinalIgnoreCase)) {
    throw "Output must be inside out/: $Output"
}
if (Test-Path -LiteralPath $Output) { throw "Package destination already exists; choose a new directory: $Output" }
New-Item -ItemType Directory -Path $Output | Out-Null

$Deployed = Join-Path $Output $ExeName
Copy-Item -LiteralPath $BuiltExe -Destination $Deployed -Force

$deployConfiguration = if ($Config -eq 'Debug') { '--debug' } else { '--release' }
& $DeployTool $deployConfiguration --no-translations --compiler-runtime --no-opengl-sw `
    --no-system-d3d-compiler --no-system-dxc-compiler `
    --dir $Output $Deployed
if ($LASTEXITCODE -ne 0) { throw "windeployqt failed" }
if ($Config -eq 'Release') {
    & (Join-Path $PSScriptRoot 'copy-compiler-runtime.ps1') -BuildDir $BuildRoot -OutputDir $Output
}


$offscreenName = if ($Config -eq 'Debug') { 'qoffscreend.dll' } else { 'qoffscreen.dll' }
$Offscreen = Join-Path $QtPrefix "plugins\platforms\$offscreenName"
if (Test-Path $Offscreen) {
    $Platforms = Join-Path $Output "platforms"
    if (-not (Test-Path $Platforms)) { New-Item -ItemType Directory -Path $Platforms | Out-Null }
    Copy-Item -LiteralPath $Offscreen -Destination (Join-Path $Platforms $offscreenName) -Force
}

$vcpkgLine = Get-Content -LiteralPath $cacheFile | Where-Object { $_ -match '^VCPKG_INSTALLED_DIR:[^=]+=' } | Select-Object -First 1
$installed = if ($vcpkgLine) { ($vcpkgLine -split '=', 2)[1] } elseif ($env:VCPKG_ROOT) { Join-Path $env:VCPKG_ROOT "installed" } else { "" }
$OcctRuntime = if ($installed) { Join-Path $installed "x64-windows\bin" } else { "" }
if (-not $OcctRuntime -or -not (Test-Path -LiteralPath (Join-Path $OcctRuntime "TKernel.dll"))) {
    # CMake deploys the linked OCCT runtime next to the compiled executable.
    $BuiltRuntime = Split-Path -Parent $BuiltExe
    if (Test-Path -LiteralPath (Join-Path $BuiltRuntime "TKernel.dll") -PathType Leaf) {
        $OcctRuntime = $BuiltRuntime
    } else {
        # Preserve support for CI installations that put the runtime on PATH.
        $OcctRuntime = $env:PATH.Split(';') | Where-Object {
            $_ -and (Test-Path -LiteralPath (Join-Path $_ "TKernel.dll"))
        } | Select-Object -First 1
    }
}
if ($OcctRuntime -and (Test-Path -LiteralPath $OcctRuntime)) {
    $Collector = Join-Path $PSScriptRoot "collect-runtime-dependencies.cmake"
    cmake "-DKACHACAD_EXECUTABLE=$Deployed" "-DKACHACAD_OUTPUT_DIRECTORY=$Output" `
        "-DKACHACAD_VCPKG_RUNTIME=$OcctRuntime" `
        "-DKACHACAD_QT_RUNTIME=$(Join-Path $QtPrefix 'bin')" -P $Collector
    if ($LASTEXITCODE -ne 0) { throw "Runtime dependency collection failed" }
}

$Samples = Join-Path $Output "samples"
New-Item -ItemType Directory -Path $Samples | Out-Null
& $SampleWriter (Join-Path $Samples "v2-sample.kcd2")
if ($LASTEXITCODE -ne 0) { throw "Sample generation failed" }
& $SampleWriter --railway-nose (Join-Path $Samples "streamlined-railway-nose-1-87.kcd2")
if ($LASTEXITCODE -ne 0) { throw "Railway sample generation failed" }

Copy-Item -LiteralPath (Join-Path $RepoRoot "docs\manual") -Destination (Join-Path $Output "manual") -Recurse -Force
Copy-Item -LiteralPath (Join-Path $RepoRoot "docs\manual.html") -Destination (Join-Path $Output "manual.html") -Force
Copy-Item -LiteralPath (Join-Path $RepoRoot "scripts\OPEN_MANUAL.cmd") -Destination (Join-Path $Output "OPEN_MANUAL.cmd") -Force

$Legal = Join-Path $RepoRoot "legal"
if (-not (Test-Path $Legal)) { throw "License notices are missing: $Legal" }
Copy-Item -LiteralPath $Legal -Destination $Output -Recurse -Force
foreach ($name in @("LICENSE", "COPYRIGHT")) {
    $source = Join-Path $RepoRoot $name
    if (Test-Path $source) { Copy-Item -LiteralPath $source -Destination (Join-Path $Output $name) -Force }
}

function Invoke-Deployed([string[]]$AppArguments) {
    # Explicitly wait for the GUI-subsystem executable and retain its exit code.
    & $PythonExe -c "import subprocess,sys;sys.exit(subprocess.run(sys.argv[1:]).returncode)" $Deployed @AppArguments
    if ($LASTEXITCODE -ne 0) { throw "Deployed command failed: $AppArguments" }
}

$previousEnvironment = @{}
foreach ($key in @('Path', 'QT_PLUGIN_PATH', 'QT_QPA_PLATFORM_PLUGIN_PATH', 'QT_QPA_PLATFORM', 'TEMP', 'TMP', 'TMPDIR', 'KACHACAD_DOCUMENT_CACHE_DIR', 'KACHACAD_SELF_TEST_FIXTURE_DIR')) {
    $previousEnvironment[$key] = [Environment]::GetEnvironmentVariable($key, 'Process')
}
$testRoot = Join-Path (Split-Path $Output -Parent) ("package-runtime-" + [Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $testRoot | Out-Null
$fixtureRoot = Join-Path $testRoot 'test-fixtures'
New-Item -ItemType Directory -Path $fixtureRoot | Out-Null
Copy-Item -LiteralPath (Join-Path $RepoRoot 'examples/railway-nose-acceptance.kcd') -Destination $fixtureRoot
[System.IO.File]::WriteAllText((Join-Path $Output 'qt.conf'), "[Paths]`nPrefix=.`nPlugins=.`n", (New-Object System.Text.UTF8Encoding($false)))
# Collect the deployed entries before the watchdog's UI reports are written.
# Tests that write relative files must also work outside the application directory.
$PayloadPaths = @(Get-ChildItem -LiteralPath $Output | Select-Object -ExpandProperty FullName)
Push-Location -LiteralPath $testRoot
try {
    $env:QT_QPA_PLATFORM = "offscreen"
    $env:QT_PLUGIN_PATH = $Output
    $env:QT_QPA_PLATFORM_PLUGIN_PATH = Join-Path $Output 'platforms'
    $env:Path = "$env:SystemRoot\System32;$env:SystemRoot"
    $env:TEMP = $testRoot
    $env:TMP = $testRoot
    $env:TMPDIR = $testRoot
    $env:KACHACAD_DOCUMENT_CACHE_DIR = Join-Path $testRoot 'document-cache'
    $env:KACHACAD_SELF_TEST_FIXTURE_DIR = $fixtureRoot

    # Exercise the normal event loop on the Windows platform as well as headless tests.
    $startup = Join-Path (Split-Path $Output -Parent) 'desktop-startup-package'
    & $PythonExe (Join-Path $RepoRoot 'scripts/verification/desktop_startup.py') --exe $Deployed --output $startup
    if ($LASTEXITCODE -ne 0) { throw "Normal desktop startup failed" }

    Invoke-Deployed -AppArguments @('--version')
    if ($LASTEXITCODE -ne 0) { throw "Version check failed" }

    $uiReport = Join-Path $Output "ui-results.json"
    Invoke-Deployed -AppArguments @('--self-test', '--self-test-all', '--self-test-report', $uiReport)
    if ($LASTEXITCODE -ne 0) { throw "Self-tests failed" }

    $Opened = Join-Path $testRoot "opened-sample.png"
    Invoke-Deployed -AppArguments @('--open', (Join-Path $Samples 'v2-sample.kcd2'), '--snapshot', $Opened)
    if ($LASTEXITCODE -ne 0) { throw "Sample open failed" }
    if (-not (Test-Path $Opened) -or (Get-Item -LiteralPath $Opened).Length -lt 1024) {
        throw "Opened sample image is missing: $Opened"
    }

    $NoseOpened = Join-Path $testRoot "opened-railway-nose.png"
    Invoke-Deployed -AppArguments @('--open', (Join-Path $Samples 'streamlined-railway-nose-1-87.kcd2'), '--snapshot', $NoseOpened)
    if ($LASTEXITCODE -ne 0) { throw "Railway sample open failed" }
    if (-not (Test-Path $NoseOpened) -or (Get-Item -LiteralPath $NoseOpened).Length -lt 1024) {
        throw "Railway sample image is missing: $NoseOpened"
    }
}
finally {
    Pop-Location
    foreach ($key in $previousEnvironment.Keys) {
        [Environment]::SetEnvironmentVariable($key, $previousEnvironment[$key], 'Process')
    }
}

$Zip = "$Output.zip"
if (Test-Path -LiteralPath $Zip) { throw "Package ZIP already exists: $Zip" }
Compress-Archive -LiteralPath $PayloadPaths -DestinationPath $Zip
Write-Host "Package: $Zip"
