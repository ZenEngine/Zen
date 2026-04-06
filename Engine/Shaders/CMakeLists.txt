project(Shaders)

file(GLOB_RECURSE PRIVATE_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/*.slang"
    "${CMAKE_CURRENT_SOURCE_DIR}/*.slangh"
)

add_custom_target(
    Shaders ALL
    SOURCES ${PRIVATE_SOURCES}
)