# 文件用途：示例模组（sample_mod.asi）的构建配置
# File purpose: build configuration for the sample mod (sample_mod.asi)
add_library(sample_mod SHARED
    sample_mod.cpp
)

# 只需公开头文件目录（模组 SDK 接口）
# Only the public include directory (mod SDK interface) is needed
target_include_directories(sample_mod PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)

# 链接 Direct2D 库用于自绘叠加层
# Link Direct2D library for custom overlay rendering
target_link_libraries(sample_mod PRIVATE
    d2d1
)

# 输出文件名为 sample_mod.asi（无 lib 前缀、.asi 后缀）
# Output file name sample_mod.asi (no lib prefix, .asi suffix)
set_target_properties(sample_mod PROPERTIES
    PREFIX ""
    SUFFIX ".asi"
    OUTPUT_NAME "sample_mod"
)
