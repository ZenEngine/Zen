add_subdirectory(NVRHI)
#add_subdirectory(ispc_texcomp)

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
