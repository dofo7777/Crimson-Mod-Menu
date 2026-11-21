[CmdletBinding()]
param(
    [switch]$Clean,
    [switch]$SkipTests,
    [string]$MsvcToolchainRoot,
    [string]$CMakePath,
    [string]$NinjaPath
)

$ErrorActionPreference = 'Stop'
$projectRoot = Split-Path -Parent $PSScriptRoot
$workspaceRoot = Split-Path -Parent $projectRoot
$toolchainsBase = if (Test-Path -LiteralPath (Join-Path $projectRoot 'tools\toolchains')) {
    Join-Path $projectRoot 'tools\toolchains'
} else {
    Join-Path $workspaceRoot 'tools\toolchains'
}
if (-not $MsvcToolchainRoot) { $MsvcToolchainRoot = Join-Path $toolchainsBase 'msvc' }
if (-not $CMakePath) { $CMakePath = Join-Path $toolchainsBase 'cmake-pypi-4.4.4-full\cmake\data\bin\cmake.exe' }
if (-not $NinjaPath) { $NinjaPath = Join-Path $toolchainsBase 'ninja-fixed-src\ninja.exe' }
$buildDirectory = Join-Path $projectRoot 'build\msvc-release'

# Keep temporary compiler files under the project build directory.
$customTemp = Join-Path $projectRoot 'build\tmp'
if (-not (Test-Path -LiteralPath $customTemp)) {
    New-Item -ItemType Directory -Path $customTemp -Force | Out-Null
}
$env:TEMP = $customTemp
$env:TMP = $customTemp

if ($Clean -and (Test-Path -LiteralPath $buildDirectory)) {
    Write-Host "Removing previous build directory: $buildDirectory"
    Remove-Item -LiteralPath $buildDirectory -Recurse -Force
}

function Initialize-MsvcEnvironment {
    param([string]$ToolchainRoot)

    $ToolchainRoot = [System.IO.Path]::GetFullPath($ToolchainRoot)
    $msvcRoot = Join-Path $ToolchainRoot 'VC\Tools\MSVC'
    $sdkRoot = Join-Path $ToolchainRoot 'Windows Kits\10'

    $compilerInstall = Get-ChildItem -LiteralPath $msvcRoot -Directory |
        Sort-Object Name -Descending | Select-Object -First 1
    $sdkIncludeRoot = Join-Path $sdkRoot 'Include'
    $sdkInstall = Get-ChildItem -LiteralPath $sdkIncludeRoot -Directory |
        Sort-Object Name -Descending | Select-Object -First 1
    if (-not $compilerInstall -or -not $sdkInstall) {
        throw "Matching MSVC compiler or Windows SDK not found"
    }

    $compilerBin = Join-Path $compilerInstall.FullName 'bin\Hostx64\x64'
    $compilerInclude = Join-Path $compilerInstall.FullName 'include'
    $compilerLibrary = Join-Path $compilerInstall.FullName 'lib\x64'
    $sdkVersion = $sdkInstall.Name
    $sdkBin = Join-Path $sdkRoot "bin\$sdkVersion\x64"
    $sdkInclude = Join-Path $sdkIncludeRoot $sdkVersion
    $sdkLibrary = Join-Path $sdkRoot "Lib\$sdkVersion"

    $env:Path = "$compilerBin;$sdkBin;$(Split-Path -Parent $NinjaPath);$env:Path"
    $env:INCLUDE = @(
        $compilerInclude,
        (Join-Path $sdkInclude 'ucrt'),
        (Join-Path $sdkInclude 'shared'),
        (Join-Path $sdkInclude 'um')
    ) -join ';'
    $env:LIB = @(
        $compilerLibrary,
        (Join-Path $sdkLibrary 'ucrt\x64'),
        (Join-Path $sdkLibrary 'um\x64')
    ) -join ';'

    return @{
        Compiler = (Join-Path $compilerBin 'cl.exe')
        ResourceCompiler = (Join-Path $sdkBin 'rc.exe')
    }
}

$tc = Initialize-MsvcEnvironment -ToolchainRoot $MsvcToolchainRoot

Write-Host "Configuring CMake (Ninja)..."
$cmakeMakeProgram = $NinjaPath.Replace('\', '/')
$cmakeCompiler = $tc.Compiler.Replace('\', '/')
$cmakeRc = $tc.ResourceCompiler.Replace('\', '/')
& $CMakePath -S $projectRoot -B $buildDirectory -G Ninja `
    "-DCMAKE_BUILD_TYPE=Release" `
    "-DCMAKE_MAKE_PROGRAM=$cmakeMakeProgram" `
    "-DCMAKE_C_COMPILER=$cmakeCompiler" `
    "-DCMAKE_CXX_COMPILER=$cmakeCompiler" `
    "-DCMAKE_RC_COMPILER=$cmakeRc"
if ($LASTEXITCODE -ne 0) { throw "CMake configuration failed" }

Write-Host "Building CrimsonModMenu..."
& $CMakePath --build $buildDirectory
if ($LASTEXITCODE -ne 0) { throw "Build failed" }

$binDir = Join-Path $buildDirectory 'bin'
Copy-Item -LiteralPath (Join-Path $binDir 'CrimsonModMenu.asi') -Destination (Join-Path $projectRoot 'build\CrimsonModMenu.asi') -Force
Copy-Item -LiteralPath (Join-Path $binDir 'sample_mod.asi') -Destination (Join-Path $projectRoot 'build\sample_mod.asi') -Force

if (-not $SkipTests) {
    $testExe = Join-Path $binDir 'cmm_unit_tests.exe'
    Write-Host "Running unit tests: $testExe"
    & $testExe
    if ($LASTEXITCODE -ne 0) { throw "Unit tests failed" }
}

Write-Host "Build complete. Output: $(Join-Path $projectRoot 'build\CrimsonModMenu.asi')"
