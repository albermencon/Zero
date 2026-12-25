cmake_minimum_required(VERSION 3.20)
project(Zero)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE "Debug" CACHE STRING "Choose build type" FORCE)
endif()

option(BUILD_SHARED "Build as shared library" OFF)
option(ZERO_ENABLE_PROFILING "Enable profiling (legacy umbrella option)" ON)
option(ZERO_ENABLE_GPU_TIMINGS "Enable lightweight GPU timestamp timings" ${ZERO_ENABLE_PROFILING})
option(ZERO_ENABLE_TRACY "Enable Tracy CPU/GPU profiler integration" ${ZERO_ENABLE_PROFILING})
option(ZERO_PROFILE_ON_DEMAND "Only collect Tracy captures when profiler connects (requires ZERO_ENABLE_TRACY)" ON)
option(ZERO_DOUBLE_PRECISION "Use 64-bit double precision for world-space positions" ON)
option(ZERO_ENABLE_IMGUI_TOOLS "Enable Dear ImGui developer tools" ON)
option(ZERO_ENABLE_RUNTIME_SHADER_COMPILER "Build Slang for runtime ShaderCompiler" OFF)

# Forward precision mode to Jolt before third_party/joltphysics is added
set(DOUBLE_PRECISION ${ZERO_DOUBLE_PRECISION} CACHE BOOL "" FORCE)

file(GLOB_RECURSE ZERO_SOURCES CONFIGURE_DEPENDS
    "src/*.cpp"
)

# Remove all platform-specific thread impls from the glob result
list(FILTER ZERO_SOURCES EXCLUDE REGEX ".*/Thread/Platform/.*\\.cpp$")

if(NOT ZERO_ENABLE_IMGUI_TOOLS)
    list(FILTER ZERO_SOURCES EXCLUDE REGEX ".*/(ImGuiLayer|ImGuiFrame)\\.cpp$")
endif()

if(NOT ZERO_ENABLE_RUNTIME_SHADER_COMPILER)
    list(FILTER ZERO_SOURCES EXCLUDE REGEX ".*/ShaderCompiler/ShaderCompiler\\.cpp$")
endif()

# Add only the correct one back
if(WIN32)
    list(APPEND ZERO_SOURCES "src/Thread/Platform/Thread_Win32.cpp")
elseif(ANDROID)
    list(APPEND ZERO_SOURCES "src/Thread/Platform/Thread_Linux.cpp")
elseif(UNIX AND APPLE)
    list(APPEND ZERO_SOURCES "src/Thread/Platform/Thread_Mac.cpp")
elseif(UNIX)
    list(APPEND ZERO_SOURCES "src/Thread/Platform/Thread_Linux.cpp")
else()
    list(APPEND ZERO_SOURCES "src/Thread/Platform/Thread_Fallback.cpp")
endif()

# Add vendor dependencies
add_subdirectory(third_party)

if(BUILD_SHARED)
    add_library(Zero SHARED ${ZERO_SOURCES})
    target_compile_definitions(Zero PRIVATE BUILD_SHARED)
    set_target_properties(Zero PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON)
else()
    add_library(Zero STATIC ${ZERO_SOURCES})
endif()

if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND UNIX)
    target_compile_definitions(Zero PUBLIC __cpp_concepts=202002L)
    target_compile_options(Zero PUBLIC -Wno-builtin-macro-redefined)
endif()

if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
    target_compile_options(Zero PUBLIC /fp:precise)
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    if(MSVC)
        target_compile_options(Zero PUBLIC /fp:precise /clang:-ffp-contract=off)
    else()
        target_compile_options(Zero PUBLIC -ffp-model=precise -ffp-contract=off)
    endif()
    if(CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 20)
        target_compile_options(Zero PUBLIC -Wno-overriding-option)
    endif()
elseif(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_compile_options(Zero PUBLIC -fno-fast-math -ffp-contract=off)
endif()

target_compile_definitions(Zero PUBLIC
    $<$<CONFIG:Debug>:ZERO_DEBUG>
)

if(ZERO_DOUBLE_PRECISION)
    target_compile_definitions(Zero PUBLIC ZERO_DOUBLE_PRECISION)
endif()

target_compile_definitions(Zero PRIVATE
    ZERO_BUILD_CONFIG_STR="$<CONFIG>"
)

target_include_directories(Zero
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_BINARY_DIR}/generated
)

if(ZERO_ENABLE_RUNTIME_SHADER_COMPILER)
    set(ZERO_SLANGC_EXE "${CMAKE_BINARY_DIR}/slang-build/Release/bin/slangc${CMAKE_EXECUTABLE_SUFFIX}" CACHE INTERNAL "Path to slangc executable" FORCE)
    set(ZERO_SLANGC_DEPENDS "slang_build" CACHE INTERNAL "CMake target dependencies for slangc" FORCE)
