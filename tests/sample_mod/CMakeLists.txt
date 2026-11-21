add_library(sample_mod SHARED
    sample_mod.cpp
)

target_include_directories(sample_mod PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)

set_target_properties(sample_mod PROPERTIES
    PREFIX ""
    SUFFIX ".asi"
    OUTPUT_NAME "sample_mod"
)
