add_subdirectory(NVRHI)

# GoogleTestを追加（テストを無効化）
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
add_subdirectory(googletest)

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

if (TARGET gtest)
	set_target_properties(gtest PROPERTIES FOLDER "Thirdparty")
endif()

if (TARGET gtest_main)
	set_target_properties(gtest_main PROPERTIES FOLDER "Thirdparty")
endif()
