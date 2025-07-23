project(ZnCoreTest CXX)

enable_testing()

add_executable(ZnCoreTest)

file(GLOB_RECURSE PRIVATE_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/Private/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Private/*.h"
)

target_sources(ZnCoreTest 
	PRIVATE 
		${PRIVATE_SOURCES}
	)

target_compile_options(ZnCoreTest
	PUBLIC
		$<$<CXX_COMPILER_ID:MSVC>:/wd4251>
	PRIVATE 
		$<$<CXX_COMPILER_ID:MSVC>:/W4 /utf-8>
		$<$<CXX_COMPILER_ID:Clang>:-Wall -pedantic -Werror -Wextra -Wno-unused-parameter -fsigned-char>
		$<$<CXX_COMPILER_ID:GNU>:-Wall -pedantic -Wextra>
	)

set_target_properties(ZnCoreTest
	PROPERTIES 
		ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
		LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
		RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
		FOLDER Tests
	)

target_compile_features(ZnCoreTest PRIVATE cxx_std_20)
#-------------------------------------------------
# 追加のライブラリディレクトリ
#-------------------------------------------------
target_link_libraries(ZnCoreTest
   PRIVATE
       Core
	   gtest
	   gtest_main
)