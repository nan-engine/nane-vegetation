cmake_minimum_required(VERSION 3.22)
project(vegetation_studio VERSION 0.1.2 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
find_package(NaneTools CONFIG REQUIRED)
if(NOT EXISTS "${NaneTools_DIR}/../include/nane_vegetation.h")
    message(FATAL_ERROR "Vegetation Studio requires NaneTools 0.1.8 or newer")
endif()

# Preview uses the same released providers as projects, independently of any
# open project's untrusted code or settings. Allow a verified offline ZIP.
set(NANE_SCATTER_PACKAGE "" CACHE FILEPATH "Local Nane Scatter 1.0.0 release ZIP")
set(scatter_sha 01823546354936ae182270f9de5b8cc29997bb01f3048748b57ca62cd3759b04)
if(NOT NANE_SCATTER_PACKAGE)
    set(NANE_SCATTER_PACKAGE "${CMAKE_BINARY_DIR}/scatter-1.0.0.zip")
    file(DOWNLOAD
        "https://github.com/nan-engine/nane-plugin-scatter/releases/download/1.0.0/nane-plugin-scatter-1.0.0-windows-x64.zip"
        "${NANE_SCATTER_PACKAGE}" EXPECTED_HASH "SHA256=${scatter_sha}" TLS_VERIFY ON)
endif()
file(SHA256 "${NANE_SCATTER_PACKAGE}" actual)
if(NOT actual STREQUAL scatter_sha)
    message(FATAL_ERROR "Wrong Scatter package checksum")
endif()
set(preview "${CMAKE_BINARY_DIR}/preview-providers")
file(ARCHIVE_EXTRACT INPUT "${NANE_SCATTER_PACKAGE}" DESTINATION "${preview}")
file(READ "${preview}/nane.plugins.json" graph)
string(JSON graph SET "${graph}" packages scatter enabled true)
file(WRITE "${preview}/nane.plugins.json" "${graph}\n")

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
    COMMAND "${CMAKE_COMMAND}" -E copy_directory "${preview}" "${CMAKE_BINARY_DIR}/bin/preview-providers"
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
