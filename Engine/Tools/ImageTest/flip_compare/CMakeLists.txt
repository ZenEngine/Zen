cmake_minimum_required(VERSION 3.20)
project(flip_compare LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# NVlabs/flip ライブラリの設定
set(FLIP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../../../Thirdparty/flip/src/cmake")
find_package(FLIP REQUIRED CONFIG)

# flip_compare 実行ファイル
add_executable(flip_compare
    main.cpp
    FlipCompare.cpp
)

target_link_libraries(flip_compare PRIVATE FLIP::flip)

# stb_image / stb_image_write はFLIPのtoolディレクトリに含まれている
target_include_directories(flip_compare PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/../../../../Thirdparty/flip/src/cpp/tool"
)

find_package(OpenMP)
if(TARGET OpenMP::OpenMP_CXX)
    target_link_libraries(flip_compare PRIVATE OpenMP::OpenMP_CXX)
endif()

install(TARGETS flip_compare
    RUNTIME DESTINATION bin
)
