project(Entry CXX)


if(${CMAKE_SYSTEM_NAME} MATCHES "Windows")
	add_executable(Entry WIN32)
else()
	add_executable(Entry)
endif()

file(GLOB_RECURSE PUBLIC_HEADERS CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/Public/*.h"
)

file(GLOB_RECURSE PRIVATE_SOURCES CONFIGURE_DEPENDS
	"${CMAKE_CURRENT_SOURCE_DIR}/Private/*.mm"
    "${CMAKE_CURRENT_SOURCE_DIR}/Private/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Private/*.h"
)

set_target_properties(Entry
	PROPERTIES
		ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
		LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
		RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
		FOLDER Engine
)

target_compile_options(Entry
	PRIVATE 
		$<$<CXX_COMPILER_ID:MSVC>:/W4 /utf-8>
		$<$<CXX_COMPILER_ID:Clang>:-Wall -pedantic -Werror -Wextra -Wno-unused-parameter -fsigned-char>
		$<$<CXX_COMPILER_ID:GNU>:-Wall -pedantic -Wextra>
	)

target_sources(Entry 
	PRIVATE 
		${PRIVATE_SOURCES}
	PUBLIC
		${PUBLIC_HEADERS}
	)

target_link_libraries(Entry
   PUBLIC
       MinimalCore
	   AppCore
	   Rhi
	   Renderer
)

target_include_directories(Entry
	PRIVATE
		"${CMAKE_CURRENT_SOURCE_DIR}/Private"
		"${CMAKE_CURRENT_SOURCE_DIR}/Public"
	)

target_compile_features(Entry PRIVATE cxx_std_20)

source_group(TREE ${CMAKE_CURRENT_SOURCE_DIR} FILES ${PRIVATE_SOURCES} ${PUBLIC_HEADERS})