else()
    find_program(_ZERO_FOUND_SLANGC NAMES slangc HINTS "$ENV{VULKAN_SDK}/Bin" REQUIRED)
    set(ZERO_SLANGC_EXE "${_ZERO_FOUND_SLANGC}" CACHE INTERNAL "Path to slangc executable" FORCE)
    set(ZERO_SLANGC_DEPENDS "" CACHE INTERNAL "CMake target dependencies for slangc" FORCE)
endif()

set(ZERO_UI_SLANG "${CMAKE_CURRENT_SOURCE_DIR}/Shaders/ui.slang")
set(ZERO_UI_VERT_SPV "${CMAKE_CURRENT_BINARY_DIR}/Shaders/ui.vert.spv")
set(ZERO_UI_FRAG_SPV "${CMAKE_CURRENT_BINARY_DIR}/Shaders/ui.frag.spv")
set(ZERO_UI_SPV_HEADER "${CMAKE_CURRENT_BINARY_DIR}/generated/ui_shaders_spv.h")

add_custom_command(
    OUTPUT "${ZERO_UI_VERT_SPV}" "${ZERO_UI_FRAG_SPV}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/Shaders"
    COMMAND "${ZERO_SLANGC_EXE}" "${ZERO_UI_SLANG}" -target spirv -profile spirv_1_5 -entry vertMain -stage vertex -o "${ZERO_UI_VERT_SPV}"
    COMMAND "${ZERO_SLANGC_EXE}" "${ZERO_UI_SLANG}" -target spirv -profile spirv_1_5 -entry fragMain -stage fragment -o "${ZERO_UI_FRAG_SPV}"
    DEPENDS "${ZERO_UI_SLANG}" ${ZERO_SLANGC_DEPENDS}
    COMMENT "Compiling Zero UI Slang shader to SPIR-V"
    VERBATIM
)

add_custom_command(
    OUTPUT "${ZERO_UI_SPV_HEADER}"
    COMMAND ${CMAKE_COMMAND}
        "-DVERT_SPV=${ZERO_UI_VERT_SPV}"
        "-DFRAG_SPV=${ZERO_UI_FRAG_SPV}"
        "-DOUT_HEADER=${ZERO_UI_SPV_HEADER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedSpv.cmake"
    DEPENDS "${ZERO_UI_VERT_SPV}" "${ZERO_UI_FRAG_SPV}" "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedSpv.cmake"
    COMMENT "Embedding Zero UI SPIR-V shaders"
    VERBATIM
)

set(ZERO_DEFAULT_FONT_TTF "${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts/Inter.ttf")
set(ZERO_DEFAULT_FONT_HEADER "${CMAKE_CURRENT_BINARY_DIR}/generated/default_font_ttf.h")

add_custom_command(
    OUTPUT "${ZERO_DEFAULT_FONT_HEADER}"
    COMMAND ${CMAKE_COMMAND}
        "-DIN_FILE=${ZERO_DEFAULT_FONT_TTF}"
        "-DOUT_HEADER=${ZERO_DEFAULT_FONT_HEADER}"
        "-DSYMBOL_NAME=kDefaultFontTtf"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedFile.cmake"
    DEPENDS "${ZERO_DEFAULT_FONT_TTF}" "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedFile.cmake"
    COMMENT "Embedding Zero default UI font"
    VERBATIM
)

add_custom_target(ZeroUIShaders
    DEPENDS "${ZERO_UI_VERT_SPV}" "${ZERO_UI_FRAG_SPV}" "${ZERO_UI_SPV_HEADER}" "${ZERO_DEFAULT_FONT_HEADER}"
)
add_dependencies(Zero ZeroUIShaders)
set_source_files_properties("${ZERO_UI_SPV_HEADER}" "${ZERO_DEFAULT_FONT_HEADER}" PROPERTIES GENERATED TRUE)
target_sources(Zero PRIVATE "${ZERO_UI_SPV_HEADER}" "${ZERO_DEFAULT_FONT_HEADER}")

target_link_libraries(Zero PRIVATE spdlog::spdlog)
target_link_libraries(Zero PRIVATE glfw)
target_link_libraries(Zero PRIVATE glad::glad)
if(ZERO_ENABLE_IMGUI_TOOLS)
    target_compile_definitions(Zero PUBLIC ZERO_ENABLE_IMGUI_TOOLS)
    target_link_libraries(Zero PUBLIC imgui)
endif()
target_link_libraries(Zero PRIVATE clay_impl)
target_link_libraries(Zero PRIVATE freetype)
target_link_libraries(Zero PRIVATE hwy)
target_link_libraries(Zero PRIVATE Jolt)
target_link_libraries(Zero PRIVATE moodycamel)
target_link_libraries(Zero PRIVATE uv_a)
if(ZERO_ENABLE_RUNTIME_SHADER_COMPILER)
    target_link_libraries(Zero PRIVATE
        slang::compiler
        slang::rt
    )
endif()

