add_subdirectory(NVRHI)

#-------------------------------------------------
# Slang プレビルドバイナリ インポートターゲット
#-------------------------------------------------
set(SLANG_ROOT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/slang")
set(SLANG_INCLUDE_DIR "${SLANG_ROOT_DIR}/include")
set(SLANG_BIN_DIR "${SLANG_ROOT_DIR}/bin/windows-x64")
set(SLANG_IMPORT_LIB "${SLANG_BIN_DIR}/slang.lib")
set(SLANG_DLL "${SLANG_BIN_DIR}/slang.dll")

add_library(Slang SHARED IMPORTED GLOBAL)
set_target_properties(Slang PROPERTIES
    IMPORTED_IMPLIB   "${SLANG_IMPORT_LIB}"
    IMPORTED_LOCATION "${SLANG_DLL}"
    INTERFACE_INCLUDE_DIRECTORIES "${SLANG_INCLUDE_DIR}"
    FOLDER "Thirdparty"
)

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
