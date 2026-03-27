project(MinimalCore CXX)

add_library(MinimalCore STATIC)

if(${CMAKE_SYSTEM_NAME} MATCHES "Windows")
	target_compile_definitions(MinimalCore
		PUBLIC
			ZEN_PLATFORM_WINDOWS=1
			PLATFORM_HEADER_NAME=Windows
			ZEN_SIMD_SSE=1
			_UNICODE
			UNICODE
	)
elseif(${CMAKE_SYSTEM_NAME} MATCHES "Darwin")
	target_compile_definitions(MinimalCore
		PUBLIC
			ZEN_PLATFORM_MAC=1
			PLATFORM_HEADER_NAME=Mac
			ZEN_SIMD_NEON=1
	)
elseif(${CMAKE_SYSTEM_NAME} MATCHES "Linux")
	target_compile_definitions(MinimalCore
		PUBLIC
			ZEN_PLATFORM_LINUX=1
			PLATFORM_HEADER_NAME=Linux
			ZEN_SIMD_SSE=1
	)
elseif(${CMAKE_SYSTEM_NAME} MATCHES "Android")
	target_compile_definitions(MinimalCore
		PUBLIC
			ZEN_PLATFORM_ANDROID=1
			PLATFORM_HEADER_NAME=Android
			ZEN_SIMD_NEON=1
	)
endif()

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
		$<$<CONFIG:DEBUG>:ZEN_BUILD_DEBUG=1>
		$<$<CONFIG:RELEASE>:ZEN_BUILD_RELEASE=1>
)

target_sources(MinimalCore 
	PRIVATE 
		${PRIVATE_SOURCES}
	PUBLIC
		${PUBLIC_HEADERS}
	)

target_compile_options(MinimalCore
	PUBLIC
		$<$<CXX_COMPILER_ID:MSVC>:/wd4251 /utf-8>
		$<$<OR:$<CXX_COMPILER_ID:GNU>,$<CXX_COMPILER_ID:Clang>>:-msse4.1>
	PRIVATE 
		$<$<CXX_COMPILER_ID:MSVC>:/W4>
		$<$<CXX_COMPILER_ID:Clang>:-Wall -pedantic -Werror -Wextra -Wno-unused-parameter -fsigned-char>
		$<$<CXX_COMPILER_ID:GNU>:-Wall -pedantic -Wextra>
	)

target_compile_features(MinimalCore PRIVATE cxx_std_20)

target_include_directories(MinimalCore
	PUBLIC
		"${CMAKE_CURRENT_SOURCE_DIR}/Public"
	)

source_group(
    TREE "${CMAKE_CURRENT_SOURCE_DIR}"
    FILES ${PRIVATE_SOURCES} ${PUBLIC_HEADERS}
)

#add_subdirectory(Tests)