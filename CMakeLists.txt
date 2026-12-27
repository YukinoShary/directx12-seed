# Project Info

cmake_minimum_required(VERSION 3.6 FATAL_ERROR)
cmake_policy(VERSION 3.6)
project(DirectX12Seed
        VERSION 1.0.0.0
        LANGUAGES C CXX
)

# =============================================================

# CMake Settings

set_property(GLOBAL PROPERTY USE_FOLDERS ON)
set(CMAKE_SUPPRESS_REGENERATION true)
set(DCMAKE_GENERATOR_PLATFORM "x64")
set(CMAKE_CXX_STANDARD 14)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
SET(EXECUTABLE_OUTPUT_PATH ${PROJECT_SOURCE_DIR}/bin)
SET(CMAKE_RUNTIME_OUTPUT_DIRECTORY_DEBUG ${CMAKE_BINARY_DIR}/bin)
SET(CMAKE_RUNTIME_OUTPUT_DIRECTORY_RELEASE ${CMAKE_BINARY_DIR}/bin)
SET(CMAKE_LIBRARY_OUTPUT_DIRECTORY_DEBUG ${CMAKE_BINARY_DIR}/bin)
SET(CMAKE_LIBRARY_OUTPUT_DIRECTORY_RELEASE ${CMAKE_BINARY_DIR}/bin)
SET(CMAKE_ARCHIVE_OUTPUT_DIRECTORY_DEBUG ${CMAKE_BINARY_DIR}/bin)
SET(CMAKE_ARCHIVE_OUTPUT_DIRECTORY_RELEASE ${CMAKE_BINARY_DIR}/bin)
if(NOT CMAKE_DEBUG_POSTFIX)
  set(CMAKE_DEBUG_POSTFIX d)
endif()

# =============================================================

# Options

set(XGFX_API DIRECTX12 CACHE STRING "Which graphics API to use, defaults to AUTO, can be NOOP, VULKAN, OPENGL, DIRECTX12, or METAL.")
set_property(
    CACHE
    XGFX_API PROPERTY
    STRINGS DIRECTX12
)

# =============================================================

# Dependencies

# CrossWindow
message(STATUS "Installing crosswindow via submodule")
add_subdirectory(external/crosswindow)
set_property(TARGET CrossWindow PROPERTY FOLDER "Dependencies")

# CrossWindow-Graphics
message(STATUS "Installing crosswindow-graphics via submodule")
add_subdirectory(external/crosswindow-graphics)

# GLM
message(STATUS "Installing glm via submodule")
set(BUILD_STATIC_LIBS ON)
add_subdirectory(external/glm/glm)
set_property(TARGET glm_static PROPERTY FOLDER "Dependencies")

# DirectXTK12
message(STATUS "Installing DirectXTK12 via submodule")
add_subdirectory(external/DirectXTK12)
set_property(TARGET DirectXTK12 PROPERTY FOLDER "Dependencies")

# =============================================================

# Sources

