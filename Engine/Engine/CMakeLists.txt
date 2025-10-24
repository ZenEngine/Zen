project(Engine CXX)

add_library(Engine STATIC)

file(GLOB_RECURSE PRIVATE_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/Private/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Private/*.h"
)

file(GLOB_RECURSE PUBLIC_HEADERS CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/Public/*.h"
)

set_target_properties(Engine 
	PROPERTIES 
		ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
		LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
		RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
		FOLDER Engine
	)

target_compile_features(Engine PRIVATE cxx_std_20)

target_sources(Engine 
	PRIVATE 
		${PRIVATE_SOURCES}
	PUBLIC
		${PUBLIC_HEADERS}
	)

target_compile_options(Engine
	PUBLIC
		$<$<CXX_COMPILER_ID:MSVC>:/wd4251>
		$<$<OR:$<CXX_COMPILER_ID:GNU>,$<CXX_COMPILER_ID:Clang>>:-msse4.1>
	PRIVATE 
		$<$<CXX_COMPILER_ID:MSVC>:/W4 /utf-8>
		$<$<CXX_COMPILER_ID:Clang>:-Wall -pedantic -Werror -Wextra -Wno-unused-parameter -fsigned-char>
		$<$<CXX_COMPILER_ID:GNU>:-Wall -pedantic -Wextra>
	)

target_include_directories(Engine
	PUBLIC
		${CMAKE_CURRENT_SOURCE_DIR}/Public
	)

target_link_libraries(Engine
   PUBLIC
       MinimalCore
)

source_group(
    TREE "${CMAKE_CURRENT_SOURCE_DIR}"
    FILES ${PRIVATE_SOURCES} ${PUBLIC_HEADERS}
)

#add_subdirectory(Tests)
#add_subdirectory(Shaders)