project(TextureCompressorDxt CXX)

add_library(TextureCompressorDxt STATIC)

set_target_properties(TextureCompressorDxt
	PROPERTIES 
		ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
		LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
		RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
		FOLDER Developper
)

file(GLOB_RECURSE PRIVATE_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/Private/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Private/*.h"
)

file(GLOB_RECURSE PUBLIC_HEADERS CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/Public/*.h"
)



target_sources(TextureCompressorDxt
	PRIVATE 
		${PRIVATE_SOURCES}
	PUBLIC
		${PUBLIC_HEADERS}
	)

target_compile_features(TextureCompressorDxt PRIVATE cxx_std_20)

set(NVTT_SEARCH_DIRS "${ZEN_THIRDPARTY_PATH}/nvtt")
find_package(NVTT REQUIRED)

set(NVTT_SEARCH_DIRS "${ZEN_THIRDPARTY_PATH}/bc7enc_rdo")
find_package(BC7ENC REQUIRED)

target_link_libraries(TextureCompressorDxt 
	PRIVATE 
		NVTT::NVTT
		MinimalCore
		Image
		BC7ENC::BC7ENC
)

target_include_directories(TextureCompressorDxt
	PUBLIC
		${CMAKE_CURRENT_SOURCE_DIR}/Public
	)

source_group(
    TREE "${CMAKE_CURRENT_SOURCE_DIR}"
    FILES ${PRIVATE_SOURCES} ${PUBLIC_HEADERS}
)

#add_subdirectory(Tests)