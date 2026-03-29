include(FetchContent)

FetchContent_Declare(
    FrameGraph
    GIT_REPOSITORY https://github.com/skaarj1989/FrameGraph.git
    GIT_TAG        f84d671
)
set(FG_BUILD_TEST OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(FrameGraph)

if (TARGET FrameGraph)
    set_target_properties(FrameGraph PROPERTIES FOLDER "Thirdparty")
endif()

if (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/NVRHI")
    add_subdirectory(NVRHI)

    if (TARGET nvrhi)
        set_target_properties(nvrhi PROPERTIES FOLDER "Thirdparty")
    endif()

    if (TARGET nvrhi_d3d11)
        set_target_properties(nvrhi_d3d11 PROPERTIES FOLDER "Thirdparty")
    endif()

    if (TARGET nvrhi_d3d12)
        set_target_properties(nvrhi_d3d12 PROPERTIES FOLDER "Thirdparty")
    endif()

    if (TARGET nvrhi_vk)
        set_target_properties(nvrhi_vk PROPERTIES FOLDER "Thirdparty")
    endif()

    if (TARGET DirectX-Guids)
        set_target_properties(DirectX-Guids PROPERTIES FOLDER "Thirdparty")
    endif()

    if (TARGET DirectX-Headers)
        set_target_properties(DirectX-Headers PROPERTIES FOLDER "Thirdparty")
    endif()
endif()
