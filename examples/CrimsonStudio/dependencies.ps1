$ErrorActionPreference = 'Stop'

# 依赖只下载到忽略目录，固定提交或摘要后再进入构建。
# Keep dependencies in the ignored folder and check pinned revisions or digests before building.
function Get-SourceTree([string]$Repo, [string]$Commit, [string]$Target) {
    if (!(Test-Path "$Target/.git")) {
        git init -q $Target
        if ($LASTEXITCODE) { throw "Cannot prepare $Target" }
        git -C $Target fetch -q --depth=1 $Repo $Commit
        if ($LASTEXITCODE) { throw "Cannot download $Repo" }
        git -C $Target checkout -q --detach FETCH_HEAD
        if ($LASTEXITCODE) { throw "Cannot check out $Commit" }
    }
    if ((git -C $Target rev-parse HEAD) -ne $Commit) {
        throw "Unexpected dependency version in $Target"
    }
}

Get-SourceTree https://github.com/google/libultrahdr e5f5a022fe96fc4dc2ee35c19f733a50df807abe deps/ultrahdr
Get-SourceTree https://github.com/libjpeg-turbo/libjpeg-turbo 9217719d3a58633923b096af4c1d50d304768a64 deps/jpeg
Get-SourceTree https://github.com/leadedge/Spout2 2bd42d21cd1825b2fd61224d914c555e59545ab5 deps/spout

if (!(Test-Path deps/world/freecam.cpp) -or !(Test-Path deps/world/environment.cpp) -or !(Test-Path deps/world/guard.h)) {
    Get-SourceTree https://github.com/Moon-yungg/crimson-desert-world-builder 0bdb7a1ece725f4b07b47411fba82507fe901577 deps/world-src
    New-Item -ItemType Directory -Force deps/world | Out-Null
    foreach ($file in 'LICENSE', 'THIRD_PARTY_NOTICES.md', 'asi/freecam/freecam.cpp', 'asi/cdmodkit/environment.cpp', 'asi/cdmodkit/guard.h') {
        Copy-Item -LiteralPath "deps/world-src/$file" -Destination deps/world
    }
}

if (!(Test-Path deps/json.hpp)) {
    $url = 'https://raw.githubusercontent.com/nlohmann/json/v3.11.3/single_include/nlohmann/json.hpp'
    Invoke-WebRequest -UseBasicParsing $url -OutFile deps/json.hpp
}
$expected = '9BEA4C8066EF4A1C206B2BE5A36302F8926F7FDC6087AF5D20B417D0CF103EA6'
if ((Get-FileHash deps/json.hpp).Hash -ne $expected) { throw 'Unexpected JSON header' }

# 共享媒体库和头文件使用同一份经过摘要验证的构建。
# Use one digest-verified shared build for both headers and runtime libraries.
if (!(Test-Path -LiteralPath deps/media9/include/libavcodec/avcodec.h)) {
    $url = 'https://github.com/FFmpeg-Builds/FFmpeg-Builds/releases/download/autobuild-2027-01-01-12-40/ffmpeg-n9.1-71-g6642cd76fc-win64-lgpl-shared-9.1.zip'
    $hash = 'acead485c36f4b4835981f8c93181ee6350027a7d18563e92fc76e8de64ff3f7'
    if (!(Test-Path -LiteralPath deps/media9.zip)) {
        & curl.exe -fLsS --retry 2 $url -o deps/media9.zip
        if ($LASTEXITCODE) { throw "Media download failed" }
    }
    if ((Get-FileHash -LiteralPath deps/media9.zip).Hash -ne $hash) { throw "Invalid media archive" }
    New-Item -ItemType Directory -Force deps/media9 | Out-Null
    & tar.exe -xf deps/media9.zip -C deps/media9 --strip-components=1
    if ($LASTEXITCODE) { throw "Media extraction failed" }
}
$media = 'build/CrimsonStudio/media'
New-Item -ItemType Directory -Force $media | Out-Null
foreach ($lib in 'avcodec-63.dll','avformat-63.dll','avutil-61.dll','swresample-7.dll') {
    Copy-Item -LiteralPath "deps/media9/bin/$lib" -Destination $media -Force
}
Copy-Item -LiteralPath deps/media9/LICENSE.txt -Destination $media -Force
