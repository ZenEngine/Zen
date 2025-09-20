project(MainFrame CXX)

add_library(MainFrame STATIC)


set_target_properties(MainFrame 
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

target_sources(MainFrame
	PRIVATE 
		${PRIVATE_SOURCES}
	PUBLIC
		${PUBLIC_HEADERS}
	)

target_compile_features(MainFrame PRIVATE cxx_std_17)

target_include_directories(MainFrame
	PUBLIC
		${CMAKE_CURRENT_SOURCE_DIR}/Public
	)

source_group(
    TREE "${CMAKE_CURRENT_SOURCE_DIR}"
    FILES ${PRIVATE_SOURCES} ${PUBLIC_HEADERS}
)

target_link_libraries(MainFrame 
	PUBLIC 
		Qt6::Widgets
)

if (MSVC)
    target_compile_options(MainFrame PRIVATE /Zc:__cplusplus /permissive-)
endif()
#add_subdirectory(Tests)