# 文件用途：一键构建脚本（配置 MSVC 环境 -> CMake 配置 -> Ninja 编译 -> 复制产物 -> 运行单元测试）
# File purpose: one-shot build script (set up MSVC env -> CMake configure -> Ninja build -> copy artifacts -> run unit tests)
[CmdletBinding()]
param(
    [switch]$Clean,             # 删除旧的构建目录后再构建
                                # Remove the previous build directory before building
    [switch]$SkipTests,         # 跳过单元测试
                                # Skip the unit tests
    [string]$MsvcToolchainRoot, # 可覆盖 MSVC 工具链根目录
                                # Optional override for the MSVC toolchain root
    [string]$CMakePath,         # 可覆盖 cmake.exe 路径
                                # Optional override for the cmake.exe path
    [string]$NinjaPath          # 可覆盖 ninja.exe 路径
                                # Optional override for the ninja.exe path
)

$ErrorActionPreference = 'Stop'
# 项目根目录与工作区根目录
# Project root and workspace root
$projectRoot = Split-Path -Parent $PSScriptRoot
$workspaceRoot = Split-Path -Parent $projectRoot
# 工具链基目录：优先项目内 tools\toolchains，否则回退到工作区级目录
# Toolchain base dir: prefer tools\toolchains inside the project, else fall back to the workspace-level one
$toolchainsBase = if (Test-Path -LiteralPath (Join-Path $projectRoot 'tools\toolchains')) {
    Join-Path $projectRoot 'tools\toolchains'
} else {
    Join-Path $workspaceRoot 'tools\toolchains'
}
if (-not $MsvcToolchainRoot) { $MsvcToolchainRoot = Join-Path $toolchainsBase 'msvc' }
if (-not $CMakePath) { $CMakePath = Join-Path $toolchainsBase 'cmake-pypi-4.4.4-full\cmake\data\bin\cmake.exe' }
if (-not $NinjaPath) { $NinjaPath = Join-Path $toolchainsBase 'ninja-fixed-src\ninja.exe' }
# 构建输出目录（CMake 构建树）
# Build output directory (the CMake build tree)
$buildDirectory = Join-Path $projectRoot 'build\msvc-release'

# 将编译器临时文件保留在项目构建目录下
# Keep temporary compiler files under the project build directory.
$customTemp = Join-Path $projectRoot 'build\tmp'
if (-not (Test-Path -LiteralPath $customTemp)) {
    New-Item -ItemType Directory -Path $customTemp -Force | Out-Null
}
$env:TEMP = $customTemp
$env:TMP = $customTemp

# -Clean：删除旧构建目录
# -Clean: remove the previous build directory
if ($Clean -and (Test-Path -LiteralPath $buildDirectory)) {
    Write-Host "Removing previous build directory: $buildDirectory"
    Remove-Item -LiteralPath $buildDirectory -Recurse -Force
}

# 初始化 MSVC 编译环境：定位最新版编译器与 Windows SDK，并设置 PATH/INCLUDE/LIB
# Initialize the MSVC build environment: locate the newest compiler and Windows SDK, then set PATH/INCLUDE/LIB
function Initialize-MsvcEnvironment {
    param([string]$ToolchainRoot)

    $ToolchainRoot = [System.IO.Path]::GetFullPath($ToolchainRoot)
    $msvcRoot = Join-Path $ToolchainRoot 'VC\Tools\MSVC'
    $sdkRoot = Join-Path $ToolchainRoot 'Windows Kits\10'

    # 按名称降序取第一个，即最新安装的编译器版本
    # Sort descending and take the first, i.e. the newest installed compiler version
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

    # 将编译器、SDK、Ninja 所在目录插入 PATH 前部
    # Prepend compiler, SDK and Ninja directories to PATH
    $env:Path = "$compilerBin;$sdkBin;$(Split-Path -Parent $NinjaPath);$env:Path"
    # 头文件搜索路径：编译器头文件、UCRT、共享、Windows API 和用于 COM 资源缓存的 WRL
    # Include search path: compiler headers, UCRT, shared, WinAPI and WRL for COM resource caches
    $env:INCLUDE = @(
        $compilerInclude,
        (Join-Path $sdkInclude 'ucrt'),
        (Join-Path $sdkInclude 'shared'),
        (Join-Path $sdkInclude 'um'),
        (Join-Path $sdkInclude 'winrt')
    ) -join ';'
    # 库搜索路径：编译器库 + UCRT x64 + Windows 用户态库 x64
    # Library search path: compiler libs + UCRT x64 + Windows user-mode libs x64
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

# 执行环境初始化，拿到 cl.exe 与 rc.exe 路径
# Run environment setup and get cl.exe / rc.exe paths
$tc = Initialize-MsvcEnvironment -ToolchainRoot $MsvcToolchainRoot

# 自动生成编译期嵌入头文件（配置模板与许可证清单，对齐 CrimsonRoute）
# Auto-generate compile-time embedded headers (config template & license manifest, aligned with CrimsonRoute)
$generatedDir = Join-Path $projectRoot 'generated'
if (-not (Test-Path -LiteralPath $generatedDir)) {
    New-Item -ItemType Directory -Path $generatedDir -Force | Out-Null
}
$configIni = Join-Path $projectRoot 'config\CrimsonModMenu.ini'
$genConfigHeader = Join-Path $generatedDir 'cmm_default_config.h'
$genConfigScript = Join-Path $projectRoot 'scripts\generate-default-config.ps1'
Write-Host "Generating default config header: $genConfigHeader"
& powershell -ExecutionPolicy Bypass -File $genConfigScript -InputPath $configIni -OutputPath $genConfigHeader

$licenseTxt = Join-Path $projectRoot 'Licenses.txt'
$genLicenseHeader = Join-Path $generatedDir 'cmm_licenses.h'
$genLicenseScript = Join-Path $projectRoot 'scripts\generate-license-header.ps1'
Write-Host "Generating licenses header: $genLicenseHeader"
& powershell -ExecutionPolicy Bypass -File $genLicenseScript -InputPath $licenseTxt -OutputPath $genLicenseHeader

Write-Host "Configuring CMake (Ninja)..."
# CMake 传参要求正斜杠路径
# CMake expects forward-slash paths in its arguments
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

# 把编译产物复制到项目 build 根目录，方便游戏加载
# Copy build artifacts to the project build root for easy game loading
$binDir = Join-Path $buildDirectory 'bin'
Copy-Item -LiteralPath (Join-Path $binDir 'CrimsonModMenu.asi') -Destination (Join-Path $projectRoot 'build\CrimsonModMenu.asi') -Force
Copy-Item -LiteralPath (Join-Path $binDir 'sample_mod.asi') -Destination (Join-Path $projectRoot 'build\sample_mod.asi') -Force

# 默认运行单元测试（可用 -SkipTests 跳过）
# Run unit tests unless -SkipTests is given
if (-not $SkipTests) {
    $testExe = Join-Path $binDir 'cmm_unit_tests.exe'
    Write-Host "Running unit tests: $testExe"
    & $testExe
    if ($LASTEXITCODE -ne 0) { throw "Unit tests failed" }
}

Write-Host "Build complete. Output: $(Join-Path $projectRoot 'build\CrimsonModMenu.asi')"
