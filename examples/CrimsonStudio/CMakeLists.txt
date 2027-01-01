cmake_minimum_required(VERSION 3.20)
project(CrimsonStudio LANGUAGES C CXX ASM_MASM)
set(CMAKE_CXX_STANDARD 20)
string(REPLACE "/EHsc" "/EHa" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
set(S deps/spout/SPOUTSDK)
set(M ../../minhook)
set(U deps/ultrahdr)
set(IO ${U}/third_party/image_io)
file(GLOB HDR_SOURCES ${U}/lib/src/*.cpp ${IO}/src/*/*.cc)
add_library(studio_hdr STATIC ${HDR_SOURCES})
target_include_directories(studio_hdr PUBLIC ${U} PRIVATE ${U}/lib/include ${IO}/includes
    ${IO}/src/modp_b64 ${IO}/src/modp_b64/modp_b64 deps/jpeg/src build/jpeg)
target_compile_definitions(studio_hdr PRIVATE UHDR_WRITE_ISO UHDR_WRITE_XMP NOMINMAX _CRT_SECURE_NO_WARNINGS)
target_compile_options(studio_hdr PRIVATE /wd4244 /wd4267 /wd4305 /wd4838 /wd26812 /utf-8)
target_link_libraries(studio_hdr PUBLIC "${CMAKE_CURRENT_BINARY_DIR}/jpeg/jpeg-static.lib")
add_library(studio_deps STATIC
    ${M}/src/buffer.c ${M}/src/hook.c ${M}/src/trampoline.c ${M}/src/hde/hde64.c
    ${S}/SpoutDirectX/SpoutDX/SpoutDX.cpp ${S}/SpoutGL/SpoutCopy.cpp
    ${S}/SpoutGL/SpoutDirectX.cpp ${S}/SpoutGL/SpoutFrameCount.cpp
    ${S}/SpoutGL/SpoutSenderNames.cpp ${S}/SpoutGL/SpoutSharedMemory.cpp ${S}/SpoutGL/SpoutUtils.cpp)
target_compile_definitions(studio_deps PUBLIC SPOUT_BUILD_STATIC _CRT_SECURE_NO_WARNINGS)
target_include_directories(studio_deps PUBLIC ${M}/include ${S}/SpoutDirectX/SpoutDX ../../include)
target_link_libraries(studio_deps PUBLIC
    d3d11 d3d12 dxgi dxguid d3dcompiler windowscodecs winmm version shlwapi
    mfplat mfreadwrite mfuuid mf ole32 propsys runtimeobject avrt)

function(studio target)
    target_include_directories(${target} PRIVATE deps/media9/include)
    target_link_directories(${target} PRIVATE build/imports9)
    target_link_libraries(${target} PRIVATE studio_deps studio_hdr avformat avcodec avutil delayimp)
    target_link_options(${target} PRIVATE /DELAYLOAD:avcodec-63.dll /DELAYLOAD:avformat-63.dll /DELAYLOAD:avutil-61.dll)
    target_compile_definitions(${target} PRIVATE NOMINMAX)
    target_compile_options(${target} PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/utf-8>)
endfunction()
add_library(CrimsonStudio SHARED studio.cpp step.asm)
studio(CrimsonStudio)
set_target_properties(CrimsonStudio PROPERTIES SUFFIX ".asi")
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/test.cpp")
    add_executable(studio_test test.cpp step.asm)
    target_compile_definitions(studio_test PRIVATE STUDIO_OFFLINE)
    studio(studio_test)
endif()