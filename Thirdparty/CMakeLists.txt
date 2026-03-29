add_subdirectory(FrameGraph)
if (TARGET FrameGraph)
	set_target_properties(FrameGraph PROPERTIES FOLDER "Thirdparty")
endif()