if(UNIX)
    set_target_properties(Zero PROPERTIES
        BUILD_RPATH "$ORIGIN"
        INSTALL_RPATH "$ORIGIN"
    )
elseif(APPLE)
    set_target_properties(Zero PROPERTIES
        BUILD_RPATH "@loader_path"
        INSTALL_RPATH "@loader_path"
    )
endif()

if (ZERO_ENABLE_GPU_TIMINGS OR ZERO_ENABLE_TRACY)
    target_compile_definitions(Zero
        PUBLIC
            $<$<OR:$<CONFIG:Debug>,$<CONFIG:RelWithDebInfo>>:ZERO_ENABLE_PROFILING>
    )
endif()

if (ZERO_ENABLE_GPU_TIMINGS)
    target_compile_definitions(Zero
        PUBLIC
            $<$<OR:$<CONFIG:Debug>,$<CONFIG:RelWithDebInfo>>:ZERO_ENABLE_GPU_TIMINGS>
    )
endif()

if (ZERO_ENABLE_TRACY)

    target_link_libraries(Zero PUBLIC
        $<$<OR:$<CONFIG:Debug>,$<CONFIG:RelWithDebInfo>>:Tracy::TracyClient>
    )

    target_compile_definitions(Zero
        PUBLIC
            $<$<OR:$<CONFIG:Debug>,$<CONFIG:RelWithDebInfo>>:ZERO_ENABLE_TRACY TRACY_ENABLE>
            $<$<AND:$<OR:$<CONFIG:Debug>,$<CONFIG:RelWithDebInfo>>,$<BOOL:${ZERO_PROFILE_ON_DEMAND}>>:TRACY_ON_DEMAND>
        PRIVATE
            $<$<OR:$<CONFIG:Debug>,$<CONFIG:RelWithDebInfo>>:TRACY_VK_USE_SYMBOL_TABLE>
    )

endif()

include(CheckIPOSupported)
check_ipo_supported(RESULT ZERO_IPO_SUPPORTED OUTPUT ZERO_IPO_ERROR)
if (ZERO_IPO_SUPPORTED)
    set_target_properties(Zero PROPERTIES
        INTERPROCEDURAL_OPTIMIZATION_RELEASE ON
        INTERPROCEDURAL_OPTIMIZATION_RELWITHDEBINFO ON
    )
    if (TARGET TracyClient)
        set_target_properties(TracyClient PROPERTIES
            INTERPROCEDURAL_OPTIMIZATION_RELEASE ON
            INTERPROCEDURAL_OPTIMIZATION_RELWITHDEBINFO ON
        )
    endif()
else()
    message(STATUS "Zero IPO/LTO disabled (unsupported): ${ZERO_IPO_ERROR}")
endif()

# OpenGL system library (REQUIRED)
if(WIN32)
    target_link_libraries(Zero PRIVATE opengl32)
elseif(UNIX AND NOT APPLE)
    target_link_libraries(Zero PRIVATE GL)
endif()

find_package(Vulkan REQUIRED)
target_link_libraries(Zero PRIVATE Vulkan::Vulkan)
target_link_libraries(Zero PRIVATE vma)

if(WIN32)
    target_link_libraries(Zero PRIVATE d3d12ma)
endif()

# pthread needed on Linux/macOS for pthread_setname_np, pthread_setaffinity_np
if(UNIX)
    target_link_libraries(Zero PRIVATE pthread)
endif()

target_precompile_headers(Zero
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/pch.h
)

if(WIN32)
    add_subdirectory(tools/CrashHandler)
endif()

# Tests and benchmarks can be built independently, each with its own shader headers.
function(zero_graph_shader target name entry stage define)
    set(src "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/tests/RenderGraphShaders.slang")
    set(out "${CMAKE_CURRENT_BINARY_DIR}/${name}.spv")
    add_custom_command(
        OUTPUT "${out}.h"
        COMMAND "${ZERO_SLANGC_EXE}" "${src}" -target spirv -profile sm_6_6
                -entry "${entry}" -stage "${stage}" "-D${define}=1"
                -source-embed-style u32 -source-embed-name "k${name}" -o "${out}"
        DEPENDS "${src}" ${ZERO_SLANGC_DEPENDS}
        VERBATIM
    )
    target_sources(${target} PRIVATE "${out}.h")
endfunction()

# Testing
option(ZERO_BUILD_TESTS "Build and include the testing suite" ON)
if(ZERO_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

# Micro-benchmarks
option(ZERO_BUILD_BENCHMARKS "Build and include the micro-benchmarking suite" ON)
if(ZERO_BUILD_BENCHMARKS)
    add_subdirectory(benchmarks)
endif()

# Standalone UI fixture
option(ZERO_BUILD_UI_FIXTURE "Build the standalone Zero UI fixture executable" ON)
if(ZERO_BUILD_UI_FIXTURE)
    add_subdirectory(examples/UIFixture)
endif()

