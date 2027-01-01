param([Parameter(Mandatory)][string]$Image, [string]$Language = 'zho-cn', [string]$GameRoot = '')
$ErrorActionPreference = 'Stop'
$source = (Resolve-Path -LiteralPath $Image).Path
$root = (Resolve-Path "$PSScriptRoot/../..").Path
$tools = (Resolve-Path "$root/../tools/toolchains").Path
$NinjaPath = Join-Path $tools 'ninja-fixed-src/ninja.exe'
$init = Get-Content "$root/scripts/build.ps1" -Raw
$i = $init.IndexOf('function Initialize-MsvcEnvironment')
Invoke-Expression $init.Substring($i, $init.IndexOf('$tc = Initialize-MsvcEnvironment') - $i)
$tc = Initialize-MsvcEnvironment "$tools/msvc"
$env:STUDIO_LANG = $Language
$env:STUDIO_ROOT = $GameRoot
Push-Location "$root/build/msvc-release"
try {
    # 从离线测试目标复用同一组编译选项、宿主对象和字体库，单独链接渲染工具。
    # Link a separate renderer using the offline test flags, host objects and text libraries.
    $lines = [IO.File]::ReadAllLines((Resolve-Path build.ninja))
    $unit = ($lines | Select-String 'build .*test_render_performance.cpp.obj:' | Select-Object -First 1).LineNumber
    $link = ($lines | Select-String '^build bin.*cmm_unit_tests.exe:' | Select-Object -First 1).LineNumber
    if (!$unit -or !$link) { throw 'Build the host tests first' }
    $flags = ($lines[($unit+1)..($unit+3)] -replace '^.*? = ', '') -join ' '
    $objects = ($lines[$link-1].Split('|')[0].Trim().Split(' ') | Select-Object -Skip 3 | Where-Object { $_ -notmatch 'test_[a-z_]+.cpp.obj' }) -join ' '
    $libs = $lines[$link+3] -replace '^.*? = ', ''
    $out = "$PSScriptRoot/build"
    $flags = $flags.Replace('/O2', '/Od').Replace('/DWIN32_LEAN_AND_MEAN', '')
    $flags += ' /DSTUDIO_OFFLINE /I../../examples/CrimsonStudio/deps/ultrahdr /DSPOUT_BUILD_STATIC /I../../tests/unit_tests /I../../examples/CrimsonStudio/deps/media9/include /I../../examples/CrimsonStudio/deps/spout/SPOUTSDK/SpoutDirectX/SpoutDX'
    $flags += ' /Fo../../examples/CrimsonStudio/build/render.obj /Fe../../examples/CrimsonStudio/build/render.exe ../../examples/CrimsonStudio/render.cpp'
    $flags += ' /link /STACK:16777216 /INCREMENTAL:NO /SUBSYSTEM:CONSOLE ' + $objects + ' ' + $libs
    $flags += ' ../../examples/CrimsonStudio/build/studio_deps.lib ../../examples/CrimsonStudio/build/studio_hdr.lib ../../examples/CrimsonStudio/build/jpeg/jpeg-static.lib mfplat.lib mfreadwrite.lib mfuuid.lib mf.lib propsys.lib runtimeobject.lib avrt.lib windowscodecs.lib'
    $flags += ' /LIBPATH:../../examples/CrimsonStudio/build/imports9 avcodec.lib avformat.lib avutil.lib delayimp.lib /DELAYLOAD:avcodec-63.dll /DELAYLOAD:avformat-63.dll /DELAYLOAD:avutil-61.dll'
    [IO.File]::WriteAllText("$out/render.rsp", $flags)
    & cl.exe /nologo "@$out/render.rsp"
    if ($LASTEXITCODE) { throw 'Render build failed' }
    & "$out/render.exe" $source $out
    if ($LASTEXITCODE) { throw "Render failed ($LASTEXITCODE)" }
} finally {
    Pop-Location
}
