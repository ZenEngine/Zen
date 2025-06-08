project(Serialization CXX)

add_library(Serialization STATIC)

set_target_properties(Serialization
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

target_sources(Serialization
	PRIVATE 
		${PRIVATE_SOURCES}
	PUBLIC
		${PUBLIC_HEADERS}
	)

target_compile_features(Serialization PRIVATE cxx_std_20)

target_include_directories(Serialization PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/Public/")

target_link_libraries(Serialization
   PUBLIC
       MinimalCore
	   FileSystem
)

source_group(
    TREE "${CMAKE_CURRENT_SOURCE_DIR}"
    FILES ${PRIVATE_SOURCES} ${PUBLIC_HEADERS}
)

#add_subdirectory(Tests)