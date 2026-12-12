cmake_minimum_required(VERSION 3.22)
project(vegetation_studio VERSION 0.1.1 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
find_package(NaneTools CONFIG REQUIRED)
find_package(NaneUiKit 1 CONFIG QUIET HINTS "${CMAKE_CURRENT_SOURCE_DIR}/../nane-ui-kit" "${NaneTools_DIR}/../ui-kit")
if(NOT NaneUiKit_FOUND)
    include(FetchContent)
    if(POLICY CMP0135)
        cmake_policy(SET CMP0135 NEW)
    endif()
    # Nane UI Kit 1.0.0 for standalone checkouts and older SDKs.
    FetchContent_Declare(nane_ui_kit
        URL https://codeload.github.com/nan-engine/nane-ui-kit/tar.gz/81d5276d1709fe277480b0b9f2d7f3b3a03c6ed8
        URL_HASH SHA256=689392c0d490d5bedfa09cad7359563f18cd2f0a07c98a43bd1d985af4c77575)
    FetchContent_MakeAvailable(nane_ui_kit)
    set(NaneUiKit_DIR "${nane_ui_kit_SOURCE_DIR}")
    find_package(NaneUiKit 1 CONFIG REQUIRED NO_DEFAULT_PATH)
endif()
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
target_link_libraries(nane_vegetation_studio PRIVATE nane::ui_kit vegetation_studio_authoring nane::studio)
# A newer local kit must take precedence over any compatibility headers in the SDK.
target_include_directories(nane_vegetation_studio BEFORE PRIVATE "${NaneUiKit_DIR}/include")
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
