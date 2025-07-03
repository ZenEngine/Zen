project(FileSystemTest CXX)

enable_testing()

add_executable(FileSystemTest)

set_target_properties(FileSystemTest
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

target_sources(FileSystemTest
	PRIVATE 
		${PRIVATE_SOURCES}
	)

target_include_directories(FileSystemTest PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/Public/")
target_compile_features(FileSystemTest PRIVATE cxx_std_20)

source_group(
    TREE "${CMAKE_CURRENT_SOURCE_DIR}"
    FILES ${PRIVATE_SOURCES}
)

target_link_libraries(FileSystemTest
   PUBLIC
       FileSystem
	   GTest::gtest
	   GTest::gtest_main
)

add_test(AllTestsInMain main)