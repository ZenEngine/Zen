project(RendererTests CXX)

# GoogleTest
find_package(GTest QUIET)
if(NOT GTest_FOUND)
    # Fallback to local googletest if not found
    add_subdirectory(${CMAKE_SOURCE_DIR}/Thirdparty/googletest ${CMAKE_BINARY_DIR}/googletest EXCLUDE_FROM_ALL)
endif()

add_executable(RendererTests
    RenderGraphTest.cpp
)

target_link_libraries(RendererTests
    PRIVATE
        Renderer
        gtest
        gtest_main
)

target_compile_features(RendererTests PRIVATE cxx_std_20)

set_target_properties(RendererTests 
    PROPERTIES 
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/tests"
        FOLDER "Tests"
)

# Add test to CTest
enable_testing()
add_test(NAME RendererTests COMMAND RendererTests)
