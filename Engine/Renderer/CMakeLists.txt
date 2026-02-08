project(Renderer CXX)

add_library(Renderer STATIC)

set_target_properties(Renderer 
	PROPERTIES 
		ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
		LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
		RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
		FOLDER Engine
)

file(GLOB_RECURSE PRIVATE_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/Private/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Private/*.h"
)

file(GLOB_RECURSE PUBLIC_HEADERS CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/Public/*.h"
)

target_compile_definitions(Renderer 
	PUBLIC
		$<$<CONFIG:DEBUG>:ZEN_BUILD_DEBUG=1>
		$<$<CONFIG:RELEASE>:ZEN_BUILD_RELEASE=1>
)

target_sources(Renderer 
	PRIVATE 
		${PRIVATE_SOURCES}
	PUBLIC
		${PUBLIC_HEADERS}
)

target_compile_features(Renderer PRIVATE cxx_std_20)

target_include_directories(Renderer
	PUBLIC
		${CMAKE_CURRENT_SOURCE_DIR}/Public
)

# Link to NVRHI
target_link_libraries(Renderer
	PUBLIC
		nvrhi
)

source_group(
    TREE "${CMAKE_CURRENT_SOURCE_DIR}"
    FILES ${PRIVATE_SOURCES} ${PUBLIC_HEADERS}
)

# Tests
add_subdirectory(Tests)

# Examples
add_subdirectory(Examples)
