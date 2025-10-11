#-------------------------------------------------
# CMake設定
#-------------------------------------------------
# バージョン情報
cmake_minimum_required(VERSION 3.19)

# プロジェクト名を設定
project(Zen CXX)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/CMake/Modules")

# エンジンのバージョン設定
set(ZEN_ENGINE_MAJOR_VERSION 0)
set(ZEN_ENGINE_MINOR_VERSION 1)
set(ZEN_ENGINE_PATCH_VERSION 0)
set(ZEN_ENGINE_VERSION ${ZEN_ENGINE_MAJOR_VERSION}.${ZEN_ENGINE_MINOR_VERSION}.${ZEN_ENGINE_PATCH_VERSION})

set_property(GLOBAL PROPERTY USE_FOLDERS ON)

# プロジェクトのルートパスを設定
set(ZEN_ROOT_PATH ${CMAKE_CURRENT_SOURCE_DIR})
set(ZEN_THIRDPARTY_PATH "${CMAKE_CURRENT_SOURCE_DIR}/Thirdparty")

add_subdirectory(Engine)
add_subdirectory(Thirdparty)