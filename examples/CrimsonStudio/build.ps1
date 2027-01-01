$ErrorActionPreference = 'Stop'
Push-Location $PSScriptRoot
try {
    & ./dependencies.ps1
    $root = (Resolve-Path ../..).Path
    $tools = (Resolve-Path ../../../tools/toolchains).Path
    $NinjaPath = Join-Path $tools 'ninja-fixed-src/ninja.exe'
    $cmake = Join-Path $tools 'cmake-pypi-4.4.4-full/cmake/data/bin/cmake.exe'
    $init = Get-Content "$root/scripts/build.ps1" -Raw
    $i = $init.IndexOf('function Initialize-MsvcEnvironment')
    Invoke-Expression $init.Substring($i,$init.IndexOf('$tc = Initialize-MsvcEnvironment')-$i)
    $tc = Initialize-MsvcEnvironment "$tools/msvc"
    New-Item -ItemType Directory -Force build | Out-Null
    # 静态链接 JPEG 编码器，普通照片与增益图都不需要额外的运行库。
    # Link JPEG statically so the base image and gain map require no extra runtime.
    & $cmake -G Ninja -S deps/jpeg -B build/jpeg -DCMAKE_BUILD_TYPE=Release "-DCMAKE_MAKE_PROGRAM=$NinjaPath" -DENABLE_SHARED=OFF -DENABLE_STATIC=ON -DWITH_TURBOJPEG=OFF -DWITH_TOOLS=OFF -DWITH_TESTS=OFF -DWITH_SIMD=OFF -DWITH_CRT_DLL=ON
    if ($LASTEXITCODE) { throw 'JPEG configure failed' }
    & $cmake --build build/jpeg --target jpeg-static --parallel 5
    if ($LASTEXITCODE) { throw 'JPEG build failed' }
    # 用 MSVC 生成延迟加载所需的导入库，让媒体库留在模组目录中。
    # Generate delay compatible imports with MSVC to keep the media DLLs local to Studio.
    New-Item -ItemType Directory -Force build/imports9 | Out-Null
    foreach ($dll in 'avcodec-63','avformat-63','avutil-61') {
        $name = $dll.Split('-')[0]
        $def = "deps/media9/lib/$dll.def"
        $lib = "build/imports9/$name.lib"
        if (!(Test-Path $lib) -or (Get-Item $def).LastWriteTime -gt (Get-Item $lib).LastWriteTime) {
            & lib.exe /nologo /machine:X64 "/def:$def" "/name:$dll.dll" "/out:$lib"
            if ($LASTEXITCODE) { throw "Cannot create $name imports" }
        }
    }
    $cam = Get-Content deps/world/freecam.cpp -Raw
    function Select-CameraCode([string]$from, [string]$until) {
        $start = $cam.IndexOf($from)
        return $cam.Substring($start,$cam.IndexOf($until,$start)-$start)
    }
    $src = (Select-CameraCode 'static bool ReadBytes' '// ---- settings')+(Select-CameraCode 'static float g_pos' 'static void Step()')
    $src = $src.Replace('static volatile bool g_init', 'static bool g_init').Replace('static void Basis(', 'static void BaseAxes(float g_yaw, float g_pitch, ')
    # 直接解码相机调用目标，避免对变换函数的整个序言另做一次特征扫描。
    # Resolve the transform from the camera call instead of scanning its full prologue separately.
    $src = $src -replace 'const uintptr_t sxf = FindPattern\([^;]+;', ''
    $src = $src.Replace('n4 = 0, ', '').Replace('n4 != 1 || ', '').Replace('setWorldTransform %d, ', '').Replace('n3, n4, n5', 'n3, n5')
    $src = $src -replace '(?s)static uintptr_t FindPattern\(.*?static uintptr_t FindVtableBySlots', 'static uintptr_t FindPattern(const char* pat, int* count) { auto hits = scanCode(ParsePattern(pat), 2); *count = int(hits.size()); return hits.empty() ? 0 : hits.front(); } static uintptr_t FindVtableBySlots'
    $src = $src.Replace('if (target != sxf)', 'const uintptr_t sxf = target; if (!isFunctionStart(sxf))')
    function Write-StudioSource($file, $value) {
        if (!(Test-Path $file) -or (Get-Content $file -Raw) -ne $value) {
            Set-Content $file $value -Encoding UTF8 -NoNewline
        }
    }
    $src = $src.Replace('FindVtableBySlots(f1, f2)', 'FindVtableBySlots(tableAddress(f1), tableAddress(f2))')
    Write-StudioSource build/camera.inc $src
    $envCode = Get-Content deps/world/environment.cpp -Raw
    # 在固定版本的上游解析器内接入间接节点布局，继续校验天气更新函数的调用关系。
    # Extend the pinned resolver for indirect nodes and retain the weather tick call checks.
    $envCode = $envCode.Replace('static bool ResolveRainGetter() {', '#include "../environment.inc"' + [Environment]::NewLine + 'static bool ResolveRainGetter() { if (resolveIndirectRain()) return true;')
    $envCode = $envCode.Replace('if (!MatchesAt(fn, kNodeGetterShape))', 'if (g_weatherNodeContainer == 0x38 && MatchesAt(fn, indirectSnow)) return 0x16C; if (!MatchesAt(fn, kNodeGetterShape))')
    $envCode = $envCode -replace '(?s)static std::vector<uintptr_t> ScanAll\(.*?static uintptr_t ScanUnique', 'static std::vector<uintptr_t> ScanAll(const char* pattern, size_t cap = 32) { return scanCode(ParsePattern(pattern), cap); } static uintptr_t ScanUnique'
    # 合成器也改用间接开关，仍然要求唯一调用者和匹配的函数序言。
    # The compositor uses the indirect switch too. Keep unique caller and prologue checks.
    $indirect = '48 8B C4 C5 FA 11 48 10 48 89 48 08 55 53 56 57 41 54 41 55 41 56 41 57 48 8D A8 ?? ?? FF FF 48 81 EC ?? ?? 00 00 C5 F8 29 70 A8 C5 F8 29 78 98 C5 78 29 40 88 C5 78 29 88 ?? ?? FF FF 48 8B F1 48 8B 41 30 80 78 29 00 0F 85'
    $prefix = 'static const char* compositorPatterns[] = {'
    $envCode = $envCode.Replace($prefix, $prefix + '"' + $indirect + '" , ')
    Write-StudioSource build/weather.inc $envCode.Substring($envCode.IndexOf('namespace core {'))
    & $cmake -G Ninja -S . -B build -DCMAKE_BUILD_TYPE=Release "-DCMAKE_MAKE_PROGRAM=$NinjaPath"
    if ($LASTEXITCODE) { throw 'Configure failed' }
    & $cmake --build build --parallel 5
    if ($LASTEXITCODE) { throw 'Studio build failed' }
    if (Test-Path build/studio_test.exe) {
        & ./build/studio_test.exe
        if ($LASTEXITCODE) { throw 'Studio tests failed' }
    }
} finally { Pop-Location }