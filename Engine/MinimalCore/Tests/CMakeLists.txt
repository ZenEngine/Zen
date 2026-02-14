project(MinimalCoreTests CXX)

add_executable(MinimalCoreTests)

file(GLOB_RECURSE TEST_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp"
)

target_sources(MinimalCoreTests 
    PRIVATE 
        ${TEST_SOURCES}
)

target_compile_features(MinimalCoreTests PRIVATE cxx_std_20)

target_link_libraries(MinimalCoreTests
    PRIVATE
        MinimalCore
        gtest
        gtest_main
)

set_target_properties(MinimalCoreTests 
    PROPERTIES 
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/Tests"
        FOLDER "Engine/Tests"
)

# Add test discovery
include(GoogleTest)
gtest_discover_tests(MinimalCoreTests)
