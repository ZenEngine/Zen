project(RenderGraphExample CXX)

add_executable(RenderGraphExample
    RenderGraphExample.cpp
)

target_link_libraries(RenderGraphExample
    PRIVATE
        Renderer
)

target_compile_features(RenderGraphExample PRIVATE cxx_std_20)

set_target_properties(RenderGraphExample 
    PROPERTIES 
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/examples"
        FOLDER "Examples"
)
