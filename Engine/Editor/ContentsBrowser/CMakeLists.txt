project(ContentsBrowser CXX)

add_library(ContentsBrowser STATIC)


set_target_properties(ContentsBrowser 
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

find_package(Qt6 REQUIRED COMPONENTS Widgets)

target_sources(ContentsBrowser
	PRIVATE 
		${PRIVATE_SOURCES}
	PUBLIC
		${PUBLIC_HEADERS}
	)

target_compile_features(ContentsBrowser PRIVATE cxx_std_17)

target_include_directories(ContentsBrowser
	PUBLIC
		${CMAKE_CURRENT_SOURCE_DIR}/Public
	)

source_group(
    TREE "${CMAKE_CURRENT_SOURCE_DIR}"
    FILES ${PRIVATE_SOURCES} ${PUBLIC_HEADERS}
)

target_link_libraries(ContentsBrowser PUBLIC Qt6::Widgets)
set_target_properties(ContentsBrowser PROPERTIES AUTOMOC ON)

if (MSVC)
    target_compile_options(ContentsBrowser PRIVATE /Zc:__cplusplus /permissive-)
endif()
#add_subdirectory(Tests)