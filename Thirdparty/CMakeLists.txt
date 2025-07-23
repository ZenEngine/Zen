add_subdirectory(googletest)
add_subdirectory(NVRHI)

set_target_properties(gmock PROPERTIES FOLDER "Thirdparty")
set_target_properties(gmock_main PROPERTIES FOLDER "Thirdparty")
set_target_properties(gtest PROPERTIES FOLDER "Thirdparty")
set_target_properties(gtest_main PROPERTIES FOLDER "Thirdparty")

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

if (TARGET rtxmu)
	set_target_properties(rtxmu PROPERTIES FOLDER "Thirdparty")
endif()
