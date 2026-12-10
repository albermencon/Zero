add_executable(ZeroUIFixture
    ${CMAKE_CURRENT_SOURCE_DIR}/main.cpp
)

target_link_libraries(ZeroUIFixture PRIVATE Zero)
if (ZERO_IPO_SUPPORTED)
    set_target_properties(ZeroUIFixture PROPERTIES
        INTERPROCEDURAL_OPTIMIZATION_RELEASE ON
        INTERPROCEDURAL_OPTIMIZATION_RELWITHDEBINFO ON
    )
endif()
