project(Math CXX)

add_library(Math STATIC)

set_target_properties(Math 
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

target_sources(Math 
	PRIVATE 
		${PRIVATE_SOURCES}
	PUBLIC
		${PUBLIC_HEADERS}
	)

target_include_directories(Math PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/Public/")
target_compile_features(Math PRIVATE cxx_std_20)

source_group(
    TREE "${CMAKE_CURRENT_SOURCE_DIR}"
    FILES ${PRIVATE_SOURCES} ${PUBLIC_HEADERS}
)

target_link_libraries(Math
   PUBLIC
       MinumalCore
)

#add_subdirectory(Tests)