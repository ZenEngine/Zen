project(ShaderParamGen CXX)

add_executable(ShaderParamGen
    main.cpp
)

target_compile_features(ShaderParamGen PRIVATE cxx_std_20)

target_link_libraries(ShaderParamGen
    PRIVATE
        Slang
)

set_target_properties(ShaderParamGen PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    FOLDER "Tools"
)

if(WIN32)
    # slang.dll を実行ファイルと同じディレクトリにコピー
    add_custom_command(TARGET ShaderParamGen POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:Slang>
            $<TARGET_FILE_DIR:ShaderParamGen>
        COMMENT "slang.dll をコピー中..."
    )
endif()