file(GLOB_RECURSE FILE_SOURCES CONFIGURE_DEPENDS RELATIVE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/*.h
)

# The HLSL shaders are not compiled by the C++ toolchain (the ray tracing ones are
# built by dxc below, the rest are compiled at runtime). They are still listed as
# sources with HEADER_FILE_ONLY so they show up in the solution explorer.
file(GLOB_RECURSE SHADER_SOURCES CONFIGURE_DEPENDS RELATIVE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/*.hlsl
)
if(SHADER_SOURCES)
    set_source_files_properties(${SHADER_SOURCES} PROPERTIES HEADER_FILE_ONLY TRUE)
    list(APPEND FILE_SOURCES ${SHADER_SOURCES})
endif()

# Solution Filters
foreach(source IN LISTS FILE_SOURCES)
    get_filename_component(source_path "${source}" PATH)
    string(REPLACE "/" "\\" source_path_msvc "${source_path}")
    if(source_path_msvc MATCHES "^shaders")
        source_group("Shaders" FILES "${source}")
    else()
        string(REPLACE "src" "" source_path_final "${source_path_msvc}")
        source_group("${source_path_final}" FILES "${source}")
    endif()
endforeach()

# =============================================================

# Finalize App

# =============================================================
# Ray tracing shader library (DXIL, compiled by dxc at build time)

set(DXC_CANDIDATES
    "C:/Program Files (x86)/Windows Kits/10/bin/10.0.26100.0/x64/dxc.exe")
file(GLOB DXC_GLOBS "C:/Program Files (x86)/Windows Kits/10/bin/10.0.*/x64/dxc.exe")
list(APPEND DXC_CANDIDATES ${DXC_GLOBS})
foreach(candidate ${DXC_CANDIDATES})
    if(EXISTS "${candidate}")
        set(DXC_EXE "${candidate}")
        break()
    endif()
endforeach()

if(DXC_EXE)
    message(STATUS "Using dxc for the ray tracing library: ${DXC_EXE}")
    add_custom_command(
        OUTPUT ${CMAKE_CURRENT_SOURCE_DIR}/shaders/rt_shadow.dxil
        # lib_6_5 because the any-hit shader uses GeometryIndex(), which the lib_6_3
        # validator rejects.
        COMMAND "${DXC_EXE}" -T lib_6_5 -Fo ${CMAKE_CURRENT_SOURCE_DIR}/shaders/rt_shadow.dxil
                ${CMAKE_CURRENT_SOURCE_DIR}/shaders/rt_shadow.hlsl
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/shaders/rt_shadow.hlsl
        COMMENT "Compiling the ray tracing shader library (lib_6_3)")
    add_custom_command(
        OUTPUT ${CMAKE_CURRENT_SOURCE_DIR}/shaders/rt_ao_gi.dxil
        COMMAND "${DXC_EXE}" -T lib_6_5 -Fo ${CMAKE_CURRENT_SOURCE_DIR}/shaders/rt_ao_gi.dxil
                ${CMAKE_CURRENT_SOURCE_DIR}/shaders/rt_ao_gi.hlsl
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/shaders/rt_ao_gi.hlsl
        COMMENT "Compiling the AO/GI ray tracing shader library (lib_6_5)")
    add_custom_target(raytracing_shaders DEPENDS
        ${CMAKE_CURRENT_SOURCE_DIR}/shaders/rt_shadow.dxil
        ${CMAKE_CURRENT_SOURCE_DIR}/shaders/rt_ao_gi.dxil)
else()
    message(WARNING "dxc.exe not found: ray tracing shaders will not be compiled")
endif()

# =============================================================
xwin_add_executable(
    ${PROJECT_NAME}
    "${FILE_SOURCES}"
)

# =============================================================

# Finish Dependencies

target_link_libraries(
    ${PROJECT_NAME}
    CrossWindowGraphics
    CrossWindow
    glm_static
    DirectXTK12
)

target_include_directories(
  ${PROJECT_NAME}
  PUBLIC external/glm
  PUBLIC external/DirectXTK12/Inc
)

add_dependencies(
    ${PROJECT_NAME}
    CrossWindowGraphics
    CrossWindow
    glm_static
    DirectXTK12
)

target_compile_definitions(
  ${PROJECT_NAME} 
  PUBLIC XGFX_${XGFX_API}=1
)

# =============================================================

# Finish Settings

# Change output dir to bin
set_target_properties(${PROJECT_NAME} PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin
)
# Change working directory to top dir to access `assets/shaders/` folder
set_property(TARGET ${PROJECT_NAME} PROPERTY VS_DEBUGGER_WORKING_DIRECTORY ${CMAKE_BINARY_DIR}/..)
set_property(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR} PROPERTY VS_STARTUP_PROJECT ${PROJECT_NAME})
if(TARGET raytracing_shaders)
    add_dependencies(${PROJECT_NAME} raytracing_shaders)
endif()
