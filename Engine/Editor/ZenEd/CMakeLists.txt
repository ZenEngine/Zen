project(ZenEd CXX)

add_library(ZenEd STATIC)


set_target_properties(ZenEd 
	PROPERTIES 
		ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
		LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
		RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
		FOLDER Editor
)

file(GLOB_RECURSE PRIVATE_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/Private/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Private/*.h"
)

file(GLOB_RECURSE PUBLIC_HEADERS CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/Public/*.h"
)

target_sources(ZenEd
	PRIVATE 
		${PRIVATE_SOURCES}
	PUBLIC
		${PUBLIC_HEADERS}
	)

target_compile_features(ZenEd PRIVATE cxx_std_17)

target_include_directories(ZenEd
	PUBLIC
		${CMAKE_CURRENT_SOURCE_DIR}/Public
	)


if (MSVC)
    target_compile_options(ZenEd PRIVATE /Zc:__cplusplus /permissive-)
endif()

target_link_libraries(ZenEd
	PRIVATE
		MainFrame

		ContentsBrowser
)

source_group(
    TREE "${CMAKE_CURRENT_SOURCE_DIR}"
    FILES ${PRIVATE_SOURCES} ${PUBLIC_HEADERS}
)
