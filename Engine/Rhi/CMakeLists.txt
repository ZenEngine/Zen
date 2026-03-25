project(Rhi CXX)

add_library(Rhi STATIC)

set_target_properties(Rhi 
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

target_sources(Rhi
	PRIVATE 
		${PRIVATE_SOURCES}
	PUBLIC
		${PUBLIC_HEADERS}
	)

target_compile_features(Rhi PRIVATE cxx_std_20)

target_include_directories(Rhi
	PUBLIC
		${CMAKE_CURRENT_SOURCE_DIR}/Public
	PRIVATE
		${CMAKE_CURRENT_SOURCE_DIR}/Private
)

target_link_libraries(Rhi
	PUBLIC
		MinimalCore
	PRIVATE
		d3d12
		dxgi
		dxguid
	)

source_group(
    TREE "${CMAKE_CURRENT_SOURCE_DIR}"
    FILES ${PRIVATE_SOURCES} ${PUBLIC_HEADERS}
)

#add_subdirectory(Tests)