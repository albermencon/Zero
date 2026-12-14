set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# Prevent vendor libraries from installing themselves
set(SPDLOG_INSTALL OFF CACHE BOOL "" FORCE)
set(SPDLOG_HEADER_ONLY ON CACHE BOOL "" FORCE)

# Highway specific settings - disable everything we don't need
set(HWY_ENABLE_CONTRIB OFF CACHE BOOL "" FORCE)
set(HWY_ENABLE_EXAMPLES OFF CACHE BOOL "" FORCE)
set(HWY_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(HWY_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
set(HWY_PRINT_TARGETS OFF CACHE BOOL "" FORCE)
set(HWY_SYSTEM_GTEST OFF CACHE BOOL "" FORCE)  # Google Tests off
set(HWY_SYSTEM_JPEG OFF CACHE BOOL "" FORCE)   # No image codecs needed
set(HWY_SYSTBM OFF CACHE BOOL "" FORCE)        # No TinyEXR

# Moodycamel queues (header-only)
add_library(moodycamel INTERFACE)

target_include_directories(moodycamel
    INTERFACE
        ${CMAKE_CURRENT_SOURCE_DIR}/moodycamel
)

# Clay UI layout engine (compiled once in a private static target)
add_library(clay_impl STATIC
    clay_impl.cpp
)

target_include_directories(clay_impl
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/clay
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(clay_impl PRIVATE -w)
elseif(MSVC)
    target_compile_options(clay_impl PRIVATE /w)
endif()

# FreeType (private static font rasterizer)
set(BUILD_SHARED_LIBS_SAVED "${BUILD_SHARED_LIBS}")
set(BUILD_SHARED_LIBS OFF)
set(FT_DISABLE_ZLIB ON CACHE BOOL "" FORCE)
set(FT_DISABLE_BZIP2 ON CACHE BOOL "" FORCE)
set(FT_DISABLE_PNG ON CACHE BOOL "" FORCE)
set(FT_DISABLE_HARFBUZZ ON CACHE BOOL "" FORCE)
set(FT_DISABLE_BROTLI ON CACHE BOOL "" FORCE)
set(SKIP_INSTALL_ALL ON CACHE BOOL "" FORCE)
add_subdirectory(freetype)
set(BUILD_SHARED_LIBS "${BUILD_SHARED_LIBS_SAVED}")
if(TARGET freetype)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(freetype PRIVATE -w)
    elseif(MSVC)
        target_compile_options(freetype PRIVATE /w)
    endif()
endif()

# Doctest (header-only)
add_library(doctest INTERFACE)

target_include_directories(doctest
    INTERFACE
        ${CMAKE_CURRENT_SOURCE_DIR}/doctest
)


# VMA (Vulkan Memory Allocator)
add_library(vma INTERFACE)

target_include_directories(vma
    INTERFACE
        ${CMAKE_CURRENT_SOURCE_DIR}/vma/include
)

if (WIN32)

    add_library(d3d12ma INTERFACE)

    target_include_directories(d3d12ma
        SYSTEM INTERFACE
            ${CMAKE_CURRENT_SOURCE_DIR}/d3d12ma/include
    )

endif()

# Add submodules
add_subdirectory(spdlog)
add_subdirectory(GLFW)
add_subdirectory(glad)
add_subdirectory(highway)

# libuv
set(LIBUV_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(LIBUV_BUILD_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory(libuv)

#slang
if(ZERO_ENABLE_RUNTIME_SHADER_COMPILER)
include(ExternalProject)

set(SLANG_SOURCE_DIR  "${CMAKE_CURRENT_SOURCE_DIR}/slang")
set(SLANG_BINARY_DIR  "${CMAKE_BINARY_DIR}/slang-build")

# Detect config (multi-config vs single-config)

get_property(IS_MULTI_CONFIG GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)

if(IS_MULTI_CONFIG)
    set(SLANG_CONFIG "$<CONFIG>")
else()
    set(SLANG_CONFIG "${CMAKE_BUILD_TYPE}")
    if(NOT SLANG_CONFIG)
        set(SLANG_CONFIG "Release")
    endif()
endif()

set(SLANG_LIB_DIR "${SLANG_BINARY_DIR}/Release/lib")

# Platform extensions
if(WIN32)
    set(SLANG_SHARED_EXT ".dll")
    set(SLANG_IMPLIB_EXT ".lib")
    set(SLANG_PREFIX "")
elseif(APPLE)
    set(SLANG_SHARED_EXT ".dylib")
    set(SLANG_PREFIX "lib")
else()
    set(SLANG_SHARED_EXT ".so")
    set(SLANG_PREFIX "lib")
endif()

# Library names

set(SLANG_COMPILER_NAME "slang-compiler")
set(SLANG_RT_NAME       "slang-rt")

# Full paths

set(SLANG_COMPILER_PATH
    "${SLANG_LIB_DIR}/${SLANG_PREFIX}${SLANG_COMPILER_NAME}${SLANG_SHARED_EXT}"
)

set(SLANG_RT_PATH
    "${SLANG_LIB_DIR}/${SLANG_PREFIX}${SLANG_RT_NAME}${SLANG_SHARED_EXT}"
)

# build byproducts
if(WIN32)
    set(_SLANG_BYPRODUCTS
        "${SLANG_BINARY_DIR}/Release/lib/${SLANG_COMPILER_NAME}.dll"
        "${SLANG_BINARY_DIR}/Release/lib/${SLANG_RT_NAME}.dll"
        "${SLANG_BINARY_DIR}/Release/lib/${SLANG_COMPILER_NAME}.lib"
        "${SLANG_BINARY_DIR}/Release/lib/${SLANG_RT_NAME}.lib"
    )
elseif(APPLE)
    set(_SLANG_BYPRODUCTS
        "${SLANG_BINARY_DIR}/Release/lib/lib${SLANG_COMPILER_NAME}.dylib"
        "${SLANG_BINARY_DIR}/Release/lib/lib${SLANG_RT_NAME}.dylib"
    )
else()
    set(_SLANG_BYPRODUCTS
        "${SLANG_BINARY_DIR}/Release/lib/lib${SLANG_COMPILER_NAME}.so"
        "${SLANG_BINARY_DIR}/Release/lib/lib${SLANG_RT_NAME}.so"
    )
endif()

# ExternalProject

ExternalProject_Add(slang_build
    SOURCE_DIR "${SLANG_SOURCE_DIR}"
    BINARY_DIR "${SLANG_BINARY_DIR}"

    CMAKE_ARGS
        -DCMAKE_BUILD_TYPE=Release
        -DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}
        -DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}
        -DCMAKE_PLATFORM_NO_VERSIONED_SONAME=ON

        -DSLANG_ENABLE_SLANG_RHI=OFF
        -DSLANG_ENABLE_GFX=OFF
        -DSLANG_ENABLE_SLANGD=OFF
        -DSLANG_ENABLE_SLANGI=OFF
        -DSLANG_ENABLE_TESTS=OFF
        -DSLANG_ENABLE_EXAMPLES=OFF
        -DSLANG_SLANG_LLVM_FLAVOR=DISABLE

    BUILD_COMMAND   ${CMAKE_COMMAND} --build . --config Release --parallel
    INSTALL_COMMAND ""

    BUILD_BYPRODUCTS ${_SLANG_BYPRODUCTS}
)

# IMPORTED TARGETS

add_library(slang::compiler SHARED IMPORTED GLOBAL)
add_dependencies(slang::compiler slang_build)

add_library(slang::rt SHARED IMPORTED GLOBAL)
add_dependencies(slang::rt slang_build)

if(WIN32)
    set_target_properties(slang::compiler PROPERTIES
        IMPORTED_LOCATION "${SLANG_LIB_DIR}/${SLANG_COMPILER_NAME}${SLANG_SHARED_EXT}"
        IMPORTED_IMPLIB   "${SLANG_LIB_DIR}/${SLANG_COMPILER_NAME}${SLANG_IMPLIB_EXT}"
    )

    set_target_properties(slang::rt PROPERTIES
        IMPORTED_LOCATION "${SLANG_LIB_DIR}/${SLANG_RT_NAME}${SLANG_SHARED_EXT}"
        IMPORTED_IMPLIB   "${SLANG_LIB_DIR}/${SLANG_RT_NAME}${SLANG_IMPLIB_EXT}"
    )
else()
    set_target_properties(slang::compiler PROPERTIES
        IMPORTED_LOCATION "${SLANG_COMPILER_PATH}"
    )

    set_target_properties(slang::rt PROPERTIES
        IMPORTED_LOCATION "${SLANG_RT_PATH}"
    )
endif()

target_include_directories(slang::compiler
    INTERFACE "${SLANG_SOURCE_DIR}/include"
)
endif()

# end of slang

# joltphysics
set(JPH_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(JPH_BUILD_UNIT_TESTS OFF CACHE BOOL "" FORCE)
set(JPH_ENABLE_ASSERTS OFF CACHE BOOL "" FORCE) # optional
set(JPH_ENABLE_DEBUG_RENDERER OFF CACHE BOOL "" FORCE)
set(JPH_OBJECT_STREAM OFF CACHE BOOL "" FORCE) # optional
set(CROSS_PLATFORM_DETERMINISTIC ON CACHE BOOL "" FORCE)
set(USE_SSE4_1 ON CACHE BOOL "" FORCE)
set(USE_SSE4_2 ON CACHE BOOL "" FORCE)
set(USE_AVX ON CACHE BOOL "" FORCE)
set(USE_AVX2 ON CACHE BOOL "" FORCE)
set(USE_STATIC_MSVC_RUNTIME_LIBRARY OFF CACHE BOOL "" FORCE)

add_subdirectory(joltphysics/Build)

if(MSVC AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    target_compile_options(Jolt PRIVATE /fp:precise /clang:-ffp-contract=off)
    if(CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 20)
        target_compile_options(Jolt PRIVATE -Wno-overriding-option)
    endif()
endif()

#end joltphysics

# Add the Highway include directory explicitly for safety
include_directories(${CMAKE_CURRENT_SOURCE_DIR}/highway)

find_package(Vulkan REQUIRED)

if(ZERO_ENABLE_IMGUI_TOOLS)
    set(IMGUI_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    add_library(imgui STATIC
        imgui/imgui.cpp
        imgui/imgui_draw.cpp
        imgui/imgui_tables.cpp
        imgui/imgui_widgets.cpp
        imgui/imgui_demo.cpp
        imgui/backends/imgui_impl_opengl3.cpp
        imgui/backends/imgui_impl_vulkan.cpp
        imgui/backends/imgui_impl_glfw.cpp
    )

    target_include_directories(imgui
        PUBLIC
            ${CMAKE_CURRENT_SOURCE_DIR}/imgui
            ${CMAKE_CURRENT_SOURCE_DIR}/imgui/backends
    )

    target_link_libraries(imgui
        PUBLIC
            Vulkan::Vulkan
            glfw
            glad::glad
    )
endif()

if (ZERO_ENABLE_PROFILING)

    # Force Tracy's configure-time options OFF so config-scoped definitions control Debug/RelWithDebInfo cleanly
    set(TRACY_ENABLE OFF CACHE BOOL "" FORCE)
    set(TRACY_ON_DEMAND OFF CACHE BOOL "" FORCE)
    set(TRACY_CALLSTACK OFF CACHE STRING "" FORCE)
    set(TRACY_NO_EXIT OFF CACHE BOOL "" FORCE)
    set(TRACY_NO_CRASH_HANDLER OFF CACHE BOOL "" FORCE)
    set(TRACY_STATIC ON CACHE BOOL "" FORCE)

    add_subdirectory(tracy)

    target_compile_definitions(TracyClient PUBLIC
        $<$<OR:$<CONFIG:Debug>,$<CONFIG:RelWithDebInfo>>:TRACY_ENABLE TRACY_NO_CRASH_HANDLER>
        $<$<AND:$<OR:$<CONFIG:Debug>,$<CONFIG:RelWithDebInfo>>,$<BOOL:${ZERO_PROFILE_ON_DEMAND}>>:TRACY_ON_DEMAND>
    )

endif()