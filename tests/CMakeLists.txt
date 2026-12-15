# Find all regular test source files (crash subprocess tests live in Crash/)
file(GLOB_RECURSE TEST_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")
list(FILTER TEST_SOURCES EXCLUDE REGEX ".*/Crash/.*\\.cpp$")
list(APPEND TEST_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/TestMath.cpp")
list(REMOVE_DUPLICATES TEST_SOURCES)

# Define the test executable
add_executable(ZeroTests
    ${TEST_SOURCES}
)

# Compile both view types into the test executable using the engine's Slang compiler.
foreach(array_mode IN ITEMS 0 1)
    set(shader "${CMAKE_CURRENT_SOURCE_DIR}/Bindless.slang")
    set(output "${CMAKE_CURRENT_BINARY_DIR}/Bindless${array_mode}.spv")
    add_custom_command(
        OUTPUT "${output}.h"
        COMMAND "${ZERO_SLANGC_EXE}" "${shader}" -target spirv -profile sm_6_6
                -entry main -stage compute -DSAMPLE_ARRAY=${array_mode}
                -source-embed-style u32 -source-embed-name kBindless${array_mode} -o "${output}"
        DEPENDS "${shader}" ${ZERO_SLANGC_DEPENDS}
        VERBATIM
    )
    target_sources(ZeroTests PRIVATE "${output}.h")
endforeach()

# Compile RenderGraph GPU test shaders (Option B storage images + depth sampling + composites)
set(_rg_shader_src "${CMAKE_CURRENT_SOURCE_DIR}/RenderGraphShaders.slang")
set(_rg_shader_specs
    "RgSceneVert|sceneVert|vertex|RG_SCENE_VERT"
    "RgSceneFrag|sceneFrag|fragment|RG_SCENE_FRAG"
    "RgDepthVisComp|depthVisComp|compute|RG_DEPTH_VIS_COMP"
    "RgChainComp|chainComp|compute|RG_CHAIN_COMP"
    "RgCompositeVert|compositeVert|vertex|RG_COMPOSITE_VERT"
    "RgCompositeFrag|compositeFrag|fragment|RG_COMPOSITE_FRAG"
    "RgFragDepthVert|fragDepthVert|vertex|RG_FRAG_DEPTH_VERT"
    "RgFragDepthFrag|fragDepthFrag|fragment|RG_FRAG_DEPTH_FRAG"
    "RgOutlineComp|outlineComp|compute|RG_OUTLINE_COMP"
    "RgHistoryComp|historyComp|compute|RG_HISTORY_COMP"
)
foreach(_spec IN LISTS _rg_shader_specs)
    string(REPLACE "|" ";" _parts "${_spec}")
    list(GET _parts 0 _name)
    list(GET _parts 1 _entry)
    list(GET _parts 2 _stage)
    list(GET _parts 3 _define)
    set(_out "${CMAKE_CURRENT_BINARY_DIR}/${_name}.spv")
    add_custom_command(
        OUTPUT "${_out}.h"
        COMMAND "${ZERO_SLANGC_EXE}" "${_rg_shader_src}" -target spirv -profile sm_6_6
                -entry "${_entry}" -stage "${_stage}" "-D${_define}=1"
                -source-embed-style u32 -source-embed-name "k${_name}" -o "${_out}"
        DEPENDS "${_rg_shader_src}" ${ZERO_SLANGC_DEPENDS}
        VERBATIM
    )
    target_sources(ZeroTests PRIVATE "${_out}.h")
endforeach()
target_include_directories(ZeroTests PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")

# Link against the engine (Zero) and doctest
target_link_libraries(ZeroTests PRIVATE Zero doctest)
if (ZERO_IPO_SUPPORTED)
    set_target_properties(ZeroTests PROPERTIES
        INTERPROCEDURAL_OPTIMIZATION_RELEASE ON
        INTERPROCEDURAL_OPTIMIZATION_RELWITHDEBINFO ON
    )
endif()
target_include_directories(ZeroTests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../third_party/moodycamel
    ${CMAKE_CURRENT_SOURCE_DIR}/../src
)

# Separate executable for out-of-process crash capture tests
add_executable(ZeroCrashTests
    ${CMAKE_CURRENT_SOURCE_DIR}/Crash/TestCrashReporter.cpp
)
target_link_libraries(ZeroCrashTests PRIVATE Zero doctest)
if(WIN32)
    target_link_libraries(ZeroCrashTests PRIVATE dbghelp)
endif()
if(WIN32 AND TARGET ZeroCrashHandler)
    add_dependencies(ZeroCrashTests ZeroCrashHandler)
    add_custom_command(TARGET ZeroCrashTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:ZeroCrashHandler>"
            "$<TARGET_FILE_DIR:ZeroCrashTests>/ZeroCrashHandler.exe"
        COMMENT "Deploying ZeroCrashHandler for ZeroCrashTests"
    )
endif()

# Add sanitizer options if requested via CMake options
option(ZERO_ENABLE_ASAN "Enable AddressSanitizer for tests" OFF)
option(ZERO_ENABLE_TSAN "Enable ThreadSanitizer for tests" OFF)
option(ZERO_ENABLE_UBSAN "Enable UndefinedBehaviorSanitizer for tests" OFF)

if(ZERO_ENABLE_ASAN)
    target_compile_options(ZeroTests PRIVATE -fsanitize=address)
    target_link_options(ZeroTests PRIVATE -fsanitize=address)
endif()

if(ZERO_ENABLE_TSAN)
    target_compile_options(ZeroTests PRIVATE -fsanitize=thread)
    target_link_options(ZeroTests PRIVATE -fsanitize=thread)
endif()

if(ZERO_ENABLE_UBSAN)
    target_compile_options(ZeroTests PRIVATE -fsanitize=undefined -fsanitize-trap=undefined)
    target_link_options(ZeroTests PRIVATE -fsanitize=undefined -fsanitize-trap=undefined)
endif()

# Register the test executables with CTest
add_test(NAME ZeroTestRun COMMAND ZeroTests)
add_test(NAME ZeroCrashTestRun COMMAND ZeroCrashTests)

# Add convenient targets to build and execute tests in one command
add_custom_target(run_tests
    COMMAND ZeroTests
    DEPENDS ZeroTests
    COMMENT "Running Zero Engine Test Suite..."
)

add_custom_target(run_crash_tests
    COMMAND ZeroCrashTests
    DEPENDS ZeroCrashTests
    COMMENT "Running Zero Crash Reporter Test Suite..."
)
