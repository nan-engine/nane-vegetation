cmake_minimum_required(VERSION 3.22)
project(vegetation_studio VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
find_package(NaneTools CONFIG REQUIRED)
include(CTest)

add_library(vegetation_studio_authoring STATIC
    src/vegetation_generator.cpp
    src/vegetation_surface_picker.cpp
)
target_include_directories(vegetation_studio_authoring PUBLIC src)
target_link_libraries(vegetation_studio_authoring PUBLIC nane::engine PRIVATE nane_stb)
nane_apply_cxx_warning_flags(vegetation_studio_authoring)

add_executable(nane_vegetation_studio
    src/vegetation_studio_application.cpp
    src/vegetation_studio_main.cpp
    src/vegetation_studio_mcp.cpp
    resources/nane_vegetation_studio.rc
)
target_link_libraries(nane_vegetation_studio PRIVATE vegetation_studio_authoring nane::studio)
nane_configure_host(nane_vegetation_studio)

add_custom_target(vegetation_studio_assets
    COMMAND "${CMAKE_COMMAND}" -E copy_directory
        "${CMAKE_CURRENT_SOURCE_DIR}/assets" "${CMAKE_BINARY_DIR}/bin/vegetation_studio"
    VERBATIM)
add_dependencies(nane_vegetation_studio vegetation_studio_assets nane_runtime_assets)

if(BUILD_TESTING)
    add_executable(nane_vegetation_studio_tests tests/vegetation_studio_tests.cpp)
    target_link_libraries(nane_vegetation_studio_tests PRIVATE vegetation_studio_authoring meshoptimizer shell32)
    set_target_properties(nane_vegetation_studio_tests PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
    nane_apply_cxx_warning_flags(nane_vegetation_studio_tests)
    add_dependencies(nane_vegetation_studio_tests nane_vegetation_studio)
    add_test(NAME nane_vegetation_studio_tests COMMAND nane_vegetation_studio_tests)
endif()
