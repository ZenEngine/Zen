project(MinimalCoreTest CXX)

add_executable(MinimalCoreTest)

set_target_properties(MinimalCoreTest
	PROPERTIES 
		ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
		LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
		RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
		FOLDER Tests
)

file(GLOB_RECURSE PRIVATE_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/*.h"
)

target_sources(MinimalCoreTest 
	PRIVATE 
		${PRIVATE_SOURCES}
	)

target_compile_features(MinimalCoreTest PRIVATE cxx_std_20)

source_group(
    TREE "${CMAKE_CURRENT_SOURCE_DIR}"
    FILES ${PRIVATE_SOURCES}
)

target_link_libraries(MinimalCoreTest
PRIVATE
	MinimalCore
	GTest::gtest 
	GTest::gtest_main)