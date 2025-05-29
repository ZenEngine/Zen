project(MinimalCore CXX)

add_library(MinimalCore STATIC)

set_target_properties(MinimalCore 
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

target_compile_definitions(MinimalCore 
	PUBLIC
		$<$<CONFIG:DEBUG>:ZEN_BUILD_DEBUG=1;ZEN_PLATFORM_WINDOWS=1>
		$<$<CONFIG:RELEASE>:ZEN_BUILD_RELEASE=1;ZEN_PLATFORM_WINDOWS=1>
)

target_sources(MinimalCore 
	PRIVATE 
		${PRIVATE_SOURCES}
	PUBLIC
		${PUBLIC_HEADERS}
	)

target_include_directories(MinimalCore PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/Public/")
target_compile_features(MinimalCore PRIVATE cxx_std_20)

source_group(
    TREE "${CMAKE_CURRENT_SOURCE_DIR}"
    FILES ${PRIVATE_SOURCES} ${PUBLIC_HEADERS}
)

#add_subdirectory(Tests)