project(ImageTest CXX)

add_executable(ImageTest)

set_target_properties(ImageTest
	PROPERTIES 
		ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
		LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
		RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
		FOLDER Tests
)

file(GLOB_RECURSE PRIVATE_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/Private/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Private/*.h"
)

target_sources(ImageTest
	PRIVATE 
		${PRIVATE_SOURCES}
	)

target_compile_features(ImageTest PRIVATE cxx_std_20)


target_link_libraries(ImageTest
	PUBLIC
		Image
		TextureCompressorDxt
)

source_group(
    TREE "${CMAKE_CURRENT_SOURCE_DIR}"
    FILES ${PRIVATE_SOURCES}
)